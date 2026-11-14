/* ============================================================
 *  r3d_edit.c -- the 3D world's terrain editor (John, 2026-11-10: "a
 *  terrain editing tool so I can go around with the mouse and if necessary
 *  correct vertex materials ... move around in 3d with the tool and select
 *  vertices or triangles").
 *
 *  The reference model itself (fpga/hx422_3d/ref/r3d_ref.c, included) draws
 *  the view, with the emulator's world (emu/r3d.c's options), so what you
 *  see is the game's picture. Its pick hooks say which ground triangle drew
 *  each pixel (tsrc, fb_tid). Edits are vertex materials over the
 *  generator's, saved to tools/r3d_edits.txt ("x z material" lines); the
 *  model (-matedit) and the emulator load that file after the bake.
 *
 *  Build:  tools\r3d-edit.bat   (gcc, -mwindows; GN 2048 as the emulator)
 *  Run:    build\r3d_edit.exe [edits file]
 *
 *  Two views (C): the squares, to edit (the cells, flat, as the ground's truth is held), and the final look,
 *  the triangle mesh (-tin) made from them; an edit makes the tiles round it again (John, 2026-11-11: "I like
 *  using the squares to edit and the new approach for final model output"). The grid's other looks (the blend
 *  views, the nudge, the flat triangles, the levels' layouts) left the editor: the model keeps their options.
 *
 *  Keys (also in the window):
 *    W A S D move, R F up / down, Q E turn, right-drag look, wheel speed, Shift fast.
 *    C: the squares (to edit) or the final look (the mesh).  Tab: vertex (square, in the squares) /
 *    triangle (the mesh's: the cells inside it) / sculpt.  Left click select (Shift adds / removes), Ctrl+left
 *    drag paints; 1-9, 0 the material, Enter applies it to the selection, Del puts it back to the generator's;
 *    [ ] the brush (cells).  G the triangles' edges, V the edited ground marked, T trees, H the rings on a hero
 *    ahead (as the game) or on the camera, O the globe's curve at every height.  Ctrl+Z undo, Ctrl+S save,
 *    Esc clears the selection.
 *  The materials: 1-9, 0; Shift + 1-6 a second set: the lava brush (core and crust by where a cell lies in it,
 *    cracks glowing), lava glow, lava crust, grass 2, dark grass, dark forest (John, 2026-11-11).
 *  Cliff mode (Tab, John 2026-11-11): click points along the ground, Enter ends the cliff (Backspace a point
 *    back, Esc drops it, Del removes the cliff by the mouse). The heights don't blend across its line; its left
 *    side (walking from its first point) is the top (the ticks on its line): a sculpt stroke begun by a cliff keeps
 *    to its own side. , . set the next cliff's height (Enter raises its top side by it, a ramp behind: ; ' its
 *    width; under 0 its foot's side goes down) or move the top side of the cliff by the mouse; drag a point to move
 *    it (the step goes with the line; a click on the line's first point ends it as a loop: a mesa, or a pit: its
 *    inside raised or lowered level, all of it), I adds one at the mouse, X takes one out, P flips its top to the other side;
 *    Ctrl+Z (or U) undoes all of these.
 *    [ ] set the overhang of the cliff by the mouse (the lip's depth, cells; 0 none), - = its slope (the width it
 *    rolls up over, cells; 0 straight down; a sloped one has no overhang), 1-9, 0 its material (the face's).
 *    The mesh (the final look) draws the face; saved as "c overhang x z ..." lines.
 *  Sculpt mode (the heights): left-drag; 1 raise, 2 lower, 3 smooth, 4 flatten (to the height where the
 *    stroke began), 6 trench (a channel along the stroke: [ ] its half width, - = its depth, P its shape: round,
 *    a V gorge, a box canyon, a cliff-walled ravine; L its bed: bare, lava, rock, dirt), 7 crater (the generator's volcano: press at its middle, let go toward its spill; [ ] its size,
 *    - = its height), 5 lift (what it covers up to one level, - = how high; the ground round it ramped at 45
 *    degrees, never across a cliff: a city builder's lift); [ ] the radius, - = the strength; M: the materials follow the generator's rules where
 *    the ground moves (on), or stay as painted. A stroke is one undo.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#define R3D_EMU 1                                  /* (the model's "emu" mode: init, then the caller drives it) */
#ifndef GN
#define GN 2048
#endif
#define MAXTRI (1 << 19)                           /* the finest level to 256 cells (L): more triangles than the core's store */
#define VISN 160                                   /* (and a ring that many blocks across) */
#define main r3d_ref_main
#include "../fpga/hx422_3d/ref/r3d_ref.c"
#undef main

#include <windows.h>
#include <windowsx.h>

#define K      4                                   /* the view's scale */
#define VW     (SW * K)
#define VH     (SH * K)
#define PANEL  360
#define WW     (VW + PANEL)
#define HERO_BACK 18                               /* the game's: the rings on the hero, 18 cells ahead */

/* ---- the materials offered (keys 1-9, 0) ---- */
#define LAVA_M 100                                 /* (the lava brush: a cell's lava by where it lies in the brush) */
static const struct { int m; const char *name; } MATS[16] = {
    { 1, "deep water" }, { 2, "shallow water" }, { 3, "sand" }, { 4, "grass" }, { 7, "forest floor" },
    { 9, "dirt" }, { 10, "rock" }, { 14, "gray rock" }, { 12, "snow" }, { 13, "dry grass" },
    /* Shift + 1-6 (John, 2026-11-11: "Is there a special trenching tool or can we apply a lava mat?") */
    { LAVA_M, "lava: core and crust" }, { 11, "lava glow" }, { 13, "lava crust" }, { 5, "grass 2" }, { 6, "dark grass" }, { 8, "dark forest" },
};
#define NMATS 16
static const char *mat_name(int i) {                 /* (with the volcano, 13 is lava's crust, 11 its glow) */
    if (opt_volcano && MATS[i].m == 13) return "lava crust";
    if (opt_volcano && MATS[i].m == 11) return "lava glow";
    return MATS[i].name;
}
static const char *MNAME[16] = { "none", "deep water", "shallow", "sand", "grass", "grass 2", "dark grass", "forest",
                                 "dark forest", "dirt", "rock", "dark rock / lava glow", "snow", "dry grass / lava crust", "gray rock", "sky" };

/* ---- the state ---- */
static camera ed_cam;
static int ed_mode = 0;                            /* 0 vertex, 1 triangle, 2 sculpt (the heights), 3 cliff (its lines) */
/* the cliff being drawn (cliff mode): its points so far, cells */
static float ed_clx[CLIFF_MAXP], ed_clz[CLIFF_MAXP];
static int ed_cln, ed_scside, ed_crx, ed_crz;
static float ed_over = 0, ed_slope = 0;
static int ed_cmat = 0;                               /* the next cliff's material (0: CL_MAT) */
/* (John, 2026-11-11, the cliff tool's pass: a cliff in one gesture, edited after, undone, its top side shown) */
static float ed_craise = 0;                           /* the next cliff's height, units: Enter raises its top side by it (under 0: its foot's side lowered) */
static float ed_cramp = 16;                           /* the ramp behind it, cells: the raise fades to none this far from the line */
static int ed_dragging, ed_dragc, ed_dragp;           /* a cliff's point being dragged: the cliff, the point */
static float ed_dragx, ed_dragz;                      /* ... where it is now */
static float ed_over_unused;                             /* the overhang the next cliff takes ([ ] in cliff mode set the one by the mouse's, and this) */                         /* ed_scside: a stroke begun by a cliff: its side (the other one's left alone), 0 none */
static int ed_sc = 0;                              /* the sculpt tool: 0 raise, 1 lower, 2 smooth, 3 flatten, 4 lift, 5 trench, 6 crater */
static int ed_trfill = 0, ed_trshape = 0;          /* the trench: its bed (L: bare, lava, rock, dirt) and its shape (P: round, V, box, cliffs) */
static const char *TRFILL[5] = { "bare (the rules' materials: rock on its walls)", "lava", "a rock bed", "a dirt bed", "water (a river: no beach)" };
static const char *TRSHAPE[4] = { "round", "a V gorge", "a box canyon", "a ravine, cliff-walled" };
static int ed_rad = 5;                             /* the sculpt brush's radius, cells */
static double ed_str = 0.5;                        /* its strength: height units a tick at its centre */
static int ed_scx, ed_scz;                         /* the stroke's centre: where the mouse put it (not the ground rising under a still mouse) */
static int ed_automat = 1;                         /* sculpting: the materials follow the generator's rules (M) */
static int ed_sculpting, ed_ftarget, ed_hdirty;    /* a stroke on; flatten's height; heights changed (culling's boxes) */
static float *ed_hf;                               /* the heights as the brushes move them (fractions kept) */
static uint8_t *ed_orig_h;                         /* the generator's heights (hraw) */
static uint32_t *ed_stamp; static uint32_t ed_stroke;   /* a cell's height kept for undo once a stroke */
static const char *SCNAME[7] = { "raise", "lower", "smooth", "flatten", "lift", "trench", "crater" };
static int ed_mat = 2;                             /* index into MATS */
static int ed_brush = 0;                           /* cells round a painted vertex */
static int ed_view = 0;                            /* 0 the game's blend, 1 exact corners (-mbsoft 0), 2 the quad mix, 3 plain */
static int ed_soft;                                /* the game's -mbsoft */
static int ed_cells = 0, ed_cells_lod;             /* C: 1 the squares view, 2 the flat triangles view (a triangle one colour, the material two of
                                                      its corners share, else its first's: as drawn without the blend; John, 2026-11-10: "keep
                                                      the triangles in unblended mode"); C: the squares view (John, 2026-11-10: "no dithering at all so I can paint square by
                                                      square"): a square (x..x+s, z..z+s at its level) one flat colour, its low corner's material */
/* K: the levels' layout, to compare walking (John, 2026-11-10: "The LOD can still be kind of wonky"): ring 0's
   and 1's reach and the slides' widths. Measured in the game's walking view: now, 5-9% of ring 0's ground on
   the screen unslid; A (wider, gentle slides) 15-30%, the rings' steps' changes a little under now's, +6-13%
   triangles; B (wider, short slides) 60-87%, the steps' changes more */
static const struct { int r0, r1, w0, w1; const char *name; } LODP[3] = {
    { 20, 56, 10, 24, "now (20, 56)" }, { 28, 64, 16, 26, "A: wider, gentle slides (28, 64)" }, { 28, 64, 12, 26, "B: wider, more ground still (28, 64)" },
};
static int ed_lodp = 0;
static void lodp_apply(void) {
    RING_OUT[0] = LODP[ed_lodp].r0; RING_IN[1] = LODP[ed_lodp].r0;
    RING_OUT[1] = LODP[ed_lodp].r1; RING_IN[2] = LODP[ed_lodp].r1;
    MORPH_W[0] = LODP[ed_lodp].w0; MORPH_W[1] = LODP[ed_lodp].w1;
}
static int ed_lod = 1, ed_lodr = 64, ed_nrings0, ed_ring0;   /* (ed_lodr: levels off, the finest level's reach) */       /* L: the game's levels, or the finest level alone to LOD_OFF_R cells (John, 2026-11-10: "so I don't have to move to see glitches") */
#define LOD_OFF_R ed_lodr                          /* L steps 64, 128, 256 cells (MAXTRI above: 2 x 256 x 256 x 2 at most) */
static int ed_edges = 1, ed_hero = 1, ed_marks = 0;   /* ed_marks: the edited ground marked (V; off: John, 2026-11-10, "blue lines over it") */
static int ed_nchg, ed_nhid;                       /* the last edit: cells changed; of them, ones the sea's rule hides */
static double ed_speed = 0.5;                      /* cells a tick */
static int ed_kfly, ed_kwalk;
static int ed_anim = 0;                            /* Y: the flows run (the picture made again every tick) */
static int ed_globe = 0;                           /* O: the curvature the globe's at every height, as the test ROM's flights (things rise over
                                                      its horizon), not the game's blend (k/4 on the ground to k at 110 cells; John, 2026-11-10) */
static const char *ed_path = "tools/r3d_edits.txt";
static int ed_dirty_save = 0;
static uint8_t ed_rgb[SW * SH * 3];
static uint32_t ed_px[VW * VH];
static int ed_mx = -1, ed_my = -1;                 /* the mouse in the view */
static double ed_ms;
static char ed_msg[256] = "";

static uint8_t *ed_orig;                           /* the generator's materials */
typedef struct { int r, x, z; } evert;
typedef struct { int r, x[3], z[3]; } etri;
#define MAXSEL 4096
static evert sel_v[MAXSEL]; static int nsel_v;
static etri sel_t[MAXSEL]; static int nsel_t;
static int hov_tid = -1, hov_corner = -1;

/* undo: cell, its material (kind 0) or height (1) before; groups end with a mark */
typedef struct { int32_t cell; int16_t was; uint8_t kind; } undo_t;
static undo_t *ed_undo; static int nundo, cap_undo;
static int bb_x0, bb_z0, bb_x1, bb_z1, bb_on;     /* the cells changed since the last recompute */

/* ---- the edits ---- */
static void undo_push2(int32_t cell, int16_t was, int kind) {
    if (nundo == cap_undo) { cap_undo = cap_undo ? cap_undo * 2 : 65536; ed_undo = realloc(ed_undo, cap_undo * sizeof *ed_undo); }
    ed_undo[nundo].cell = cell; ed_undo[nundo].was = was; ed_undo[nundo].kind = (uint8_t)kind; nundo++;
}
static void undo_push(int32_t cell, int16_t was) { undo_push2(cell, was, 0); }
static void undo_mark(void) { if (nundo && ed_undo[nundo - 1].cell != -1) undo_push(-1, 0); }

static void bb_add(int x, int z) {
    if (!bb_on) { bb_x0 = bb_x1 = x; bb_z0 = bb_z1 = z; bb_on = 1; return; }
    if (x < bb_x0) bb_x0 = x;
    if (x > bb_x1) bb_x1 = x;
    if (z < bb_z0) bb_z0 = z;
    if (z > bb_z1) bb_z1 = z;
}
/* the lava brush (John, 2026-11-11: "can we apply a lava mat? I'd like to be able to carve my own volcanos"):
   a cell's lava by where it lies in the dab, as the generator's flow: the hot core (11) in its middle (a 4-cell
   noise wavering its edge), the crust (13) round it, a crack glowing here and there (another noise). A cell this
   stroke made hot isn't made crust by the next dab's rim, so a drag leaves an unbroken core */
static double lava_cx, lava_cz, lava_rr = 1;
static uint16_t *lava_st, lava_stroke = 1;
static int lava_at(int x, int z, double f) {            /* f: how far out in the dab (0 middle, 1 rim) */
    double v = vnoise(x / 4.0 + 11.3, z / 4.0 + 2.9, GN / 4), w = vnoise(x / 4.0 + 5.1, z / 4.0 + 8.7, GN / 4);
    if (f < 0.45 + 0.12 * (v - 0.5)) return 11;
    return w > 0.72 ? 11 : 13;
}
/* the cells painted by hand (John, 2026-11-11: "I would like to be able to paint any mat on any surface. I can't
   paint snow on the side of the volcano"): sculpting's "materials follow the rules" (M), a bare trench, re-made
   a moved cell's material by the generator's rules, and in the volcano's footprint those are its own (rock,
   lava): a hand's snow there went back. Now a cell painted (this session, or an edit loaded) is left as painted;
   Del (back to the generator's) frees it */
static uint8_t *ed_painted;
static int ed_handpaint;                                /* (set while a paint stroke, Enter or Del sets cells) */
static void cell_set(int x, int z, int m, int rec) {
    int32_t i = ((z & (GN - 1)) * GN) + (x & (GN - 1));
    if (ed_handpaint) {
        if (!ed_painted) ed_painted = calloc((size_t)GN * GN, 1);
        ed_painted[i] = (uint8_t)(ed_handpaint > 0);
        /* (water painted by hand above the sea: inland water, kept as water there; anything else, or Del, clears it) */
        if (!iwat) iwat = calloc((size_t)GN * GN, 1);
        iwat[i] = (uint8_t)(ed_handpaint > 0 && (m == 1 || m == 2) && hraw[i] >= SEA);
    }
    if (m == LAVA_M) {
        double f = hypot(x - lava_cx, z - lava_cz) / (lava_rr > 0.5 ? lava_rr : 0.5);
        if (!lava_st) lava_st = calloc((size_t)GN * GN, sizeof *lava_st);
        m = lava_at(x, z, f);
        if (m == 13 && mat[i] == 11 && lava_st[i] == lava_stroke) return;   /* (this stroke's core stays) */
        if (m == 11) lava_st[i] = lava_stroke;
    }
    if (mat[i] == m) return;
    if (rec) undo_push(i, mat[i]);
    mat[i] = (uint8_t)m;
    ed_nchg++;
    if (opt_water && (hraw[i] >= SEA ? (m == 1 || m == 2) && !(iwat && iwat[i]) : m > 2)) ed_nhid++;   /* water above the sea draws as sand (but inland water), land below it as water */
    bb_add(x, z);
    ed_dirty_save = 1;
}
/* the mesh's (-tin): a triangle's r is TIN_SRC | its level, its corners in 16ths of a cell where they lie */
static int is_tin(int r) { return r >= 0 && (r & TIN_SRC); }
/* painted on the mesh: the cells within the brush (cells, from 1 for brush 0) of (x, z) (16ths) */
static void tin_paint_at(int x, int z, int m) {
    double cx = x / 16.0, cz = z / 16.0, rr = ed_brush + 0.75;
    int i, j;
    lava_cx = cx; lava_cz = cz; lava_rr = rr;
    for (j = (int)floor(cz - rr); j <= (int)ceil(cz + rr); j++)
        for (i = (int)floor(cx - rr); i <= (int)ceil(cx + rr); i++)
            if ((i - cx) * (i - cx) + (j - cz) * (j - cz) <= rr * rr)
                cell_set(i, j, m < 0 ? ed_orig[(j & (GN - 1)) * GN + (i & (GN - 1))] : m, 1);
}
/* a mesh triangle painted: the cells inside it (the one nearest its middle, if none), so the mesh made again has
   that shape for its border (John, 2026-11-10: "dynamically forged when using the paint tools") */
static void tin_paint_tri(const int *x, const int *z, int m) {
    double ax = x[0] / 16.0, az = z[0] / 16.0, bx = x[1] / 16.0, bz = z[1] / 16.0, qx = x[2] / 16.0, qz = z[2] / 16.0;
    double D = (bz - qz) * (ax - qx) + (qx - bx) * (az - qz);
    int i, j, n = 0;
    lava_cx = (ax + bx + qx) / 3; lava_cz = (az + bz + qz) / 3;
    lava_rr = fmax(hypot(ax - lava_cx, az - lava_cz), fmax(hypot(bx - lava_cx, bz - lava_cz), hypot(qx - lava_cx, qz - lava_cz)));
    if (fabs(D) > 1e-9)
        for (j = (int)floor(fmin(az, fmin(bz, qz))); j <= (int)ceil(fmax(az, fmax(bz, qz))); j++)
            for (i = (int)floor(fmin(ax, fmin(bx, qx))); i <= (int)ceil(fmax(ax, fmax(bx, qx))); i++) {
                double w0 = ((bz - qz) * (i - qx) + (qx - bx) * (j - qz)) / D, w1 = ((qz - az) * (i - qx) + (ax - qx) * (j - qz)) / D, w2 = 1 - w0 - w1;
                if (w0 < -1e-9 || w1 < -1e-9 || w2 < -1e-9) continue;
                cell_set(i, j, m < 0 ? ed_orig[(j & (GN - 1)) * GN + (i & (GN - 1))] : m, 1);
                n++;
            }
    if (!n) {
        int cx = (int)lrint((ax + bx + qx) / 3), cz = (int)lrint((az + bz + qz) / 3);
        cell_set(cx, cz, m < 0 ? ed_orig[(cz & (GN - 1)) * GN + (cx & (GN - 1))] : m, 1);
    }
}
/* a vertex at level r stands for the s x s cells round it (lod_maps' block); the brush widens it */
static void vert_paint(int r, int x, int z, int m) {
    if (is_tin(r)) { tin_paint_at(x, z, m); return; }
    int s = 1 << r, i, j, b = ed_brush, o = ed_cells == 1 ? 0 : s / 2;   /* (the squares view: the square's own cells, from its low corner) */
    lava_cx = x - o + s / 2.0 - 0.5; lava_cz = z - o + s / 2.0 - 0.5; lava_rr = s / 2.0 + b + 0.5;
    for (j = -o - b; j < s - o + b; j++)
        for (i = -o - b; i < s - o + b; i++) {
            if (b && ed_cells != 1 && i * i + j * j > (s / 2 + b) * (s / 2 + b) + 1) continue;
            cell_set(x + i, z + j, m < 0 ? ed_orig[((z + j) & (GN - 1)) * GN + ((x + i) & (GN - 1))] : m, 1);
        }
}
/* a finest-level triangle's own material (m 0: none); its quad's diagonal kept while it has one */
static int tri_own(const int *x, const int *z, int m) {
    int X, Z, k = tri_lone(x[0], z[0], x[1], z[1], x[2], z[2], &X, &Z), id;
    uint16_t v;
    if (k < 0) return 0;
    id = ((Z & (GN - 1)) * GN) + (X & (GN - 1));
    v = (uint16_t)((tov[id] & ~(15 << (4 * k))) | m << (4 * k));
    if (v != tov[id]) { undo_push2(id, (int16_t)tov[id], 2); tov[id] = v; ed_nchg++; ed_dirty_save = 1; }
    {
        uint8_t d = v ? (uint8_t)((k == 1 || k == 2) ? 2 : 1) : 0;   /* (b's and c's: the a-d diagonal) */
        if (d != tdg[id]) { undo_push2(id, tdg[id], 3); tdg[id] = d; }
    }
    if (m && opt_water && (hraw[id] >= SEA ? m == 1 || m == 2 : m > 2)) ed_nhid++;
    return 1;
}
/* the levels and the blend again round what changed (the widest window: 8 cells, lod_maps' ring 3 block) */
static void recompute(void) {
    if (!bb_on) return;
    rg_x0 = (bb_x0 - 16) & ~7; rg_z0 = (bb_z0 - 16) & ~7;
    rg_x1 = ((bb_x1 + 24) & ~7); rg_z1 = ((bb_z1 + 24) & ~7);
    if (rg_x1 - rg_x0 > GN) { rg_x0 = 0; rg_x1 = GN; }
    if (rg_z1 - rg_z0 > GN) { rg_z0 = 0; rg_z1 = GN; }
    lod_maps();
    nudge_classes();
    mix_maps();
    nudge_bake();
    if (ed_hdirty) { cull_maps(); clusters_rebox(bb_x0, bb_z0, bb_x1, bb_z1); ed_hdirty = 0; }   /* (the heights moved: the blocks' boxes, all of them, ~20 ms; the pines' clusters' round it) */
    if (opt_nudge) nudge_bounds();
    rg_x0 = 0; rg_z0 = 0; rg_x1 = GN; rg_z1 = GN;
    flow_bake(bb_x0 - 12, bb_z0 - 12, bb_x1 + 12, bb_z1 + 12);   /* (where the water and the lava run, round the edit) */
    tin_rebuild(bb_x0 - 2, bb_z0 - 2, bb_x1 + 2, bb_z1 + 2);   /* (the mesh, if it's been made: the tiles round the edit again) */
    bb_on = 0;
}
/* the light (and the grass's share) again round the cells x0..x1, z0..x1 */
static void relight(int x0, int z0, int x1, int z1) {
    int x, z;
    for (z = z0 - 1; z <= z1 + 1; z++) for (x = x0 - 1; x <= x1 + 1; x++) cell_rebake(x, z, 0);
}
/* ---- the lift (John, 2026-11-11: "a slope ... going up to the top of the cliff from the grass side ... like in a city
   build game where lifting also isometrically ramps the non cliff side up"): a stroke raises what's under the
   brush to one level (the ground where it began, + LIFT_UNITS x the strength), and round all it has lifted the
   ground ramps down at 45 degrees (a cell up a cell across) to meet the ground there. Never across a cliff from
   the stroke's nearest point: there the step stays a face, and round a cliff's end the ramp goes on, a way up. It
   only raises ---- */
#define LIFT_UNITS 16.0                                   /* the lift at strength 1, height units */
#define LIFT_GRADE (256.0 / HS)                           /* the ramp: height units a cell (45 degrees) */
#define LIFT_MAXC 4096
static int lift_cx[LIFT_MAXC], lift_cz[LIFT_MAXC], lift_cs[LIFT_MAXC], lift_cc[LIFT_MAXC], nlift;   /* the stroke's points, each its side of a cliff by it and which (-1 none) */
static double lift_P;
static int8_t lift_sidec[CLIFF_MAX];                  /* a cliff's side for this stroke: its first point by it decides (0 not yet) */
static void lift_tick(int cx, int cz) {
    int R = ed_rad, RW, i, j, k, changed = 0;
    RW = (int)ceil(LIFT_UNITS * ed_str / LIFT_GRADE) + 8;   /* (as far as a ramp can reach) */
    if (RW > 40) RW = 40;
    if (!nlift) {                                         /* the stroke's start: its level */
        lift_P = CELL(hraw, cx, cz) + LIFT_UNITS * ed_str;
        if (lift_P > 250) lift_P = 250;
        memset(lift_sidec, 0, sizeof lift_sidec);
    }
    if ((!nlift || lift_cx[nlift - 1] != cx || lift_cz[nlift - 1] != cz) && nlift < LIFT_MAXC) {
        double dd, nx, nz;
        int sd = 0;
        lift_cx[nlift] = cx; lift_cz[nlift] = cz;
        lift_cc[nlift] = ncliff && cliff_near(cx, cz, R + RW + CL_NEAR, &dd, &sd, &nx, &nz) ? cl_last : -1;
        lift_cs[nlift] = sd;
        if (lift_cc[nlift] >= 0 && !lift_sidec[lift_cc[nlift]]) lift_sidec[lift_cc[nlift]] = (int8_t)sd;   /* (a stroke along a cliff's line: its points either side; the first decides) */
        nlift++;
    }
    for (j = -R - RW; j <= R + RW; j++)
        for (i = -R - RW; i <= R + RW; i++) {
            int x = cx + i, z = cz + j, id = ((z & (GN - 1)) * GN) + (x & (GN - 1)), h;
            double d = 1e9, t, v = ed_hf[id];
            int kb = 0;
            for (k = 0; k < nlift; k++) { double e = hypot(x - lift_cx[k], z - lift_cz[k]) - (R + 0.5); if (e < d) { d = e; kb = k; } }
            t = d <= 0 ? lift_P : lift_P - LIFT_GRADE * d;
            if (t <= v + 0.01) continue;                  /* (only up) */
            if (ncliff) {                                  /* (not across a cliff from the stroke's nearest point: there a face) */
                double dd, nx, nz;
                int sd;
                if (cliff_near(x, z, R + RW + CL_NEAR, &dd, &sd, &nx, &nz)) {
                    int want = lift_sidec[cl_last] ? lift_sidec[cl_last] : (cl_last == lift_cc[kb] ? lift_cs[kb] : 0);
                    if (want && sd != want) continue;
                }
            }
            ed_hf[id] = (float)t;
            h = (int)lrint(t);
            if (h != hraw[id]) {
                if (ed_stamp[id] != ed_stroke) { ed_stamp[id] = ed_stroke; undo_push2(id, hraw[id], 1); }
                height_set(x, z, h);
                changed = 1;
                bb_add(x, z);
            }
        }
    if (!changed) return;
    ed_dirty_save = 1; ed_hdirty = 1;
    relight(cx - R - RW, cz - R - RW, cx + R + RW, cz + R + RW);
    recompute();
}
/* ---- the trench: a stroke carves a channel (the radius its half width, TRENCH_UNITS x the strength its depth),
   each cell lowered once from where it was when the stroke began. Its shape (P; John, 2026-11-11: "Could we also
   trench more than just lava (to make gorges and ravines?)"): round (a rounded bottom), a V gorge (straight sides
   to a point), a box canyon (a flat floor, steep walls), a ravine (a flat floor, and on letting go a cliff line
   along each edge, its top outside: straight-down faces). Its bed (L): bare (the generator's rules' materials,
   rock where its walls are steep), lava (the lava brush's, the core down its middle), rock, dirt. Water shows
   only at the sea's level: a ravine cut below it floods, an inlet ---- */
#define TRENCH_UNITS 8.0
static int tr_cx[LIFT_MAXC], tr_cz[LIFT_MAXC], ntr;
static float *tr_orig;
static void trench_tick(int cx, int cz) {
    int R = ed_rad < 1 ? 1 : ed_rad, i, j, k, changed = 0;
    double D = TRENCH_UNITS * ed_str;
    if (!tr_orig) tr_orig = malloc(sizeof *tr_orig * GN * GN);
    if ((!ntr || tr_cx[ntr - 1] != cx || tr_cz[ntr - 1] != cz) && ntr < LIFT_MAXC) { tr_cx[ntr] = cx; tr_cz[ntr] = cz; ntr++; }
    for (j = -R - 1; j <= R + 1; j++)
        for (i = -R - 1; i <= R + 1; i++) {
            int x = cx + i, z = cz + j, id = ((z & (GN - 1)) * GN) + (x & (GN - 1)), h;
            double d = 1e9, t, f;
            for (k = 0; k < ntr; k++) { double e = hypot(x - tr_cx[k], z - tr_cz[k]); if (e < d) d = e; }
            f = d / (R + 0.5);
            if (f >= 1) continue;
            if (ed_stamp[id] != ed_stroke) { ed_stamp[id] = ed_stroke; undo_push2(id, hraw[id], 1); tr_orig[id] = ed_hf[id]; }
            {   /* its profile across: 0 at its edge, 1 at its floor */
                double pr = ed_trshape == 0 ? 1 - f * f : ed_trshape == 1 ? 1 - f : ed_trshape == 2 ? (f < 0.8 ? 1 : (1 - f) / 0.2) : 1;
                t = tr_orig[id] - D * pr;
            }
            if (t < 0) t = 0;
            if (t < ed_hf[id] - 0.01) {
                ed_hf[id] = (float)t;
                h = (int)lrint(t);
                if (h != hraw[id]) {
                    height_set(x, z, h); changed = 1; bb_add(x, z);
                    if (ed_trfill == 0 && ed_automat && !(ed_painted && ed_painted[id])) {   /* (bare: the rules' materials where it moved; not a painted cell) */
                        int m0 = mat[id], m1;
                        cell_rebake(x, z, 1);
                        m1 = mat[id];
                        if (m1 != m0) { mat[id] = (uint8_t)m0; cell_set(x, z, m1, 1); }
                    }
                }
            }
            if (ed_trfill == 4 && f < 0.8) {                    /* (water in it: inland water, as painted by hand: no beach; a river down a channel: its
                                                                 fall off a cliff has a notch to come out of: John, 2026-11-11) */
                if (mat[id] != 2 || !iwat || !iwat[id]) { int hp0 = ed_handpaint; ed_handpaint = 1; cell_set(x, z, 2, 1); ed_handpaint = hp0; changed = 1; }
            }
            if (ed_trfill >= 2 && ed_trfill <= 3 && f < (ed_trshape >= 2 ? 0.8 : 0.6)) {   /* (a bed: its floor) */
                int m = ed_trfill == 2 ? 10 : 9;
                if (mat[id] != m) { cell_set(x, z, m, 1); changed = 1; }
            }
            if (ed_trfill == 1 && opt_volcano && f < 0.9) {    /* (lava in it: the core down its middle) */
                int m = lava_at(x, z, f / 0.9);
                if (!lava_st) lava_st = calloc((size_t)GN * GN, sizeof *lava_st);
                if (!(m == 13 && mat[id] == 11 && lava_st[id] == lava_stroke)) {
                    if (m == 11) lava_st[id] = lava_stroke;
                    if (mat[id] != m) { cell_set(x, z, m, 1); changed = 1; }
                }
            }
        }
    if (!changed) return;
    ed_dirty_save = 1; ed_hdirty = 1;
    relight(cx - R - 1, cz - R - 1, cx + R + 1, cz + R + 1);
    recompute();
}
/* ---- the crater: the generator's volcano (-volcano), made where the stroke began and spilling toward where it was
   let go: a cone (its foot 3 x the radius out, 8 at least; its rim CRATER_K x the strength x the foot's radius in
   height units over the ground there), a rim with a notch toward the spill, a lava lake in the crater, and a flow
   from the notch down the flank, winding and widening, carved into it, lava in it (the generator's: its hot
   middle cooling as it goes, crust, cracks), the cone bare rock ---- */
#define CRATER_K 3.3
static void crater_apply(int cx, int cz, double ang) {
    double Rf = fmax(8, fmin(60, 3.0 * ed_rad)), sc = Rf / 30.0, Hr = CRATER_K * Rf * ed_str, base = CELL(hraw, cx, cz);
    double rc = 7.0 * sc, rim0 = base + Hr, lake = rim0 - 0.18 * Hr, notch = 0.22 * Hr, flow = Rf + 10.0 * sc;
    int x, z, n = 0, ext = (int)ceil(flow) + 2;
    if (rim0 > 250) { rim0 = 250; lake = rim0 - 0.18 * Hr; }
    if (!lava_st) lava_st = calloc((size_t)GN * GN, sizeof *lava_st);
    undo_mark();
    for (z = cz - ext; z <= cz + ext; z++)
        for (x = cx - ext; x <= cx + ext; x++) {
            int id = ((z & (GN - 1)) * GN) + (x & (GN - 1)), m = -1;
            double r = hypot(x - cx, z - cz), a = atan2(z - cz, x - cx) - ang, h = ed_hf[id], rim, lat, hw, f = 9, along = 0, v, w;
            while (a > M_PI) a -= 2 * M_PI;
            while (a < -M_PI) a += 2 * M_PI;
            if (r >= Rf && r > flow) continue;
            rim = rim0 - notch * pow(fmax(0, cos(a)), 12);   /* the notch */
            if (r < rc - 2 * sc) h = lake;                  /* the lake */
            else if (r < rc) h = lake + (rim - lake) * (r - (rc - 2 * sc)) / (2 * sc);   /* the crater's inner wall */
            else if (r < Rf) h = h + (rim - h) * pow(1 - (r - rc) / (Rf - rc), 1.6);   /* the cone, to the ground at its foot */
            if (r >= rc - sc && r <= flow && cos(a) > 0) {   /* the flow: how far across (f), along */
                along = (r - rc) / (flow - rc);
                lat = r * sin(a) - 3.0 * sc * sin(r * 0.33 / sc) * along;
                hw = (2.6 + 0.1 * (r - rc) / sc) * sc;
                f = fabs(lat) / hw;
                if (f < 1) h -= 3.0 * sc * (1 - f * f);     /* the channel it cuts */
            }
            v = vnoise(x / 4.0 + 11.3, z / 4.0 + 2.9, GN / 4); w = vnoise(x / 4.0 + 5.1, z / 4.0 + 8.7, GN / 4);
            if (r < rc - 2 * sc) m = r > rc - 3.2 * sc || v > 0.62 ? 11 : 13;   /* the lake: crust, glowing cracks; hot at its shore */
            else if (f < 1 && h >= SEA) m = f < 0.55 - 0.3 * along + 0.12 * (v - 0.5) ? 11 : w > 0.72 ? 11 : 13;
            else if (r < Rf) m = 10;                        /* the cone: bare rock */
            if (h < 0) h = 0;
            if (h > 250) h = 250;
            if ((int)lrint(h) != hraw[id]) {
                undo_push2(id, hraw[id], 1);
                ed_hf[id] = (float)h;
                height_set(x, z, (int)lrint(h));
                bb_add(x, z);
                n++;
            }
            if (m >= 0 && opt_volcano) cell_set(x, z, m, 1);
            else if (m == 10) cell_set(x, z, m, 1);
        }
    undo_mark();
    ed_dirty_save = 1; ed_hdirty = 1;
    relight(cx - ext, cz - ext, cx + ext, cz + ext);
    recompute();
    snprintf(ed_msg, sizeof ed_msg, "crater: its foot %.0f cells out, its rim %.0f height units up, spilling toward %.0f degrees (Ctrl+Z undoes it)%s",
             Rf, Hr, ang * 180 / M_PI, opt_volcano ? "" : " (no lava: the world isn't -volcano)");
}
/* ---- the sculpt brush: one tick at (cx, cz), cells ---- */
static void sculpt_tick(int cx, int cz) {
    int R = ed_rad, i, j, changed = 0;
    if (ed_sc == 4) { lift_tick(cx, cz); return; }
    if (ed_sc == 5) { trench_tick(cx, cz); return; }
    if (ed_sc == 6) return;                               /* (the crater: on letting go) */
    for (j = -R; j <= R; j++)
        for (i = -R; i <= R; i++) {
            int x = cx + i, z = cz + j, id = ((z & (GN - 1)) * GN) + (x & (GN - 1)), h;
            double d = sqrt((double)i * i + (double)j * j) / (R + 0.5), w, v = ed_hf[id];
            if (d >= 1) continue;
            if (ed_scside) {                               /* (a stroke begun by a cliff: its own side's cells only) */
                double dd, nx, nz;
                int sd;
                if (cliff_near(x, z, R + CL_NEAR + 2, &dd, &sd, &nx, &nz) && sd != ed_scside) continue;
            }
            w = 0.5 + 0.5 * cos(d * M_PI);                 /* the falloff: 1 at the centre, 0 at the rim */
            if (ed_sc == 0) v += ed_str * w;
            else if (ed_sc == 1) v -= ed_str * w;
            else if (ed_sc == 2) {
                double a = (ed_hf[((z & (GN - 1)) * GN) + ((x - 1) & (GN - 1))] + ed_hf[((z & (GN - 1)) * GN) + ((x + 1) & (GN - 1))]
                          + ed_hf[(((z - 1) & (GN - 1)) * GN) + (x & (GN - 1))] + ed_hf[(((z + 1) & (GN - 1)) * GN) + (x & (GN - 1))]) / 4;
                v += (a - v) * 0.5 * w * (ed_str > 1 ? 1 : ed_str);
            } else v += (ed_ftarget - v) * 0.35 * w * (ed_str > 1 ? 1 : ed_str);
            v = v < 0 ? 0 : v > 255 ? 255 : v;
            ed_hf[id] = (float)v;
            h = (int)lrint(v);
            if (h != hraw[id]) {
                if (ed_stamp[id] != ed_stroke) { ed_stamp[id] = ed_stroke; undo_push2(id, hraw[id], 1); }
                height_set(x, z, h);
                changed = 1;
                bb_add(x, z);
            }
        }
    if (!changed) return;
    ed_dirty_save = 1; ed_hdirty = 1;
    relight(cx - R, cz - R, cx + R, cz + R);
    if (ed_automat)                                    /* the materials by the rules where the ground moved */
        for (j = -R; j <= R; j++)
            for (i = -R; i <= R; i++) {
                int x = cx + i, z = cz + j, id = ((z & (GN - 1)) * GN) + (x & (GN - 1)), m0 = mat[id];
                if (ed_stamp[id] != ed_stroke) continue;  /* (the cells this stroke moved) */
                if (ed_painted && ed_painted[id]) continue;   /* (a painted cell stays as painted) */
                cell_rebake(x, z, 1);
                if (mat[id] != m0) { int m1 = mat[id]; mat[id] = (uint8_t)m0; cell_set(x, z, m1, 1); }
            }
    recompute();
}
/* the cliffs' undo: the whole list as it was before a change (a cliff about 1 KB), a record in the undo's stream
   (kind 4, its cell the snapshot's number) in the same group as any heights the change moved */
typedef struct { int n; cliff_t *c; } csnap_t;
static csnap_t *ed_csnap; static int ncsnap, cap_csnap;
static void cliffs_changed(double x0, double z0, double x1, double z1);
static void cliff_snap_raw(void) {
    if (ncsnap == cap_csnap) { cap_csnap = cap_csnap ? cap_csnap * 2 : 64; ed_csnap = realloc(ed_csnap, cap_csnap * sizeof *ed_csnap); }
    ed_csnap[ncsnap].n = ncliff;
    ed_csnap[ncsnap].c = malloc(sizeof(cliff_t) * (ncliff ? ncliff : 1));
    memcpy(ed_csnap[ncsnap].c, cliffs, sizeof(cliff_t) * ncliff);
    undo_push2(ncsnap, 0, 4);
    ncsnap++;
}
static void cliff_snap(void) { undo_mark(); cliff_snap_raw(); }   /* (a change of its own: the caller ends the group, undo_mark) */
static void cliffs_box(const cliff_t *cs, int n, double *b) {
    int i, k;
    for (i = 0; i < n; i++)
        for (k = 0; k < cs[i].n; k++) {
            double m = 4 + cs[i].slope + cs[i].over;
            b[0] = fmin(b[0], cs[i].x[k] - m); b[1] = fmax(b[1], cs[i].x[k] + m); b[2] = fmin(b[2], cs[i].z[k] - m); b[3] = fmax(b[3], cs[i].z[k] + m);
        }
}
static void cliff_restore(int idx) {
    double b[4] = { 1e9, -1e9, 1e9, -1e9 };
    int i;
    if (idx < 0 || idx >= ncsnap) return;
    cliffs_box(cliffs, ncliff, b);
    ncliff = ed_csnap[idx].n;
    memcpy(cliffs, ed_csnap[idx].c, sizeof(cliff_t) * ncliff);
    cliffs_box(cliffs, ncliff, b);
    for (i = idx; i < ncsnap; i++) free(ed_csnap[i].c);
    ncsnap = idx;
    ed_cln = 0; ed_dragging = 0;
    if (b[0] <= b[1]) cliffs_changed(b[0], b[2], b[1], b[3]);
}
static void do_undo(void) {
    if (!nundo) { snprintf(ed_msg, sizeof ed_msg, "nothing to undo"); return; }
    if (ed_undo[nundo - 1].cell == -1) nundo--;
    while (nundo && ed_undo[nundo - 1].cell != -1) {
        undo_t u = ed_undo[--nundo];
        if (u.kind == 4) { cliff_restore(u.cell); continue; }   /* (the cliffs as they were) */
        if (u.kind == 1) { height_set(u.cell % GN, u.cell / GN, u.was); ed_hf[u.cell] = u.was; ed_hdirty = 1; }
        else if (u.kind == 2) tov[u.cell] = (uint16_t)u.was;
        else if (u.kind == 3) tdg[u.cell] = (uint8_t)u.was;
        else mat[u.cell] = (uint8_t)u.was;
        bb_add(u.cell % GN, u.cell / GN);
    }
    ed_dirty_save = 1;
    if (ed_hdirty && bb_on) relight(bb_x0, bb_z0, bb_x1, bb_z1);
    recompute();
    snprintf(ed_msg, sizeof ed_msg, "undone");
}
static void save(void) {
    FILE *f = fopen(ed_path, "w");
    int i, n = 0;
    if (!f) { snprintf(ed_msg, sizeof ed_msg, "can't write %s", ed_path); return; }
    fprintf(f, "# r3d_edit: the ground over the generator's: heights (h x z height, the true ground) and vertex materials\n"
               "# (x z material), inland water (w x z), cliffs (c overhang m s x z x z ...); r3d_ref -matedit, the emulator\n");
    for (i = 0; i < GN * GN; i++)
        if (hraw[i] != ed_orig_h[i]) { fprintf(f, "h %d %d %d\n", i % GN, i / GN, hraw[i]); n++; }
    for (i = 0; i < GN * GN; i++)
        if (mat[i] != ed_orig[i]) { fprintf(f, "%d %d %d\n", i % GN, i / GN, mat[i]); n++; }
    for (i = 0; i < GN * GN; i++) {                     /* the triangles' own materials, their quads' diagonals */
        int k;
        for (k = 0; k < 4; k++) if ((tov[i] >> (4 * k)) & 15) { fprintf(f, "t %d %d %d %d\n", i % GN, i / GN, k, (tov[i] >> (4 * k)) & 15); n++; }
        if (tdg[i]) fprintf(f, "d %d %d %d\n", i % GN, i / GN, tdg[i] == 2);
    }
    for (i = 0; i < GN * GN; i++)                       /* inland water: w x z */
        if (iwat && iwat[i] && mat[i] <= 2 && mat[i]) { fprintf(f, "w %d %d\n", i % GN, i / GN); n++; }
    for (i = 0; i < ncliff; i++) {                     /* the cliffs: c overhang x z x z ... */
        int k;
        fprintf(f, "c %.2f m%d s%.2f", cliffs[i].over, cliffs[i].mat, cliffs[i].slope);
        for (k = 0; k < cliffs[i].n; k++) fprintf(f, " %.2f %.2f", cliffs[i].x[k], cliffs[i].z[k]);
        fprintf(f, "\n");
        n++;
    }
    if (sky_authored) {                                /* the sky: * ra dec level, K name a-b ... */
        int k;
        for (i = 0; i < nstar; i++) { fprintf(f, "* %.2f %.2f %d%c", star_ra[i], star_dec[i], star_lv[i], 10); n++; }
        for (i = 0; i < nskycon; i++) {
            char nm[24];
            snprintf(nm, sizeof nm, "%s", skycons[i].name[0] ? skycons[i].name : "unnamed");
            for (k = 0; nm[k]; k++) if (nm[k] == ' ') nm[k] = '_';
            fprintf(f, "K %s", nm);
            for (k = 0; k < skycons[i].n; k++) fprintf(f, " %d-%d", skycons[i].a[k], skycons[i].b[k]);
            fprintf(f, "%c", 10);
            n++;
        }
    }
    for (i = 0; i < nbound; i++) {                     /* the boundaries: b x z x z ... */
        int k;
        fprintf(f, bounds[i].oneway ? "b o" : "b");
        for (k = 0; k < bounds[i].n; k++) fprintf(f, " %.2f %.2f", bounds[i].x[k], bounds[i].z[k]);
        fprintf(f, "%c", 10);
        n++;
    }
    for (i = 0; i < nwzreg; i++) {                     /* the weather regions: b w<kind> x z x z ... (kept out of the walk, so not in bounds) */
        int k;
        fprintf(f, "b w%d", wzreg[i].kind);
        for (k = 0; k < wzreg[i].n; k++) fprintf(f, " %.2f %.2f", wzreg[i].x[k], wzreg[i].z[k]);
        fprintf(f, "%c", 10);
        n++;
    }
    for (i = 0; i < nroof; i++) {                      /* the roofs: r half-width [t thickness | h clearance] x z x z ... */
        int k;
        fprintf(f, "r %.2f m%d", roofs[i].half, roofs[i].mat);
        if (roofs[i].thick > 0) fprintf(f, " t%.1f", roofs[i].thick); else fprintf(f, " h%.1f", roofs[i].clear);
        if (roofs[i].crown != 0) fprintf(f, " k%.1f", roofs[i].crown);
        for (k = 0; k < roofs[i].n; k++) fprintf(f, " %.2f %.2f", roofs[i].x[k], roofs[i].z[k]);
        fprintf(f, "\n");
        n++;
    }
    fclose(f);
    ed_dirty_save = 0;
    snprintf(ed_msg, sizeof ed_msg, "saved %d edited cells", n);
}

/* ---- the picture ---- */
static void view_opts(void) {
    opt_matblend = ed_view <= 1;
    opt_mix = ed_view != 3;
    if (opt_mbsoft != (ed_view == 1 ? 0 : ed_soft)) {   /* the vertices' blend baked again, all of it */
        opt_mbsoft = ed_view == 1 ? 0 : ed_soft;
        mix_maps();
    }
}
static void render(void) {
    static uint8_t rec[REC_BYTES];
    stats st;
    int i;
    LARGE_INTEGER q0, q1, qf;
    QueryPerformanceFrequency(&qf); QueryPerformanceCounter(&q0);
    view_opts();
    {   /* the curvature by the height over the ground (the emulator's blend: k/4 on the ground to k at 110) */
        double alt = (ed_cam.y - (double)ground8(ed_cam.x, ed_cam.z) * HS / 256) / 256.0, t = (alt - 14) / (110 - 14);
        t = t < 0 ? 0 : t > 1 ? 1 : t;
        opt_curv = ed_globe ? ed_kfly : (int)lrint(ed_kwalk + (ed_kfly - ed_kwalk) * t);
    }
    ring_on = ed_hero;
    ring_x = ed_cam.x + (i64)(HERO_BACK * 256.0 * SIN[ed_cam.yaw & 1023] / 16384.0);
    ring_z = ed_cam.z + (i64)(HERO_BACK * 256.0 * SIN[(ed_cam.yaw + 256) & 1023] / 16384.0);
    memset(&st, 0, sizeof st);
    band_rows_set(0);
    vset_clear();
    ntri = 0;
    for (i = 0; i < RTX * RTY; i++) nbin[i] = 0;
    gather(&ed_cam, &st);
    raster(&st);
    silhouette();
    sky_fill();
    if (opt_fam) { fam_palette(); fam_resolve(); }
    encode();
    record(0, rec, -1);
    preview(0, ed_rgb);
    if (opt_split) split_rgb(ed_rgb);
    QueryPerformanceCounter(&q1);
    ed_ms = (q1.QuadPart - q0.QuadPart) * 1000.0 / qf.QuadPart;
}

static int same_tri(const tsrc_t *a, const etri *b) {
    int i, j, hit = 0;
    if (a->r != b->r) return 0;
    for (i = 0; i < 3; i++) for (j = 0; j < 3; j++) if (a->x[i] == b->x[j] && a->z[i] == b->z[j]) { hit++; break; }
    return hit == 3;
}
static int has_vert(const tsrc_t *a, const evert *v) {
    int i;
    if (a->r != v->r) return 0;
    for (i = 0; i < 3; i++) if (((a->x[i] - v->x) & (GN - 1)) == 0 && ((a->z[i] - v->z) & (GN - 1)) == 0) return 1;
    return 0;
}
/* a vertex on the screen (window pixels): 0 behind the camera */
static int vert_screen(int r, int x, int z, int *sx, int *sy) {
    vtx v;
    if (is_tin(r)) v = transform_q(&ed_cam, (i64)x * 16, (i64)z * 16, (i64)llround(nu_h(hgt, x / 16.0, z / 16.0) * 256));
    else if (opt_nudge) { npos p = nu_at(r, x, z); v = nu_tf(&ed_cam, &p, p.hg); }   /* (where -nudge moved it) */
    else v = transform(&ed_cam, x, z, CELL(hgt, x, z));
    if (v.cz < ZNEAR) return 0;
    project(&v);
    *sx = (int)(v.x * K / 16); *sy = (int)(v.y * K / 16);
    return 1;
}
/* the square a ground triangle lies in: its level's grid cell under the centroid */
static void tri_square(const tsrc_t *t, int *X, int *Z) {
    int s = 1 << t->r, mx = t->x[0] + t->x[1] + t->x[2], mz = t->z[0] + t->z[1] + t->z[2];
    *X = (int)floor(mx / 3.0 / s) * s; *Z = (int)floor(mz / 3.0 / s) * s;
}
static uint32_t mat_rgb(int m) {
    const uint8_t *c = m == 14 ? GRAYSTONE : PAL1_DAY[m & 15];
    return (uint32_t)((c[0] * 8) << 16 | (c[1] * 8) << 8 | c[2] * 8);
}
static void put(int x, int y, uint32_t c) { if (x >= 0 && y >= 0 && x < VW && y < VH) ed_px[y * VW + x] = c; }
static void marker(int sx, int sy, int r, uint32_t c) {   /* a square, two pixels of c inside one of black */
    int i, k;
    for (k = 0; k < 3; k++)
        for (i = -r + k; i <= r - k; i++) {
            uint32_t q = k == 2 ? 0 : c;
            put(sx + i, sy - r + k, q); put(sx + i, sy + r - k, q); put(sx - r + k, sy + i, q); put(sx + r - k, sy + i, q);
        }
    put(sx, sy, c); put(sx + 1, sy, c); put(sx, sy + 1, c); put(sx + 1, sy + 1, c);
}
static uint32_t tint(uint32_t c, uint32_t t) {
    int r = ((c >> 16 & 255) + (t >> 16 & 255)) / 2, g = ((c >> 8 & 255) + (t >> 8 & 255)) / 2, b = ((c & 255) + (t & 255)) / 2;
    return (uint32_t)(r << 16 | g << 8 | b);
}
static int mouse_ground(double *gx, double *gz);
static int cliff_nearest(double *gxo, double *gzo);
static int roof_nearest(void);
/* sky mode (5): the star picked, the constellation worked on, a new star's brightness, the latitude seen from, a name typed */
static int ed_ssel = -1, ed_scon = -1, ed_slv = 3, ed_slat = 0, ed_naming, ed_sky_sun, ed_sky_tod;
static int sky_star_at(double lim);
/* boundary mode (4): the line being drawn, a point being dragged, the guess's reach and slope */
static int ed_bln, ed_bdrag, ed_bdl, ed_bdp, ed_brad = 128, ed_bthr = 12;
static unsigned ed_bmats;                              /* the guess: these materials refused whatever their slope (a bit each) */
static float ed_blx[BOUND_MAXP], ed_blz[BOUND_MAXP], ed_bdx, ed_bdz;
static int bound_line_near(int *seg, double *dist);
static void compose(void) {
    int x, y, i, k;
    for (y = 0; y < SH; y++)
        for (x = 0; x < SW; x++) {
            const uint8_t *p = ed_rgb + (y * SW + x) * 3;
            uint32_t c = (uint32_t)(p[0] << 16 | p[1] << 8 | p[2]);
            int tid = fb_tid[y][x], sel = 0, hov = 0;
            if (tid >= 0 && tsrc[tid].r >= 0) {
                for (i = 0; i < nsel_t && !sel; i++) sel = same_tri(&tsrc[tid], &sel_t[i]);
                if (hov_tid >= 0 && ed_mode == 1) hov = same_tri(&tsrc[tid], (const etri *)&tsrc[hov_tid]);
            }
            if (ed_cells && tid >= 0 && tsrc[tid].r >= 0 && !is_tin(tsrc[tid].r)) {   /* the squares view: flat, its square's material */
                const tsrc_t *t = &tsrc[tid];
                int X, Z, om = t->r ? 0 : tri_override(t->x[0], t->z[0], t->x[1], t->z[1], t->x[2], t->z[2]);
                tri_square(t, &X, &Z);
                if (ed_cells == 2) {                   /* the flat triangles: the material two corners share; -nudge's: a border's, at its centroid */
                    int ml, ll, cx[3] = { t->x[0], t->x[1], t->x[2] }, cz[3] = { t->z[0], t->z[1], t->z[2] }, kk[3] = { 0, 0, 0 }, q;
                    npos P[3];
                    tri_ml(t->r, t->x[0], t->z[0], t->x[1], t->z[1], t->x[2], t->z[2], X, Z, &ml, &ll);
                    if (opt_nudge) {
                        for (q = 0; q < 3; q++) P[q] = nu_at(t->r, cx[q], cz[q]);
                        nu_label(t->r, cx, cz, kk, cx[0] + cx[1] + cx[2], cz[0] + cz[1] + cz[2], P, &ml);
                    }
                    if (!om && (ml == 5 || ml == 6)) ml = 4;   /* (the grass's shades one: its shading is the blend's) */
                    if (!om && ml == 8 && CELL(fmask, t->x[0], t->z[0])) ml = 7;   /* (and the forest floor's: 8 in a forest) */
                    c = mat_rgb(om ? om : ml);
                } else
                c = mat_rgb(om ? om : CELL(matL[t->r], X, Z));
                if (ed_mode == 0 && ed_cells == 1) {
                    for (i = 0; i < nsel_v && !sel; i++) sel = sel_v[i].r == t->r && sel_v[i].x == (X & (GN - 1)) && sel_v[i].z == (Z & (GN - 1));
                    if (hov_tid >= 0) { int hx, hz; tri_square(&tsrc[hov_tid], &hx, &hz); hov = tsrc[hov_tid].r == t->r && hx == X && hz == Z; }
                }
            }
            if (ed_marks && tid >= 0 && tsrc[tid].r >= 0 && !is_tin(tsrc[tid].r)) {   /* an edited corner: the triangle striped cyan */
                const tsrc_t *t = &tsrc[tid];
                int e = 0;
                if (!t->r && tri_override(t->x[0], t->z[0], t->x[1], t->z[1], t->x[2], t->z[2])) e = 1;
                for (i = 0; i < 3; i++) {              /* 1 a material edited, 2 only a height */
                    int id = (t->z[i] & (GN - 1)) * GN + (t->x[i] & (GN - 1));
                    if (mat[id] != ed_orig[id]) e = 1;
                    else if (!e && hraw[id] != ed_orig_h[id]) e = 2;
                }
                if (e == 1 && ((x + y) & 3) == 0) c = 0x00FFFF;
                if (e == 2 && !(x & 3) && !(y & 3)) c = 0xFFFF80;
            }
            if (sel) c = tint(c, 0xFF40FF);
            else if (hov) c = tint(c, 0xFFFFFF);
            for (k = 0; k < K * K; k++) ed_px[(y * K + k / K) * VW + x * K + k % K] = c;
            if (ed_edges && ed_cells == 1 && tid >= 0 && tsrc[tid].r >= 0 && !is_tin(tsrc[tid].r)) {   /* the squares view: the squares' edges */
                int tr = x + 1 < SW ? fb_tid[y][x + 1] : tid, tb = y + 1 < SH ? fb_tid[y + 1][x] : tid, X, Z, X2, Z2;
                tri_square(&tsrc[tid], &X, &Z);
                if (tr >= 0 && tsrc[tr].r >= 0) { tri_square(&tsrc[tr], &X2, &Z2); if (X2 != X || Z2 != Z) for (k = 0; k < K; k++) ed_px[(y * K + k) * VW + x * K + K - 1] = 0x202020; }
                if (tb >= 0 && tsrc[tb].r >= 0) { tri_square(&tsrc[tb], &X2, &Z2); if (X2 != X || Z2 != Z) for (k = 0; k < K; k++) ed_px[(y * K + K - 1) * VW + x * K + k] = 0x202020; }
            } else if (ed_edges && tid >= 0 && tsrc[tid].r >= 0) {   /* a ground triangle's edge: its neighbour another triangle */
                int tr = x + 1 < SW ? fb_tid[y][x + 1] : tid, tb = y + 1 < SH ? fb_tid[y + 1][x] : tid;
                uint32_t e = 0x202020;
                if (tr >= 0 && tr != tid && tsrc[tr].r >= 0 && !same_tri(&tsrc[tid], (const etri *)&tsrc[tr]))
                    for (k = 0; k < K; k++) ed_px[(y * K + k) * VW + x * K + K - 1] = e;
                if (tb >= 0 && tb != tid && tsrc[tb].r >= 0 && !same_tri(&tsrc[tid], (const etri *)&tsrc[tb]))
                    for (k = 0; k < K; k++) ed_px[(y * K + K - 1) * VW + x * K + k] = e;
            }
        }
    for (i = 0; i < nsel_v && ed_cells != 1; i++) {
        int sx, sy;
        if (vert_screen(sel_v[i].r, sel_v[i].x, sel_v[i].z, &sx, &sy)) marker(sx, sy, 9, 0xFF40FF);
    }
    if (ed_mode == 0 && ed_cells != 1 && hov_tid >= 0 && hov_corner >= 0) {
        int sx, sy;
        if (vert_screen(tsrc[hov_tid].r, tsrc[hov_tid].x[hov_corner], tsrc[hov_tid].z[hov_corner], &sx, &sy)) marker(sx, sy, 8, 0xFFFFFF);
    }
    {   /* the cliffs' lines (cyan; the one being drawn yellow), on the ground at their top; ticks on the top's side
           (the left, walking along it); in cliff mode the points of the cliff by the mouse (to drag), the dragged
           point where it is, and from the last point drawn to the mouse */
        int i2, k2, near_c = ed_mode == 3 && !ed_cln ? cliff_nearest(NULL, NULL) : -1;
        double mgx = 0, mgz = 0;
        int have_m = ed_mode == 3 && mouse_ground(&mgx, &mgz);
        for (i2 = 0; i2 <= ncliff; i2++) {
            static float xs[CLIFF_MAXP + 1], zs[CLIFF_MAXP + 1];
            int n = i2 < ncliff ? cliffs[i2].n : ed_cln, band = 0;
            uint32_t col = i2 < ncliff ? 0x40FFFF : 0xFFFF40;
            memcpy(xs, i2 < ncliff ? cliffs[i2].x : ed_clx, sizeof(float) * n); memcpy(zs, i2 < ncliff ? cliffs[i2].z : ed_clz, sizeof(float) * n);
            if (i2 < ncliff && ed_dragging && i2 == ed_dragc && ed_dragp < n) {
                xs[ed_dragp] = ed_dragx; zs[ed_dragp] = ed_dragz; col = 0xFFFF40;
                if (cl_closed(&cliffs[i2]) && (ed_dragp == 0 || ed_dragp == n - 1)) { xs[0] = xs[n - 1] = ed_dragx; zs[0] = zs[n - 1] = ed_dragz; }
            }
            if (i2 == ncliff && n >= 3 && have_m && hypot(mgx - xs[0], mgz - zs[0]) < 1.2) { mgx = xs[0]; mgz = zs[0]; }   /* (by its first point: a click closes the loop) */
            if (i2 == ncliff && n && have_m && n < CLIFF_MAXP) { xs[n] = (float)mgx; zs[n] = (float)mgz; n++; band = 1; }   /* (to the mouse) */
            for (k2 = 0; k2 + 1 < n; k2++) {
                double dx = xs[k2 + 1] - xs[k2], dz = zs[k2 + 1] - zs[k2], l = hypot(dx, dz) + 1e-9, nx = -dz / l, nz = dx / l, u;
                int nd = (int)ceil(l * 3), q, nt = (int)floor(l / 2.0), on, sx, sy;
                uint32_t c2 = band && k2 + 2 == n ? 0xFFFFC0 : col;   /* (to the mouse: paler) */
                if (nd < 8) nd = 8;
                for (q = 0; q <= nd; q++) {
                    double x = xs[k2] + dx * q / nd, z = zs[k2] + dz * q / nd, hh = cliff_h(x + nx * 0.3, z + nz * 0.3, &on);   /* (its left: the top) */
                    vtx v = transform_q(&ed_cam, (i64)llround(x * 256), (i64)llround(z * 256), (i64)llround(hh * 256));
                    if (v.cz < ZNEAR) continue;
                    project(&v);
                    sx = (int)(v.x * K / 16); sy = (int)(v.y * K / 16);
                    put(sx, sy, c2); put(sx + 1, sy, c2); put(sx, sy + 1, c2); put(sx + 1, sy + 1, c2);
                }
                if (nt < 1) nt = 1;
                for (q = 0; q < nt; q++)                    /* the ticks: toward the top */
                    for (u = 0.2; u <= 1.01; u += 0.2) {
                        double x = xs[k2] + dx * (q + 0.5) / nt + nx * u, z = zs[k2] + dz * (q + 0.5) / nt + nz * u, hh = cliff_h(xs[k2] + dx * (q + 0.5) / nt + nx * 0.3, zs[k2] + dz * (q + 0.5) / nt + nz * 0.3, &on);
                        vtx v = transform_q(&ed_cam, (i64)llround(x * 256), (i64)llround(z * 256), (i64)llround(hh * 256));
                        if (v.cz < ZNEAR) continue;
                        project(&v);
                        sx = (int)(v.x * K / 16); sy = (int)(v.y * K / 16);
                        put(sx, sy, c2); put(sx + 1, sy, c2); put(sx, sy + 1, c2); put(sx + 1, sy + 1, c2);
                    }
            }
            for (k2 = 0; k2 < n - band && (i2 == ncliff || i2 == near_c || (ed_dragging && i2 == ed_dragc)); k2++) {   /* its points */
                int sx, sy, on;
                double hh = cliff_h(xs[k2], zs[k2], &on);
                vtx v = transform_q(&ed_cam, (i64)llround(xs[k2] * 256), (i64)llround(zs[k2] * 256), (i64)llround(hh * 256));
                if (v.cz < ZNEAR) continue;
                project(&v);
                sx = (int)(v.x * K / 16); sy = (int)(v.y * K / 16);
                marker(sx, sy, ed_dragging && i2 == ed_dragc && k2 == ed_dragp ? 6 : 4, col);
            }
        }
    }
    if (ed_mode == 5) {   /* the constellations' lines (the one worked on yellow, the rest blue), the picked star and the one under the mouse */
        int i2, k2, q, hov = sky_star_at(5);
        for (i2 = 0; i2 < nskycon; i2++)
            for (k2 = 0; k2 < skycons[i2].n; k2++) {
                double a[3], b2[3], ax, ay, bx, by;
                uint32_t col = i2 == ed_scon ? 0xFFFF40 : 0x6090E0;
                if (skycons[i2].a[k2] >= nstar || skycons[i2].b[k2] >= nstar) continue;
                star_dir(skycons[i2].a[k2], a); star_dir(skycons[i2].b[k2], b2);
                if (a[1] <= BODY_LOW || b2[1] <= BODY_LOW || !sky_project(a, &ax, &ay) || !sky_project(b2, &bx, &by)) continue;
                for (q = 0; q <= 24; q++) {
                    int sx = (int)((ax + (bx - ax) * q / 24 + 0.5) * K), sy = (int)((ay + (by - ay) * q / 24 + 0.5) * K);
                    put(sx, sy, col); put(sx + 1, sy, col);
                }
            }
        for (i2 = 0; i2 < nstar; i2++) {
            double a[3], ax, ay;
            if (i2 != ed_ssel && i2 != hov) continue;
            star_dir(i2, a);
            if (a[1] <= BODY_LOW || !sky_project(a, &ax, &ay)) continue;
            marker((int)((ax + 0.5) * K), (int)((ay + 0.5) * K), i2 == ed_ssel ? 6 : 4, i2 == ed_ssel ? 0xFFFF40 : 0xFFFFFF);
        }
    }
    if (ed_mode == 4) {   /* the boundaries within 240 cells of the camera (magenta; the one by the mouse and the one drawn yellow, its points marked) */
        int i2, k2, q, near_l = ed_bln || ed_bdrag ? (ed_bdrag ? ed_bdl : -1) : bound_line_near(NULL, NULL);
        double ccx = ed_cam.x / 256.0, ccz = ed_cam.z / 256.0, mgx = 0, mgz = 0;
        int have_m = mouse_ground(&mgx, &mgz);
        for (i2 = 0; i2 <= nbound; i2++) {
            static float xs[BOUND_MAXP + 1], zs[BOUND_MAXP + 1];
            int n = i2 < nbound ? bounds[i2].n : ed_bln;
            uint32_t col = i2 == nbound || i2 == near_l ? 0xFFFF40 : i2 < nbound && bounds[i2].oneway ? 0xFFA040 : 0xFF40FF;   /* (a one-way line orange, ticks toward the side it lets through to) */
            if (!n) continue;
            memcpy(xs, i2 < nbound ? bounds[i2].x : ed_blx, sizeof(float) * n); memcpy(zs, i2 < nbound ? bounds[i2].z : ed_blz, sizeof(float) * n);
            if (i2 < nbound && fabs(wnear(xs[0], ccx) - ccx) > 240 + 130 && fabs(wnear(zs[0], ccz) - ccz) > 240 + 130) continue;
            if (ed_bdrag && i2 == ed_bdl) { xs[ed_bdp] = ed_bdx; zs[ed_bdp] = ed_bdz; }
            if (i2 == nbound && have_m && n < BOUND_MAXP) { xs[n] = (float)mgx; zs[n] = (float)mgz; n++; }
            for (k2 = 0; k2 + 1 < n; k2++) {
                double ax = wnear(xs[k2], ccx), az = wnear(zs[k2], ccz), dx = xs[k2 + 1] - xs[k2], dz = zs[k2 + 1] - zs[k2], l = hypot(dx, dz);
                int nd = (int)ceil(l * 3);
                if (fabs(ax - ccx) > 240 || fabs(az - ccz) > 240) continue;
                if (nd < 2) nd = 2;
                for (q = 0; q <= nd; q++) {
                    double x = ax + dx * q / nd, z = az + dz * q / nd;
                    vtx v = transform_q(&ed_cam, (i64)llround(x * 256), (i64)llround(z * 256), (i64)llround((tin_h(x, z) + 0.5) * 256));
                    int sx, sy;
                    if (v.cz < ZNEAR) continue;
                    project(&v);
                    sx = (int)(v.x * K / 16); sy = (int)(v.y * K / 16);
                    put(sx, sy, col); put(sx + 1, sy, col); put(sx, sy + 1, col); put(sx + 1, sy + 1, col);
                }
                if (i2 < nbound && bounds[i2].oneway && l > 1e-6)   /* (its ticks: to its right, the way over it) */
                    for (q = 1; q <= 4; q++) {
                        double x = ax + dx / 2 + dz / l * q * 0.3, z = az + dz / 2 - dx / l * q * 0.3;
                        vtx v = transform_q(&ed_cam, (i64)llround(x * 256), (i64)llround(z * 256), (i64)llround((tin_h(x, z) + 0.5) * 256));
                        int sx, sy;
                        if (v.cz < ZNEAR) continue;
                        project(&v);
                        sx = (int)(v.x * K / 16); sy = (int)(v.y * K / 16);
                        put(sx, sy, col); put(sx + 1, sy, col); put(sx, sy + 1, col); put(sx + 1, sy + 1, col);
                    }
            }
            for (k2 = 0; k2 < (i2 == nbound ? ed_bln : n) && (i2 == nbound || i2 == near_l); k2++) {
                vtx v = transform_q(&ed_cam, (i64)llround(wnear(xs[k2], ccx) * 256), (i64)llround(wnear(zs[k2], ccz) * 256), (i64)llround((tin_h(xs[k2], zs[k2]) + 0.5) * 256));
                if (v.cz < ZNEAR) continue;
                project(&v);
                marker((int)(v.x * K / 16), (int)(v.y * K / 16), ed_bdrag && i2 == ed_bdl && k2 == ed_bdp ? 6 : 4, col);
            }
        }
    }
    if (ed_mode == 3) {   /* the roofs' outlines (orange; the one by the mouse yellow): their two sides, their ends, on their tops */
        static rstn RS[ROOF_MAXS];
        int i2, j2, q, near_r = ed_cln ? -1 : roof_nearest();
        for (i2 = 0; i2 < nroof; i2++) {
            const roof_t *Rf = &roofs[i2];
            int ns = roof_stations(Rf, RS, ROOF_MAXS);
            uint32_t col = i2 == near_r ? 0xFFFF40 : 0xFFA040;
            for (j2 = 0; j2 < ns; j2++)
                for (q = 0; q <= 12; q++) {
                    double ee = -1 + q / 6.0, top, und, x, z;
                    vtx v;
                    int sx, sy;
                    if (j2 && j2 < ns - 1 && q && q < 12) continue;   /* (between its ends: its sides only) */
                    roof_eval(Rf, RS[j2].x, RS[j2].z, RS[j2].nx, RS[j2].nz, j2 == 0 ? 0.2 : j2 == ns - 1 ? -0.2 : 0, ee, &top, &und);
                    x = RS[j2].x + RS[j2].nx * Rf->half * ee; z = RS[j2].z + RS[j2].nz * Rf->half * ee;
                    v = transform_q(&ed_cam, (i64)llround(x * 256), (i64)llround(z * 256), (i64)llround(top * 256));
                    if (v.cz < ZNEAR) continue;
                    project(&v);
                    sx = (int)(v.x * K / 16); sy = (int)(v.y * K / 16);
                    put(sx, sy, col); put(sx + 1, sy, col); put(sx, sy + 1, col); put(sx + 1, sy + 1, col);
                }
        }
    }
    if (ed_mode == 2 && hov_tid >= 0 && hov_corner >= 0) {   /* the sculpt brush: its rim, dots on the ground */
        int cx = tsrc[hov_tid].x[hov_corner], cz = tsrc[hov_tid].z[hov_corner], a;
        if (is_tin(tsrc[hov_tid].r)) { cx = (int)lrint(cx / 16.0); cz = (int)lrint(cz / 16.0); }
        for (a = 0; a < 48; a++) {
            int x = (int)lrint(cx + (ed_rad + 0.5) * cos(a * M_PI / 24)), z = (int)lrint(cz + (ed_rad + 0.5) * sin(a * M_PI / 24)), sx, sy;
            vtx v = transform(&ed_cam, x, z, CELL(hgt, x, z));
            if (v.cz < ZNEAR) continue;
            project(&v);
            sx = (int)(v.x * K / 16); sy = (int)(v.y * K / 16);
            put(sx, sy, 0xFFFF40); put(sx + 1, sy, 0xFFFF40); put(sx, sy + 1, 0xFFFF40); put(sx + 1, sy + 1, 0xFFFF40);
        }
        { int sx, sy; if (vert_screen(is_tin(tsrc[hov_tid].r) ? 0 : tsrc[hov_tid].r, cx, cz, &sx, &sy)) marker(sx, sy, 5, 0xFFFF40); }
    }
}

/* ---- the pick ---- */
static void pick(void) {
    int px = ed_mx / K, py = ed_my / K, k, best = -1;
    long bd = 0;
    hov_tid = hov_corner = -1;
    if (ed_mx < 0 || px < 0 || py < 0 || px >= SW || py >= SH) return;
    if (fb_tid[py][px] < 0 || tsrc[fb_tid[py][px]].r < 0) return;
    hov_tid = fb_tid[py][px];
    for (k = 0; k < 3; k++) {
        int sx, sy;
        long d;
        if (!vert_screen(tsrc[hov_tid].r, tsrc[hov_tid].x[k], tsrc[hov_tid].z[k], &sx, &sy)) continue;
        d = (long)(sx - ed_mx) * (sx - ed_mx) + (long)(sy - ed_my) * (sy - ed_my);
        if (best < 0 || d < bd) { best = k; bd = d; }
    }
    hov_corner = best < 0 ? 0 : best;
}
/* the ground under the mouse: where it lies in its triangle (on the screen), cells; 0 none */
static int mouse_ground(double *gx, double *gz) {
    int sx[3], sy[3], k;
    double cx[3], cz[3], D, w0, w1;
    if (hov_tid < 0) return 0;
    for (k = 0; k < 3; k++) {
        if (!vert_screen(tsrc[hov_tid].r, tsrc[hov_tid].x[k], tsrc[hov_tid].z[k], &sx[k], &sy[k])) return 0;
        cx[k] = is_tin(tsrc[hov_tid].r) ? tsrc[hov_tid].x[k] / 16.0 : tsrc[hov_tid].x[k];
        cz[k] = is_tin(tsrc[hov_tid].r) ? tsrc[hov_tid].z[k] / 16.0 : tsrc[hov_tid].z[k];
    }
    D = (double)(sy[1] - sy[2]) * (sx[0] - sx[2]) + (double)(sx[2] - sx[1]) * (sy[0] - sy[2]);
    if (fabs(D) < 1e-9) { *gx = cx[hov_corner]; *gz = cz[hov_corner]; return 1; }
    w0 = ((double)(sy[1] - sy[2]) * (ed_mx - sx[2]) + (double)(sx[2] - sx[1]) * (ed_my - sy[2])) / D;
    w1 = ((double)(sy[2] - sy[0]) * (ed_mx - sx[2]) + (double)(sx[0] - sx[2]) * (ed_my - sy[2])) / D;
    w0 = w0 < 0 ? 0 : w0 > 1 ? 1 : w0; w1 = w1 < 0 ? 0 : w1 > 1 - w0 ? 1 - w0 : w1;
    *gx = w0 * cx[0] + w1 * cx[1] + (1 - w0 - w1) * cx[2];
    *gz = w0 * cz[0] + w1 * cz[1] + (1 - w0 - w1) * cz[2];
    return 1;
}
/* the cliffs changed round cells x0..x1, z0..z1: their tiles' lists, and the mesh there made again */
static void cliffs_changed(double x0, double z0, double x1, double z1) {
    cliff_tiles();
    flow_bake((int)floor(x0) - 12, (int)floor(z0) - 12, (int)ceil(x1) + 12, (int)ceil(z1) + 12);   /* (a cliff parts a stream's bodies) */
    tin_rebuild((int)floor(x0) - 4, (int)floor(z0) - 4, (int)ceil(x1) + 4, (int)ceil(z1) + 4);
    ed_dirty_save = 1;
    /* (drawn again by the key or click that did it) */
}
static void cliff_box(const float *x, const float *z, int n, double *b) {
    int k;
    b[0] = b[2] = 1e9; b[1] = b[3] = -1e9;
    for (k = 0; k < n; k++) { b[0] = fmin(b[0], x[k]); b[1] = fmax(b[1], x[k]); b[2] = fmin(b[2], z[k]); b[3] = fmax(b[3], z[k]); }
}
/* a cliff's side moved D units at its line, less to none ed_cramp cells off (side 1 its top's, -1 its foot's);
   in the undo's open group */
static void cliff_lift(const cliff_t *C, double D, int side) {
    double b[4], W = ed_cramp < 2 ? 2 : ed_cramp, area = 0;
    int x, z, k, inside = 0;
    cliff_box(C->x, C->z, C->n, b);
    if (cl_closed(C)) {                                    /* a loop: which side its inside is (its left, if it runs the way its area's sign says) */
        for (k = 0; k + 1 < C->n; k++) area += (double)C->x[k] * C->z[k + 1] - (double)C->x[k + 1] * C->z[k];
        inside = area > 0 ? 1 : -1;
    }
    if (inside == side) {                                  /* its inside moved: all of it, level (a mesa's top, a pit's floor), not a ramp */
        for (z = (int)floor(b[2]); z <= (int)ceil(b[3]); z++)
            for (x = (int)floor(b[0]); x <= (int)ceil(b[1]); x++) {
                double d, nx, nz, t;
                int sd, id = ((z & (GN - 1)) * GN) + (x & (GN - 1)), h, in = 0;
                if (cliff_near(x, z, 2.0, &d, &sd, &nx, &nz) && &cliffs[cl_last] == C) in = sd == side;
                else for (k = 0; k + 1 < C->n; k++)        /* (off its line: inside by the crossings) */
                    if ((C->z[k] > z) != (C->z[k + 1] > z) && x < C->x[k] + (C->x[k + 1] - C->x[k]) * (z - C->z[k]) / (C->z[k + 1] - C->z[k])) in ^= 1;
                if (!in) continue;
                t = ed_hf[id] + D;
                t = t < 0 ? 0 : t > 250 ? 250 : t;
                h = (int)lrint(t);
                if (h == hraw[id]) { ed_hf[id] = (float)t; continue; }
                undo_push2(id, hraw[id], 1);
                ed_hf[id] = (float)t;
                height_set(x, z, h);
                bb_add(x, z);
            }
        if (bb_on) { ed_hdirty = 1; relight(bb_x0, bb_z0, bb_x1, bb_z1); recompute(); }
        return;
    }
    for (z = (int)floor(b[2] - W); z <= (int)ceil(b[3] + W); z++)
        for (x = (int)floor(b[0] - W); x <= (int)ceil(b[1] + W); x++) {
            double d, nx, nz, t;
            int sd, id = ((z & (GN - 1)) * GN) + (x & (GN - 1)), h;
            if (!cliff_near(x, z, W, &d, &sd, &nx, &nz) || sd != side || &cliffs[cl_last] != C) continue;
            t = ed_hf[id] + D * (1 - d / W);
            t = t < 0 ? 0 : t > 250 ? 250 : t;
            h = (int)lrint(t);
            if (h == hraw[id]) { ed_hf[id] = (float)t; continue; }
            undo_push2(id, hraw[id], 1);
            ed_hf[id] = (float)t;
            height_set(x, z, h);
            bb_add(x, z);
        }
    if (bb_on) { ed_hdirty = 1; relight(bb_x0, bb_z0, bb_x1, bb_z1); recompute(); }
}
static void cliff_finish(void) {
    double b[4];
    cliff_t *C;
    if (ed_cln < 2) { snprintf(ed_msg, sizeof ed_msg, "a cliff needs two points at least"); return; }
    if (ncliff >= CLIFF_MAX) { snprintf(ed_msg, sizeof ed_msg, "too many cliffs (%d)", CLIFF_MAX); return; }
    cliff_snap();
    C = &cliffs[ncliff++];
    C->n = ed_cln; C->over = ed_over; C->slope = ed_slope; C->mat = ed_cmat ? ed_cmat : CL_MAT;
    memcpy(C->x, ed_clx, sizeof(float) * ed_cln); memcpy(C->z, ed_clz, sizeof(float) * ed_cln);
    if (cl_closed(C) && ed_craise) {                       /* a loop with a height: a mesa (over 0) or a pit (under), whichever way round it was drawn */
        double area = 0;
        int k;
        for (k = 0; k + 1 < C->n; k++) area += (double)C->x[k] * C->z[k + 1] - (double)C->x[k + 1] * C->z[k];
        if ((area > 0) != (ed_craise > 0))                 /* (its inside the top for a mesa, the foot for a pit: turned round if not) */
            for (k = 0; k < C->n / 2; k++) {
                float t = C->x[k]; C->x[k] = C->x[C->n - 1 - k]; C->x[C->n - 1 - k] = t;
                t = C->z[k]; C->z[k] = C->z[C->n - 1 - k]; C->z[C->n - 1 - k] = t;
            }
    }
    cliff_box(C->x, C->z, C->n, b);
    cliff_tiles();
    if (ed_craise > 0) cliff_lift(C, ed_craise, 1);       /* (in one gesture: its top side up) */
    else if (ed_craise < 0) cliff_lift(C, ed_craise, -1); /* (... or its foot's side down) */
    cliffs_changed(b[0] - ed_cramp, b[2] - ed_cramp, b[1] + ed_cramp, b[3] + ed_cramp);
    undo_mark();
    if (ed_craise) snprintf(ed_msg, sizeof ed_msg, "cliff %d: %d points, its %s %s %.0f units (Ctrl+Z undoes it)", ncliff, ed_cln, ed_craise > 0 ? "top side" : "foot's side", ed_craise > 0 ? "up" : "down", fabs(ed_craise));
    else snprintf(ed_msg, sizeof ed_msg, "cliff %d: %d points (its ticks' side the top: , . raise it, or the sculpt brush started on it)", ncliff, ed_cln);
    ed_cln = 0;
}
static int cliff_nearest(double *gxo, double *gzo) {   /* the cliff within 3 cells of the mouse, or -1 */
    double gx, gz, best = 3;
    int i, k, bi = -1;
    if (!mouse_ground(&gx, &gz)) return -1;
    for (i = 0; i < ncliff; i++)
        for (k = 0; k + 1 < cliffs[i].n; k++) {
            double ax = cliffs[i].x[k], az = cliffs[i].z[k], dx = cliffs[i].x[k + 1] - ax, dz = cliffs[i].z[k + 1] - az, l2 = dx * dx + dz * dz, u, d;
            if (l2 < 1e-12) continue;
            u = ((gx - ax) * dx + (gz - az) * dz) / l2; u = u < 0 ? 0 : u > 1 ? 1 : u;
            d = hypot(gx - ax - u * dx, gz - az - u * dz);
            if (d < best) { best = d; bi = i; }
        }
    if (gxo) *gxo = gx;
    if (gzo) *gzo = gz;
    return bi;
}
/* the cliff point within lim cells of the mouse (its cliff, its number), or 0 */
static int cliff_point_near(double lim, int *ci, int *pi) {
    double gx, gz, best = lim;
    int i, k, got = 0;
    if (!mouse_ground(&gx, &gz)) return 0;
    for (i = 0; i < ncliff; i++)
        for (k = 0; k < cliffs[i].n; k++) {
            double d = hypot(gx - cliffs[i].x[k], gz - cliffs[i].z[k]);
            if (d < best) { best = d; *ci = i; *pi = k; got = 1; }
        }
    return got;
}
static void cliff_edit_done(int bi, const double *b0) {   /* the cliff bi changed (b0: its box before): the mesh, the undo's group ended */
    double b[4];
    cliff_box(cliffs[bi].x, cliffs[bi].z, cliffs[bi].n, b);
    if (b0) { b[0] = fmin(b[0], b0[0]); b[1] = fmax(b[1], b0[1]); b[2] = fmin(b[2], b0[2]); b[3] = fmax(b[3], b0[3]); }
    cliffs_changed(b[0] - cliffs[bi].slope - cliffs[bi].over, b[2] - cliffs[bi].slope - cliffs[bi].over, b[1] + cliffs[bi].slope + cliffs[bi].over, b[3] + cliffs[bi].slope + cliffs[bi].over);
    undo_mark();
}
/* a cliff's line moved (a point dragged, or taken out): the step goes with it. A cell the line passed over (its
   side of the old line not its side of the new, within M cells of both) takes the height of the nearest cell that
   kept its side and is on the cell's new one: the top's ground comes forward to the new edge, or the foot's does.
   (Without it the line left its face behind: a raised top with the line across it.) In the undo's open group */
static int poly_side(const float *xs, const float *zs, int n, double px, double pz, double *dist) {
    double best = 1e18;
    int k, sd = 0;
    for (k = 0; k + 1 < n; k++) {
        double ax = xs[k], az = zs[k], dx = xs[k + 1] - ax, dz = zs[k + 1] - az, l2 = dx * dx + dz * dz, u, ex, ez, d;
        if (l2 < 1e-12) continue;
        u = ((px - ax) * dx + (pz - az) * dz) / l2; u = u < 0 ? 0 : u > 1 ? 1 : u;
        ex = px - ax - u * dx; ez = pz - az - u * dz; d = ex * ex + ez * ez;
        if (d < best) { best = d; sd = (px - ax) * -dz + (pz - az) * dx >= 0 ? 1 : -1; }
    }
    *dist = sqrt(best);
    return sd;
}
static void cliff_reside(const float *ox, const float *oz, int on, const cliff_t *C, double M) {
    double b[4], bo[4];
    int x, z, n = 0, cap = 0, i, j, q;
    struct { int x, z, h; } *ch = NULL;
    cliff_box(C->x, C->z, C->n, b); cliff_box(ox, oz, on, bo);
    b[0] = fmin(b[0], bo[0]); b[1] = fmax(b[1], bo[1]); b[2] = fmin(b[2], bo[2]); b[3] = fmax(b[3], bo[3]);
    for (z = (int)floor(b[2] - M); z <= (int)ceil(b[3] + M); z++)
        for (x = (int)floor(b[0] - M); x <= (int)ceil(b[1] + M); x++) {
            double d0, d1, bd = 1e18;
            int s0 = poly_side(ox, oz, on, x, z, &d0), s1 = poly_side(C->x, C->z, C->n, x, z, &d1), bh = -1;
            if (s0 == s1 || d0 > M || d1 > M) continue;
            for (j = -16; j <= 16; j++)                    /* the nearest cell that kept its side, on this one's new side */
                for (i = -16; i <= 16; i++) {
                    double e0, e1, e = (double)i * i + (double)j * j;
                    if (e >= bd) continue;
                    if (poly_side(C->x, C->z, C->n, x + i, z + j, &e1) != s1 || poly_side(ox, oz, on, x + i, z + j, &e0) != s1) continue;
                    bd = e; bh = CELL(hraw, x + i, z + j);
                }
            if (bh < 0 || bh == CELL(hraw, x, z)) continue;
            if (n == cap) { cap = cap ? cap * 2 : 256; ch = realloc(ch, cap * sizeof *ch); }
            ch[n].x = x; ch[n].z = z; ch[n].h = bh; n++;
        }
    for (q = 0; q < n; q++) {
        int id = ((ch[q].z & (GN - 1)) * GN) + (ch[q].x & (GN - 1));
        undo_push2(id, hraw[id], 1);
        ed_hf[id] = (float)ch[q].h;
        height_set(ch[q].x, ch[q].z, ch[q].h);
        bb_add(ch[q].x, ch[q].z);
    }
    free(ch);
    if (bb_on) { ed_hdirty = 1; relight(bb_x0, bb_z0, bb_x1, bb_z1); recompute(); }
}
static void cliff_drag_end(void) {                    /* the dragged point let go: it moves there */
    double b0[4];
    cliff_t *C = &cliffs[ed_dragc];
    ed_dragging = 0;
    if (ed_dragc >= ncliff || ed_dragp >= C->n) return;
    if (hypot(ed_dragx - C->x[ed_dragp], ed_dragz - C->z[ed_dragp]) < 0.05) return;
    cliff_box(C->x, C->z, C->n, b0);
    cliff_snap();
    {
        static float ox[CLIFF_MAXP], oz[CLIFF_MAXP];
        double M = hypot(ed_dragx - C->x[ed_dragp], ed_dragz - C->z[ed_dragp]) + 1.5;
        memcpy(ox, C->x, sizeof(float) * C->n); memcpy(oz, C->z, sizeof(float) * C->n);
        {   int lp = cl_closed(C) && (ed_dragp == 0 || ed_dragp == C->n - 1);
            C->x[ed_dragp] = ed_dragx; C->z[ed_dragp] = ed_dragz;
            if (lp) { C->x[0] = C->x[C->n - 1] = ed_dragx; C->z[0] = C->z[C->n - 1] = ed_dragz; }   /* (a loop's first is its last) */
        }
        cliff_tiles();
        cliff_reside(ox, oz, C->n, C, M);                 /* (the step goes with the line) */
    }
    cliff_edit_done(ed_dragc, b0);
    snprintf(ed_msg, sizeof ed_msg, "cliff %d: point %d moved (Ctrl+Z undoes it)", ed_dragc + 1, ed_dragp + 1);
}
static void cliff_insert(void) {                      /* I: a point into the cliff by the mouse, where the mouse is along it */
    double gx, gz, best = 3, bu = 0;
    int i, k, bi = -1, bk = 0;
    cliff_t *C;
    if (!mouse_ground(&gx, &gz)) return;
    for (i = 0; i < ncliff; i++)
        for (k = 0; k + 1 < cliffs[i].n; k++) {
            double ax = cliffs[i].x[k], az = cliffs[i].z[k], dx = cliffs[i].x[k + 1] - ax, dz = cliffs[i].z[k + 1] - az, l2 = dx * dx + dz * dz, u, d;
            if (l2 < 1e-12) continue;
            u = ((gx - ax) * dx + (gz - az) * dz) / l2; u = u < 0 ? 0 : u > 1 ? 1 : u;
            d = hypot(gx - ax - u * dx, gz - az - u * dz);
            if (d < best) { best = d; bi = i; bk = k; bu = u; }
        }
    if (bi < 0) { snprintf(ed_msg, sizeof ed_msg, "no cliff within 3 cells of the mouse"); return; }
    C = &cliffs[bi];
    if (C->n >= CLIFF_MAXP) { snprintf(ed_msg, sizeof ed_msg, "cliff %d has its %d points", bi + 1, CLIFF_MAXP); return; }
    if (bu < 0.02 || bu > 0.98) { snprintf(ed_msg, sizeof ed_msg, "on a point already (drag it)"); return; }
    cliff_snap();
    memmove(&C->x[bk + 2], &C->x[bk + 1], sizeof(float) * (C->n - bk - 1));
    memmove(&C->z[bk + 2], &C->z[bk + 1], sizeof(float) * (C->n - bk - 1));
    C->x[bk + 1] = (float)(C->x[bk] + (C->x[bk + 2] - C->x[bk]) * bu);
    C->z[bk + 1] = (float)(C->z[bk] + (C->z[bk + 2] - C->z[bk]) * bu);
    C->n++;
    cliff_edit_done(bi, NULL);
    snprintf(ed_msg, sizeof ed_msg, "cliff %d: a point added (%d now): drag it", bi + 1, C->n);
}
static void cliff_remove_point(void) {                /* X: the point by the mouse out of its cliff */
    double b0[4];
    int ci, pi;
    cliff_t *C;
    if (!cliff_point_near(1.5, &ci, &pi)) { snprintf(ed_msg, sizeof ed_msg, "no cliff point within 1.5 cells of the mouse"); return; }
    C = &cliffs[ci];
    if (C->n <= 2) { snprintf(ed_msg, sizeof ed_msg, "cliff %d has two points only (Del removes the cliff)", ci + 1); return; }
    if (cl_closed(C) && (pi == 0 || pi == C->n - 1 || C->n <= 4)) { snprintf(ed_msg, sizeof ed_msg, pi == 0 || pi == C->n - 1 ? "a loop's first point stays (drag it, or take out another)" : "a loop needs three corners"); return; }
    cliff_box(C->x, C->z, C->n, b0);
    cliff_snap();
    {
        static float ox[CLIFF_MAXP], oz[CLIFF_MAXP];
        int on = C->n, a = pi ? pi - 1 : 1, bq = pi + 1 < on ? pi + 1 : on - 2;
        double ax = C->x[a], az = C->z[a], dx = C->x[bq] - ax, dz = C->z[bq] - az, M;
        M = fabs((C->x[pi] - ax) * -dz + (C->z[pi] - az) * dx) / (hypot(dx, dz) + 1e-9) + 1.5;   /* (how far the line moves: the point off its neighbours' line) */
        if (pi == 0 || pi == on - 1) M = hypot(C->x[pi] - C->x[a], C->z[pi] - C->z[a]) + 1.5;
        memcpy(ox, C->x, sizeof(float) * on); memcpy(oz, C->z, sizeof(float) * on);
        memmove(&C->x[pi], &C->x[pi + 1], sizeof(float) * (C->n - pi - 1));
        memmove(&C->z[pi], &C->z[pi + 1], sizeof(float) * (C->n - pi - 1));
        C->n--;
        cliff_tiles();
        if (pi != 0 && pi != on - 1) cliff_reside(ox, oz, on, C, M);   /* (an end taken off: the cliff shorter, its ground as it is) */
    }
    cliff_edit_done(ci, b0);
    snprintf(ed_msg, sizeof ed_msg, "cliff %d: a point removed (%d left)", ci + 1, C->n);
}
static void cliff_flip(void) {                        /* P: the cliff by the mouse the other way round: its top the other side */
    int bi = cliff_nearest(NULL, NULL), k;
    cliff_t *C;
    if (bi < 0) { snprintf(ed_msg, sizeof ed_msg, "no cliff within 3 cells of the mouse"); return; }
    C = &cliffs[bi];
    cliff_snap();
    for (k = 0; k < C->n / 2; k++) {
        float t = C->x[k]; C->x[k] = C->x[C->n - 1 - k]; C->x[C->n - 1 - k] = t;
        t = C->z[k]; C->z[k] = C->z[C->n - 1 - k]; C->z[C->n - 1 - k] = t;
    }
    cliff_edit_done(bi, NULL);
    snprintf(ed_msg, sizeof ed_msg, "cliff %d flipped: its top the other side now (the ticks)", bi + 1);
}
static void cliff_height(double step) {               /* , . : the top side of the cliff by the mouse up or down (none by it: the next cliff's height) */
    int bi = cliff_nearest(NULL, NULL);
    if (bi < 0 || ed_cln) {
        ed_craise = (float)fmax(-80, fmin(120, ed_craise + step));
        snprintf(ed_msg, sizeof ed_msg, ed_craise > 0 ? "the next cliff: Enter raises its top side %.0f units" : ed_craise < 0 ? "the next cliff: Enter lowers its foot's side %.0f units" : "the next cliff: a line only (no height)", fabs(ed_craise));
        return;
    }
    cliff_snap();
    cliff_lift(&cliffs[bi], step, 1);
    cliff_edit_done(bi, NULL);
    snprintf(ed_msg, sizeof ed_msg, "cliff %d: its top side %s %.0f units", bi + 1, step > 0 ? "up" : "down", fabs(step));
}
static void cliff_overhang(double step) {              /* [ ]: the overhang of the cliff by the mouse (and the next one's) */
    int bi = cliff_nearest(NULL, NULL);
    double b[4];
    if (bi < 0) { ed_over = (float)fmax(0, fmin(6, ed_over + step)); snprintf(ed_msg, sizeof ed_msg, "the next cliff's overhang: %.1f cells (none by the mouse)", ed_over); return; }
    cliff_snap();
    cliffs[bi].over = (float)fmax(0, fmin(6, cliffs[bi].over + step));
    ed_over = cliffs[bi].over;
    cliff_box(cliffs[bi].x, cliffs[bi].z, cliffs[bi].n, b);
    cliffs_changed(b[0], b[2], b[1], b[3]);
    undo_mark();
    snprintf(ed_msg, sizeof ed_msg, "cliff %d: overhang %.1f cells%s", bi + 1, cliffs[bi].over, cliffs[bi].over ? "" : " (straight down)");
}
static void cliff_set(int what, double v) {           /* the cliff by the mouse's (and the next one's): 0 material, 1 slope (by v) */
    int bi = cliff_nearest(NULL, NULL);
    double b[4];
    if (what == 0) ed_cmat = (int)v; else ed_slope = (float)fmax(0, fmin(12, ed_slope + v));
    if (bi < 0) {
        if (what) snprintf(ed_msg, sizeof ed_msg, "the next cliff's slope: %.1f cells (none by the mouse)", ed_slope);
        else snprintf(ed_msg, sizeof ed_msg, "the next cliff's material: %s (none by the mouse)", MNAME[ed_cmat & 15]);
        return;
    }
    cliff_snap();
    if (what == 0) cliffs[bi].mat = (int)v;
    else { cliffs[bi].slope = (float)fmax(0, fmin(12, cliffs[bi].slope + v)); ed_slope = cliffs[bi].slope; }
    cliff_box(cliffs[bi].x, cliffs[bi].z, cliffs[bi].n, b);
    cliffs_changed(b[0] - cliffs[bi].slope - 12, b[2] - cliffs[bi].slope - 12, b[1] + cliffs[bi].slope + 12, b[3] + cliffs[bi].slope + 12);
    undo_mark();
    if (what == 0) snprintf(ed_msg, sizeof ed_msg, "cliff %d: %s", bi + 1, MNAME[cliffs[bi].mat & 15]);
    else snprintf(ed_msg, sizeof ed_msg, "cliff %d: slope %.1f cells%s", bi + 1, cliffs[bi].slope, cliffs[bi].slope ? " (its overhang off while sloped)" : " (straight down)");
}
/* a ravine's walls: a cliff line along each edge of the stroke's path (its points 2 cells apart at least, its
   top outside: the left edge along the path, the right one back along it) */
static void trench_cliffs(void) {
    static float px[LIFT_MAXC], pz[LIFT_MAXC];
    int n = 0, k, side, R = ed_rad < 1 ? 1 : ed_rad;
    double off = R + 0.3;
    for (k = 0; k < ntr; k++)                            /* the path, thinned */
        if (!n || hypot(tr_cx[k] - px[n - 1], tr_cz[k] - pz[n - 1]) >= 2.0 || k == ntr - 1) { px[n] = (float)tr_cx[k]; pz[n] = (float)tr_cz[k]; n++; }
    if (n < 2) return;
    if (n > CLIFF_MAXP) {                                /* (too many: every m-th) */
        int m = (n + CLIFF_MAXP - 1) / CLIFF_MAXP, q = 0;
        for (k = 0; k < n; k += m) { px[q] = px[k]; pz[q] = pz[k]; q++; }
        if (px[q - 1] != px[n - 1] || pz[q - 1] != pz[n - 1]) { if (q < CLIFF_MAXP) q++; px[q - 1] = px[n - 1]; pz[q - 1] = pz[n - 1]; }
        n = q;
    }
    cliff_snap_raw();                                    /* (in the stroke's group: Ctrl+Z takes the walls with the trench) */
    for (side = 0; side < 2 && ncliff < CLIFF_MAX; side++) {
        cliff_t *C = &cliffs[ncliff];
        double b[4];
        C->n = n; C->over = 0; C->slope = 0; C->mat = ed_cmat ? ed_cmat : CL_MAT;
        for (k = 0; k < n; k++) {
            int a = k ? k - 1 : 0, c = k + 1 < n ? k + 1 : n - 1, q = side ? n - 1 - k : k;
            double dx = px[c] - px[a], dz = pz[c] - pz[a], l = hypot(dx, dz) + 1e-9, nx = -dz / l, nz = dx / l;
            /* the left edge: off along the path's left normal (its top, the outside, on its left along the path);
               the right edge: off along its right, the line back along the path (so its left is the outside too) */
            double ox = side ? -nx : nx, oz = side ? -nz : nz;
            C->x[q] = (float)(px[k] + ox * off); C->z[q] = (float)(pz[k] + oz * off);
        }
        ncliff++;
        cliff_box(C->x, C->z, C->n, b);
        cliffs_changed(b[0], b[2], b[1], b[3]);
    }
    snprintf(ed_msg, sizeof ed_msg, "ravine: its walls two cliffs (%d now; Del in cliff mode removes one)", ncliff);
}
/* ---- sky mode (Tab: the sixth): the stars and the constellations (r3d_ref.c: star_ra ..., skycon_t) ----
 * The view is the night sky from where the camera stands (the sun's clock on, at midnight; - = the hour), the
 * stars by the latitude at the true rate (-skylat 1). [ ] the latitude it is seen from instead (60 north to 60
 * south by 15, or here).
 *   click in the sky: a star there (its brightness 1 2 3), picked. Click a star: it is picked; with one picked
 *   already and a constellation worked on, a line between the two is put in (or taken out), and the clicked one
 *   is picked: a figure is drawn star to star. Esc: none picked.
 *   C: a new constellation (worked on); , . the one before, the next; N: its name typed (Enter ends);
 *   X: its lines out (the constellation gone). Del: the picked star (or the one under the mouse) out, its lines too.
 *   G: 150 faint stars scattered more (a ground for the figures).
 * The first change takes the sky as it is (the 400 scattered, if the edits had none) as the world's: saved */
static void sky_mode_set(int on) {
    if (on) { ed_sky_sun = opt_sun; ed_sky_tod = sun_tod; opt_sun = 1; sun_tod = 512; opt_skylat = 1; stars_scatter(); }
    else { opt_sun = ed_sky_sun; sun_tod = ed_sky_tod; sky_phi_force = 1e9; ed_slat = 0; ed_naming = 0; }
    ed_ssel = -1;
}
static int sky_star_at(double lim) {                     /* the star within lim picture pixels of the mouse, or -1 */
    double mx = (double)ed_mx / K, my = (double)ed_my / K, best = lim;
    int i, bi = -1;
    for (i = 0; i < nstar; i++) {
        double sv[3], px, py, d;
        star_dir(i, sv);
        if (sv[1] <= BODY_LOW || !sky_project(sv, &px, &py)) continue;
        d = hypot(px + 0.5 - mx, py + 0.5 - my);
        if (d < best) { best = d; bi = i; }
    }
    return bi;
}
static void sky_own(void) { sky_authored = 1; ed_dirty_save = 1; }
static void sky_star_del(int i) {
    int k, q, o;
    memmove(&star_ra[i], &star_ra[i + 1], sizeof(double) * (nstar - i - 1)); memmove(&star_dec[i], &star_dec[i + 1], sizeof(double) * (nstar - i - 1));
    memmove(&star_lv[i], &star_lv[i + 1], sizeof(int) * (nstar - i - 1));
    nstar--;
    for (k = 0; k < nskycon; k++) {
        for (q = o = 0; q < skycons[k].n; q++) {
            int a = skycons[k].a[q], b = skycons[k].b[q];
            if (a == i || b == i) continue;
            skycons[k].a[o] = (uint16_t)(a > i ? a - 1 : a); skycons[k].b[o] = (uint16_t)(b > i ? b - 1 : b); o++;
        }
        skycons[k].n = o;
    }
    if (ed_ssel == i) ed_ssel = -1; else if (ed_ssel > i) ed_ssel--;
    sky_own();
}
static void sky_click(void) {
    int hit = sky_star_at(5), k;
    if (hit >= 0) {
        if (ed_ssel >= 0 && ed_ssel != hit && ed_scon >= 0) {     /* a line between the two: in, or out if it was there */
            skycon_t *C = &skycons[ed_scon];
            for (k = 0; k < C->n; k++) if ((C->a[k] == ed_ssel && C->b[k] == hit) || (C->a[k] == hit && C->b[k] == ed_ssel)) break;
            if (k < C->n) { memmove(&C->a[k], &C->a[k + 1], sizeof(uint16_t) * (C->n - k - 1)); memmove(&C->b[k], &C->b[k + 1], sizeof(uint16_t) * (C->n - k - 1)); C->n--; snprintf(ed_msg, sizeof ed_msg, "%s: the line out (%d left)", C->name, C->n); }
            else if (C->n < SKY_MAXL) { C->a[C->n] = (uint16_t)ed_ssel; C->b[C->n] = (uint16_t)hit; C->n++; snprintf(ed_msg, sizeof ed_msg, "%s: a line (%d now)", C->name, C->n); }
            else snprintf(ed_msg, sizeof ed_msg, "%s is full (%d lines)", C->name, SKY_MAXL);
            sky_own();
        } else if (ed_ssel >= 0 && ed_ssel != hit) snprintf(ed_msg, sizeof ed_msg, "star %d picked (C: a constellation to draw lines in)", hit);
        else snprintf(ed_msg, sizeof ed_msg, "star %d picked: brightness %d", hit, star_lv[hit]);
        ed_ssel = hit;
        return;
    }
    {   /* a new star where the click is, if it is in the sky */
        double x1 = ((double)ed_mx / K - 120) / opt_focal, cyv = (96 - (double)ed_my / K) / opt_focal;
        double syw = SIN[ed_cam.yaw & 1023] / 16384.0, cyw = SIN[(ed_cam.yaw + 256) & 1023] / 16384.0, sp = SIN[ed_cam.pitch & 1023] / 16384.0, cp = SIN[(ed_cam.pitch + 256) & 1023] / 16384.0;
        double w1 = cyv * cp - sp, z1 = cyv * sp + cp, sv[3], ra, dec;
        sv[0] = x1 * cyw + z1 * syw; sv[1] = w1; sv[2] = -x1 * syw + z1 * cyw;
        if (hov_tid >= 0 || sv[1] / sqrt(sv[0] * sv[0] + sv[1] * sv[1] + sv[2] * sv[2]) < 0.02) { snprintf(ed_msg, sizeof ed_msg, "a star: click in the sky (look up: right-drag)"); return; }
        if (nstar >= NSTARS) { snprintf(ed_msg, sizeof ed_msg, "the sky is full (%d stars)", NSTARS); return; }
        star_undir(sv, &ra, &dec);
        star_ra[nstar] = ra; star_dec[nstar] = dec; star_lv[nstar] = ed_slv;
        ed_ssel = nstar++;
        sky_own();
        snprintf(ed_msg, sizeof ed_msg, "star %d: brightness %d, %.0f degrees %s of the sky's equator", ed_ssel, ed_slv, fabs(dec) * 360 / 1024, dec >= 0 ? "north" : "south");
    }
}
static int sky_key(WPARAM wp) {                           /* a key in sky mode: 1 taken */
    static const int LATS[10] = { 1000, 60, 45, 30, 15, 0, -15, -30, -45, -60 };   /* (1000: here) */
    int i;
    if (wp == VK_OEM_MINUS || wp == VK_OEM_PLUS) { sun_tod = (sun_tod + (wp == VK_OEM_PLUS ? 16 : 1008)) & 1023; snprintf(ed_msg, sizeof ed_msg, "the hour: %.1f of 24 (12: midnight)", sun_tod * 24.0 / 1024); }
    else if (wp == VK_OEM_4 || wp == VK_OEM_6) {
        ed_slat = (ed_slat + (wp == VK_OEM_6 ? 1 : 9)) % 10;
        sky_phi_force = LATS[ed_slat] == 1000 ? 1e9 : -LATS[ed_slat] * 1024.0 / 360;
        if (LATS[ed_slat] == 1000) snprintf(ed_msg, sizeof ed_msg, "the sky as seen from here"); else snprintf(ed_msg, sizeof ed_msg, "the sky as seen from %d degrees %s", abs(LATS[ed_slat]), LATS[ed_slat] > 0 ? "north" : LATS[ed_slat] < 0 ? "south" : "(the equator)");
    }
    else if (wp >= '1' && wp <= '3') {
        ed_slv = (int)wp - '0';
        if (ed_ssel >= 0) { star_lv[ed_ssel] = ed_slv; sky_own(); snprintf(ed_msg, sizeof ed_msg, "star %d: brightness %d", ed_ssel, ed_slv); }
        else snprintf(ed_msg, sizeof ed_msg, "a new star's brightness: %d", ed_slv);
    }
    else if (wp == 'C') {
        if (nskycon >= SKY_MAXC) { snprintf(ed_msg, sizeof ed_msg, "%d constellations at most", SKY_MAXC); return 1; }
        memset(&skycons[nskycon], 0, sizeof skycons[0]);
        snprintf(skycons[nskycon].name, sizeof skycons[0].name, "Constellation %d", nskycon + 1);
        ed_scon = nskycon++;
        sky_own();
        snprintf(ed_msg, sizeof ed_msg, "%s: pick a star, then click the next ones (N: its name)", skycons[ed_scon].name);
    }
    else if (wp == VK_OEM_COMMA || wp == VK_OEM_PERIOD) {
        if (!nskycon) { snprintf(ed_msg, sizeof ed_msg, "no constellation yet (C: a new one)"); return 1; }
        ed_scon = (ed_scon + (wp == VK_OEM_PERIOD ? 1 : nskycon - 1) + (ed_scon < 0)) % nskycon;
        snprintf(ed_msg, sizeof ed_msg, "%s (%d lines)", skycons[ed_scon].name, skycons[ed_scon].n);
    }
    else if (wp == 'N') {
        if (ed_scon < 0) { snprintf(ed_msg, sizeof ed_msg, "N: a constellation first (C, or , .)"); return 1; }
        ed_naming = 1; skycons[ed_scon].name[0] = 0;
        snprintf(ed_msg, sizeof ed_msg, "its name: type it, Enter ends");
    }
    else if (wp == 'X') {
        if (ed_scon < 0) return 1;
        memmove(&skycons[ed_scon], &skycons[ed_scon + 1], sizeof skycons[0] * (nskycon - ed_scon - 1)); nskycon--;
        ed_scon = nskycon ? ed_scon % nskycon : -1;
        sky_own();
        snprintf(ed_msg, sizeof ed_msg, "constellation gone (%d left; its stars stay)", nskycon);
    }
    else if (wp == VK_DELETE) {
        i = ed_ssel >= 0 ? ed_ssel : sky_star_at(5);
        if (i < 0) { snprintf(ed_msg, sizeof ed_msg, "Del: a star picked, or the mouse on one"); return 1; }
        sky_star_del(i);
        snprintf(ed_msg, sizeof ed_msg, "star out (%d left)", nstar);
    }
    else if (wp == 'G') {
        int n0 = nstar;
        for (i = 0; i < 150 && nstar < NSTARS; i++) {
            uint32_t h1 = hash2(nstar * 7 + 911, 17 + n0), h2 = hash2(nstar * 13 + 77, 29 + n0);
            star_ra[nstar] = (h1 & 0xFFFF) / 65536.0 * 1024; star_dec[nstar] = asin(2 * ((h2 & 0xFFFF) / 65536.0) - 1) * 1024 / (2 * M_PI); star_lv[nstar] = 1;
            nstar++;
        }
        sky_own();
        snprintf(ed_msg, sizeof ed_msg, "%d faint stars more (%d now, %d at most)", nstar - n0, nstar, NSTARS);
    }
    else if (wp == VK_ESCAPE) ed_ssel = -1;
    else return 0;
    return 1;
}
/* ---- boundary mode (Tab: the fifth): where a walker may not go (bound_t, r3d_ref.c; the rule and the guess in
 * w3d.c). Nothing of it is drawn in the game.
 *   N: the guess, in the box of ed_brad cells round the mouse ( [ ] halve, double it; 2048: the whole world), by the
 *      slope ( - = : the ground's range over a cell's 3 x 3 vertices, 12 the pass map's own): the lines wholly in
 *      the box are made again, the rest kept.
 *   click: a point of a new line; Enter ends it; on its first point: a loop; Backspace a point back; Esc drops it.
 *   drag a point (of the line by the mouse); I: a point in at the mouse; X: the point out; Del: the line out.
 *   O: the line by the mouse one-way (crossed from its left to its right: its ticks' side) or not; P: turned round.
 *   1-9, 0: that material refused by the guess whatever its slope (the snow, the rocks), or by its slope again.
 * A long outline is several lines end to end (BOUND_MAXP points each): a dragged end takes the next line's with
 * it. Not in the undo ---- */
static int bound_line_near(int *seg, double *dist) {     /* the line within 3 cells of the mouse (its segment), or -1 */
    double gx, gz, best = 3;
    int i, k, bi = -1, bk = 0;
    if (!mouse_ground(&gx, &gz)) return -1;
    for (i = 0; i < nbound; i++) {
        if (fabs(wnear(bounds[i].x[0], gx) - gx) > 140 || fabs(wnear(bounds[i].z[0], gz) - gz) > 140) continue;
        for (k = 0; k + 1 < bounds[i].n; k++) {
            double ax = wnear(bounds[i].x[k], gx), az = wnear(bounds[i].z[k], gz), dx = bounds[i].x[k + 1] - bounds[i].x[k], dz = bounds[i].z[k + 1] - bounds[i].z[k], l2 = dx * dx + dz * dz, u, d;
            if (l2 < 1e-12) continue;
            u = ((gx - ax) * dx + (gz - az) * dz) / l2; u = u < 0 ? 0 : u > 1 ? 1 : u;
            d = hypot(gx - ax - u * dx, gz - az - u * dz);
            if (d < best) { best = d; bi = i; bk = k; }
        }
    }
    if (seg) *seg = bk;
    if (dist) *dist = best;
    return bi;
}
static int bound_point_near(double lim, int *li, int *pi) {   /* a point of the line by the mouse within lim of it */
    double gx, gz, best = lim;
    int i = bound_line_near(NULL, NULL), k, bk = -1;
    if (i < 0 || !mouse_ground(&gx, &gz)) return 0;
    for (k = 0; k < bounds[i].n; k++) {
        double d = hypot(wnear(bounds[i].x[k], gx) - gx, wnear(bounds[i].z[k], gz) - gz);
        if (d < best) { best = d; bk = k; }
    }
    if (bk < 0) return 0;
    *li = i; *pi = bk;
    return 1;
}
static void bound_changed(void) { bound_stale = 1; ed_dirty_save = 1; }
static void bound_move_point(float ox, float oz, float nx, float nz) {   /* every point there (a loop's two ends, the next line's end) */
    int i, k;
    for (i = 0; i < nbound; i++)
        for (k = 0; k < bounds[i].n; k++)
            if (fabs(bounds[i].x[k] - ox) < 1e-3 && fabs(bounds[i].z[k] - oz) < 1e-3) { bounds[i].x[k] = nx; bounds[i].z[k] = nz; }
}
static void bound_drag_end(void) {
    ed_bdrag = 0;
    if (ed_bdl < nbound && ed_bdp < bounds[ed_bdl].n) bound_move_point(bounds[ed_bdl].x[ed_bdp], bounds[ed_bdl].z[ed_bdp], ed_bdx, ed_bdz);
    bound_changed();
    snprintf(ed_msg, sizeof ed_msg, "boundary %d: point %d moved", ed_bdl + 1, ed_bdp + 1);
}
static void bound_finish(void) {
    bound_t *B;
    if (ed_bln < 2) { snprintf(ed_msg, sizeof ed_msg, "a boundary needs two points at least"); return; }
    B = bound_new();
    B->n = ed_bln;
    memcpy(B->x, ed_blx, sizeof(float) * ed_bln); memcpy(B->z, ed_blz, sizeof(float) * ed_bln);
    ed_bln = 0;
    bound_changed();
    snprintf(ed_msg, sizeof ed_msg, "boundary %d: %d points (%d lines now)", nbound, B->n, nbound);
}
static void bound_click(HWND w) {
    double gx, gz;
    int li, pi;
    if (!ed_bln && bound_point_near(1.0, &li, &pi)) {
        ed_bdrag = 1; ed_bdl = li; ed_bdp = pi; ed_bdx = bounds[li].x[pi]; ed_bdz = bounds[li].z[pi];
        SetCapture(w);
        snprintf(ed_msg, sizeof ed_msg, "boundary %d: point %d ... (let go where it should be)", li + 1, pi + 1);
    }
    else if (ed_bln >= 3 && ed_bln < BOUND_MAXP && mouse_ground(&gx, &gz) && hypot(gx - ed_blx[0], gz - ed_blz[0]) < 1.2) {
        ed_blx[ed_bln] = ed_blx[0]; ed_blz[ed_bln] = ed_blz[0]; ed_bln++;
        bound_finish();
    }
    else if (ed_bln < BOUND_MAXP && mouse_ground(&gx, &gz)) {
        ed_blx[ed_bln] = (float)gx; ed_blz[ed_bln] = (float)gz; ed_bln++;
        snprintf(ed_msg, sizeof ed_msg, "boundary: %d points (Enter ends it, Backspace takes one back, Esc drops it)", ed_bln);
    }
}
static void bound_guess_here(void) {
    double gx, gz;
    int made, was = nbound, x0, z0, x1, z1;
    if (ed_brad >= 2048) { x0 = 0; z0 = 0; x1 = GN - 1; z1 = GN - 1; }
    else {
        if (!mouse_ground(&gx, &gz)) { snprintf(ed_msg, sizeof ed_msg, "the guess: the mouse on the ground first (its box is round it)"); return; }
        x0 = (int)floor(gx) - ed_brad; z0 = (int)floor(gz) - ed_brad; x1 = (int)floor(gx) + ed_brad; z1 = (int)floor(gz) + ed_brad;
    }
    made = bound_guess(x0, z0, x1, z1, ed_bthr, ed_bmats);
    bound_index();
    bound_changed();
    snprintf(ed_msg, sizeof ed_msg, "the guess, %s, slope %d: %d lines made (%d before, %d now; %d segments)", ed_brad >= 2048 ? "the whole world" : "the box round the mouse", ed_bthr, made, was, nbound, nbseg);
}
static int bound_key(WPARAM wp) {                         /* a key in boundary mode: 1 taken */
    int i, k;
    if (wp == VK_RETURN) bound_finish();
    else if (wp == VK_BACK) { if (ed_bln) ed_bln--; }
    else if (wp == VK_ESCAPE) { ed_bln = 0; snprintf(ed_msg, sizeof ed_msg, "boundary dropped"); }
    else if (wp == 'N') bound_guess_here();
    else if (wp >= '0' && wp <= '9' && !(GetAsyncKeyState(VK_SHIFT) & 0x8000)) {   /* a material refused by the guess whatever its slope, or not */
        int mi = wp == '0' ? 9 : (int)wp - '1', m = MATS[mi].m & 15;
        if (m <= 2) { snprintf(ed_msg, sizeof ed_msg, "water is the pass map's (no walker goes on it)"); return 1; }
        ed_bmats ^= 1u << m;
        snprintf(ed_msg, sizeof ed_msg, "the guess: %s %s (N guesses again)", mat_name(mi), (ed_bmats >> m) & 1 ? "is off limits whatever its slope" : "by its slope, as the rest");
    }
    else if (wp == 'O' || wp == 'P') {                   /* the line by the mouse: one-way or not; turned round (its left the other side) */
        i = bound_line_near(NULL, NULL);
        if (i < 0) { snprintf(ed_msg, sizeof ed_msg, "%c: the mouse by a boundary", (char)wp); return 1; }
        if (wp == 'O') bounds[i].oneway ^= 1;
        else for (k = 0; k < bounds[i].n / 2; k++) {
            float tx = bounds[i].x[k], tz = bounds[i].z[k];
            bounds[i].x[k] = bounds[i].x[bounds[i].n - 1 - k]; bounds[i].z[k] = bounds[i].z[bounds[i].n - 1 - k];
            bounds[i].x[bounds[i].n - 1 - k] = tx; bounds[i].z[bounds[i].n - 1 - k] = tz;
        }
        bound_changed();
        snprintf(ed_msg, sizeof ed_msg, "boundary %d: %s", i + 1, wp == 'P' ? "turned round" : bounds[i].oneway ? "one-way: over it toward its ticks only (a ledge to drop off)" : "two-sided");
    }
    else if (wp == VK_OEM_4) { ed_brad = ed_brad > 32 ? ed_brad / 2 : 32; snprintf(ed_msg, sizeof ed_msg, "the guess's box: %d cells each way", ed_brad); }
    else if (wp == VK_OEM_6) { ed_brad = ed_brad < 2048 ? ed_brad * 2 : 2048; if (ed_brad >= 2048) snprintf(ed_msg, sizeof ed_msg, "the guess: the whole world"); else snprintf(ed_msg, sizeof ed_msg, "the guess's box: %d cells each way", ed_brad); }
    else if (wp == VK_OEM_MINUS) { ed_bthr = ed_bthr > 4 ? ed_bthr - 2 : 4; snprintf(ed_msg, sizeof ed_msg, "the guess's slope: %d units over a cell's 3 x 3 vertices (lower: more refused)", ed_bthr); }
    else if (wp == VK_OEM_PLUS) { ed_bthr = ed_bthr < 60 ? ed_bthr + 2 : 60; snprintf(ed_msg, sizeof ed_msg, "the guess's slope: %d units over a cell's 3 x 3 vertices (higher: less refused)", ed_bthr); }
    else if (wp == VK_DELETE) {
        i = bound_line_near(NULL, NULL);
        if (i < 0) { snprintf(ed_msg, sizeof ed_msg, "no boundary within 3 cells of the mouse"); return 1; }
        memmove(&bounds[i], &bounds[i + 1], sizeof(bound_t) * (nbound - i - 1)); nbound--;
        bound_changed();
        snprintf(ed_msg, sizeof ed_msg, "boundary deleted (%d left; not in the undo)", nbound);
    }
    else if (wp == 'I') {
        double gx, gz;
        i = bound_line_near(&k, NULL);
        if (i < 0 || !mouse_ground(&gx, &gz)) { snprintf(ed_msg, sizeof ed_msg, "I: the mouse by a boundary (the point goes in its nearest segment)"); return 1; }
        if (bounds[i].n >= BOUND_MAXP) { snprintf(ed_msg, sizeof ed_msg, "boundary %d is full (%d points)", i + 1, BOUND_MAXP); return 1; }
        memmove(&bounds[i].x[k + 2], &bounds[i].x[k + 1], sizeof(float) * (bounds[i].n - k - 1)); memmove(&bounds[i].z[k + 2], &bounds[i].z[k + 1], sizeof(float) * (bounds[i].n - k - 1));
        bounds[i].x[k + 1] = (float)wnear(gx, bounds[i].x[k]); bounds[i].z[k + 1] = (float)wnear(gz, bounds[i].z[k]); bounds[i].n++;
        bound_changed();
        snprintf(ed_msg, sizeof ed_msg, "boundary %d: a point in (%d now)", i + 1, bounds[i].n);
    }
    else if (wp == 'X') {
        if (!bound_point_near(1.5, &i, &k)) { snprintf(ed_msg, sizeof ed_msg, "X: the mouse on a boundary's point"); return 1; }
        if (bounds[i].n <= 2) { memmove(&bounds[i], &bounds[i + 1], sizeof(bound_t) * (nbound - i - 1)); nbound--; snprintf(ed_msg, sizeof ed_msg, "boundary deleted (its last segment)"); }
        else {
            memmove(&bounds[i].x[k], &bounds[i].x[k + 1], sizeof(float) * (bounds[i].n - k - 1)); memmove(&bounds[i].z[k], &bounds[i].z[k + 1], sizeof(float) * (bounds[i].n - k - 1));
            bounds[i].n--;
            snprintf(ed_msg, sizeof ed_msg, "boundary %d: the point out (%d left)", i + 1, bounds[i].n);
        }
        bound_changed();
    }
    else return 0;
    return 1;
}
/* ---- the roofs: land bridges and tunnels (John, 2026-11-11; see roof_t, r3d_ref.c) ----
 * In cliff mode: draw the way under it (a line along the passage: a ravine's floor, a cut through a hill), then B:
 * the line is a roof. Or two points bank to bank across the gap (both on ground 6 units over the ground between
 * them): a bridge there, roof_span cells of the passage (- = over it: its length). Its half width is found: from the line's middle out each side to where the ground has risen
 * 6 units (the passage's banks: a ravine's cliffs exactly), the line moved to the middle between them. Shorter than
 * ROOF_CAMLEN it is a land bridge (a thickness), else a tunnel (a clearance over the floor). By the mouse (over
 * it): [ ] its half width, , . its thickness or clearance, B the other kind, Del removes it. Not in the undo. */
static int roof_nearest(void) {                          /* the roof whose top the mouse is on (on the screen: the mouse's ground is the mesh's, hidden by it), or -1 */
    static rstn RS[ROOF_MAXS];
    int i, j, e, q;
    for (i = 0; i < nroof; i++) {
        const roof_t *Rf = &roofs[i];
        int ns = roof_stations(Rf, RS, ROOF_MAXS), pok = 0;
        double px[2] = { 0, 0 }, py[2] = { 0, 0 };
        for (j = 0; j < ns; j++) {
            double qx[2], qy[2];
            int ok = 1;
            for (e = 0; e < 2 && ok; e++) {
                double ee = e ? 1 : -1, top, und;
                vtx v;
                roof_eval(Rf, RS[j].x, RS[j].z, RS[j].nx, RS[j].nz, j == 0 ? 0.2 : j == ns - 1 ? -0.2 : 0, ee, &top, &und);
                v = transform_q(&ed_cam, (i64)llround((RS[j].x + RS[j].nx * Rf->half * ee) * 256), (i64)llround((RS[j].z + RS[j].nz * Rf->half * ee) * 256), (i64)llround(top * 256));
                if (v.cz < ZNEAR) { ok = 0; break; }
                project(&v);
                qx[e] = v.x * K / 16.0; qy[e] = v.y * K / 16.0;
            }
            if (j && ok && pok) {                        /* the piece's four corners round: the mouse on one side of all its edges */
                double X[4] = { px[0], px[1], qx[1], qx[0] }, Y[4] = { py[0], py[1], qy[1], qy[0] };
                int pos = 0, neg = 0;
                for (q = 0; q < 4; q++) {
                    double cr = (X[(q + 1) & 3] - X[q]) * (ed_my - Y[q]) - (Y[(q + 1) & 3] - Y[q]) * (ed_mx - X[q]);
                    if (cr > 0) pos++; else if (cr < 0) neg++;
                }
                if (!pos || !neg) return i;
            }
            px[0] = qx[0]; px[1] = qx[1]; py[0] = qy[0]; py[1] = qy[1]; pok = ok;
        }
    }
    return -1;
}
static void roof_changed(const roof_t *Rf) {
    double b[4];
    cliff_box(Rf->x, Rf->z, Rf->n, b);
    tin_rebuild((int)floor(b[0] - Rf->half) - 4, (int)floor(b[2] - Rf->half) - 4, (int)ceil(b[1] + Rf->half) + 4, (int)ceil(b[3] + Rf->half) + 4);
    ed_dirty_save = 1;
}
static double roof_bank(double x, double z, double nx, double nz, double fl) {   /* from (x, z) along (nx, nz): where the ground is 6 units over fl, cells; -1 none in 10 */
    double d, lo, hi;
    int q;
    for (d = 0.25; d <= 10; d += 0.25)
        if (tin_h(x + nx * d, z + nz * d) > fl + 6) {
            lo = d - 0.25; hi = d;
            for (q = 0; q < 6; q++) { double m = (lo + hi) / 2; if (tin_h(x + nx * m, z + nz * m) > fl + 6) hi = m; else lo = m; }
            return hi;
        }
    return -1;
}
static void roof_mid(const roof_t *Rf, double *x, double *z, double *nx, double *nz, double *len) {   /* its line's middle, its left normal there, its length */
    double tot = 0, s;
    int k;
    for (k = 0; k + 1 < Rf->n; k++) tot += hypot(Rf->x[k + 1] - Rf->x[k], Rf->z[k + 1] - Rf->z[k]);
    *len = tot; s = tot / 2;
    *x = Rf->x[0]; *z = Rf->z[0]; *nx = 0; *nz = 1;
    for (k = 0; k + 1 < Rf->n; k++) {
        double dx = Rf->x[k + 1] - Rf->x[k], dz = Rf->z[k + 1] - Rf->z[k], l = hypot(dx, dz);
        if (l < 1e-9) continue;
        if (s <= l || k + 2 == Rf->n) { *x = Rf->x[k] + dx * s / l; *z = Rf->z[k] + dz * s / l; *nx = -dz / l; *nz = dx / l; return; }
        s -= l;
    }
}
static double roof_span = 3;                             /* a bridge drawn across its gap: this long along the passage (its deck's width), cells */
static void roof_finish(void) {
    roof_t *Rf;
    double mx, mz, nx, nz, len, fl, dL, dR, bank;
    int k;
    if (ed_cln < 2) { snprintf(ed_msg, sizeof ed_msg, "a roof needs two points at least: the way under it"); return; }
    if (ed_cln > ROOF_MAXP) { snprintf(ed_msg, sizeof ed_msg, "a roof's line: %d points at most", ROOF_MAXP); return; }
    if (nroof >= ROOF_MAX) { snprintf(ed_msg, sizeof ed_msg, "too many roofs (%d)", ROOF_MAX); return; }
    Rf = &roofs[nroof];
    memset(Rf, 0, sizeof *Rf);
    Rf->n = ed_cln; Rf->mat = ed_cmat ? ed_cmat : CL_MAT;
    memcpy(Rf->x, ed_clx, sizeof(float) * ed_cln); memcpy(Rf->z, ed_clz, sizeof(float) * ed_cln);
    if (Rf->n == 2) {   /* (two points, both on ground 6 units over the ground between them: drawn across the gap, bank to bank, the way over it: the roof_span cells of the passage under its middle) */
        double ax = Rf->x[0], az = Rf->z[0], bx = Rf->x[1], bz = Rf->z[1], l = hypot(bx - ax, bz - az), hm = tin_h((ax + bx) / 2, (az + bz) / 2);
        if (l > 1e-6 && tin_h(ax, az) > hm + 6 && tin_h(bx, bz) > hm + 6) {
            double ux = -(bz - az) / l, uz = (bx - ax) / l;
            Rf->x[0] = (float)((ax + bx) / 2 - ux * roof_span / 2); Rf->z[0] = (float)((az + bz) / 2 - uz * roof_span / 2);
            Rf->x[1] = (float)((ax + bx) / 2 + ux * roof_span / 2); Rf->z[1] = (float)((az + bz) / 2 + uz * roof_span / 2);
        }
    }
    roof_mid(Rf, &mx, &mz, &nx, &nz, &len);
    fl = tin_h(mx, mz);
    dL = roof_bank(mx, mz, nx, nz, fl); dR = roof_bank(mx, mz, -nx, -nz, fl);
    if (dL < 0 || dR < 0) { snprintf(ed_msg, sizeof ed_msg, "no passage there: the ground doesn't rise 6 units within 10 cells each side of the line's middle"); return; }
    Rf->half = (float)((dL + dR) / 2);
    for (k = 0; k < Rf->n; k++) { Rf->x[k] += (float)(nx * (dL - dR) / 2); Rf->z[k] += (float)(nz * (dL - dR) / 2); }   /* (to the middle between its banks) */
    mx += nx * (dL - dR) / 2; mz += nz * (dL - dR) / 2;
    bank = fmin(tin_h(mx + nx * (Rf->half + 0.3), mz + nz * (Rf->half + 0.3)), tin_h(mx - nx * (Rf->half + 0.3), mz - nz * (Rf->half + 0.3)));
    if (len < ROOF_CAMLEN) Rf->thick = (float)fmax(2, fmin(5, (bank - fl) * 0.3));
    else if (bank - fl >= 14) Rf->clear = (float)fmin(18, bank - fl - 4);
    else Rf->thick = (float)fmax(2, (bank - fl) * 0.3);
    nroof++;
    ed_cln = 0;
    roof_changed(Rf);
    if (getenv("ROOFDBG")) { fprintf(stderr, "roof: drawn (%.2f, %.2f) (%.2f, %.2f) -> (%.2f, %.2f) (%.2f, %.2f) half %.2f dL %.2f dR %.2f%c", ed_clx[0], ed_clz[0], ed_clx[1], ed_clz[1], Rf->x[0], Rf->z[0], Rf->x[1], Rf->z[1], Rf->half, dL, dR, 10); fflush(stderr); }
    snprintf(ed_msg, sizeof ed_msg, "roof %d: a %s, %.1f cells long, half width %.2f, %s %.0f units (banks %.0f over the floor)", nroof, len < ROOF_CAMLEN ? "land bridge" : "tunnel", len, Rf->half,
             Rf->thick > 0 ? "thickness" : "clearance", Rf->thick > 0 ? Rf->thick : Rf->clear, bank - fl);
}
static void roof_kind(void) {                            /* the roof by the mouse: its underside by a thickness <-> by a clearance (the same underside) */
    int i = roof_nearest();
    roof_t *Rf;
    double mx, mz, nx, nz, len, top, und;
    if (i < 0) { snprintf(ed_msg, sizeof ed_msg, "B: draw the way under it first (two points or more), or the mouse over a roof"); return; }
    Rf = &roofs[i];
    roof_mid(Rf, &mx, &mz, &nx, &nz, &len);
    roof_eval(Rf, mx, mz, nx, nz, 0, 0, &top, &und);
    if (Rf->thick > 0) { Rf->clear = (float)fmax(4, und - tin_h(mx, mz)); Rf->thick = 0; }
    else { Rf->thick = (float)fmax(2, top - und); Rf->clear = 0; }
    roof_changed(Rf);
    snprintf(ed_msg, sizeof ed_msg, "roof %d: its underside by its %s, %.0f units", i + 1, Rf->thick > 0 ? "thickness" : "clearance over the floor", Rf->thick > 0 ? Rf->thick : Rf->clear);
}
static void roof_adjust(int i, int what, double d) {     /* what 0: its half width (cells), 1: its thickness or clearance (units), 2: its length (a straight one: each end d / 2) */
    roof_t *Rf = &roofs[i];
    roof_changed(Rf);                                    /* (the ground it was over, too) */
    if (what == 2) {
        double dx = Rf->x[1] - Rf->x[0], dz = Rf->z[1] - Rf->z[0], l = hypot(dx, dz);
        if (Rf->n != 2 || l < 1e-6) { snprintf(ed_msg, sizeof ed_msg, "roof %d: its length by - = only for a straight one (two points)", i + 1); return; }
        if (l + d < 1) d = 1 - l;
        Rf->x[0] -= (float)(dx / l * d / 2); Rf->z[0] -= (float)(dz / l * d / 2); Rf->x[1] += (float)(dx / l * d / 2); Rf->z[1] += (float)(dz / l * d / 2);
        roof_changed(Rf);
        snprintf(ed_msg, sizeof ed_msg, "roof %d: %.1f cells long (%s to the camera)", i + 1, l + d, l + d < ROOF_CAMLEN ? "a bridge" : "a tunnel");
        return;
    }
    if (what == 0) Rf->half = (float)fmax(0.5, fmin(12, Rf->half + d));
    else if (Rf->thick > 0) Rf->thick = (float)fmax(2, fmin(60, Rf->thick + d));
    else Rf->clear = (float)fmax(4, fmin(120, Rf->clear + d));
    roof_changed(Rf);
    snprintf(ed_msg, sizeof ed_msg, "roof %d: half width %.2f cells, %s %.0f units", i + 1, Rf->half, Rf->thick > 0 ? "thickness" : "clearance", Rf->thick > 0 ? Rf->thick : Rf->clear);
}
static void roof_delete(int i) {
    roof_t old = roofs[i];
    memmove(&roofs[i], &roofs[i + 1], sizeof(roof_t) * (nroof - i - 1));
    nroof--;
    roof_changed(&old);
    snprintf(ed_msg, sizeof ed_msg, "roof deleted (%d left; not in the undo)", nroof);
}
static void cliff_delete_near(void) {
    double gx, gz, d, nx, nz, best = 3, b[4];
    int i, k, bi = -1, sd;
    if (!mouse_ground(&gx, &gz)) return;
    for (i = 0; i < ncliff; i++)                         /* the nearest within 3 cells */
        for (k = 0; k + 1 < cliffs[i].n; k++) {
            double ax = cliffs[i].x[k], az = cliffs[i].z[k], dx = cliffs[i].x[k + 1] - ax, dz = cliffs[i].z[k + 1] - az, l2 = dx * dx + dz * dz, u;
            if (l2 < 1e-12) continue;
            u = ((gx - ax) * dx + (gz - az) * dz) / l2; u = u < 0 ? 0 : u > 1 ? 1 : u;
            d = hypot(gx - ax - u * dx, gz - az - u * dz);
            if (d < best) { best = d; bi = i; }
        }
    (void)nx; (void)nz; (void)sd;
    if (bi < 0) { snprintf(ed_msg, sizeof ed_msg, "no cliff within 3 cells of the mouse"); return; }
    cliff_box(cliffs[bi].x, cliffs[bi].z, cliffs[bi].n, b);
    cliff_snap();
    memmove(&cliffs[bi], &cliffs[bi + 1], sizeof(cliff_t) * (ncliff - bi - 1));
    ncliff--;
    cliffs_changed(b[0], b[2], b[1], b[3]);
    undo_mark();
    snprintf(ed_msg, sizeof ed_msg, "cliff deleted (%d left; Ctrl+Z brings it back)", ncliff);
}
static void select_click(int add) {
    int i;
    if (hov_tid < 0) { if (!add) nsel_v = nsel_t = 0; return; }
    if (ed_mode == 0) {
        evert v = { tsrc[hov_tid].r, tsrc[hov_tid].x[hov_corner] & (GN - 1), tsrc[hov_tid].z[hov_corner] & (GN - 1) };
        if (is_tin(v.r)) { v.x = tsrc[hov_tid].x[hov_corner]; v.z = tsrc[hov_tid].z[hov_corner]; }   /* (the mesh's: 16ths, unwrapped) */
        else if (ed_cells == 1) { int X, Z; tri_square(&tsrc[hov_tid], &X, &Z); v.x = X & (GN - 1); v.z = Z & (GN - 1); }   /* (the square) */
        if (!add) nsel_v = 0;
        for (i = 0; i < nsel_v; i++)
            if (sel_v[i].r == v.r && sel_v[i].x == v.x && sel_v[i].z == v.z) { sel_v[i] = sel_v[--nsel_v]; return; }
        if (nsel_v < MAXSEL) sel_v[nsel_v++] = v;
    } else {
        etri t;
        memcpy(&t, &tsrc[hov_tid], sizeof t);
        if (!add) nsel_t = 0;
        for (i = 0; i < nsel_t; i++) if (same_tri(&tsrc[hov_tid], &sel_t[i])) { sel_t[i] = sel_t[--nsel_t]; return; }
        if (nsel_t < MAXSEL) sel_t[nsel_t++] = t;
    }
}
static int ed_nfar;                                /* the last triangle edit: far triangles (coarser levels) left */
static void edit_msg(const char *what) {
    if (ed_nfar && !ed_nchg) snprintf(ed_msg, sizeof ed_msg, "%s: too far (come closer: a triangle's own material is the finest level's)", what);
    else if (!ed_nchg) snprintf(ed_msg, sizeof ed_msg, "%s: no change (already that)", what);
    else if (ed_nhid) snprintf(ed_msg, sizeof ed_msg, "%s: %d cells, %d hidden by the sea level", what, ed_nchg, ed_nhid);
    else snprintf(ed_msg, sizeof ed_msg, "%s: %d cells changed", what, ed_nchg);
}
static void apply_sel(int m) {                      /* m < 0: the generator's; the mode's selection */
    int i, k;
    ed_nchg = ed_nhid = 0;
    undo_mark();
    ed_handpaint = m < 0 ? -1 : 1;                      /* (Del: the cells freed for the rules again) */
    ed_nfar = 0;
    if (ed_mode == 0) for (i = 0; i < nsel_v; i++) vert_paint(sel_v[i].r, sel_v[i].x, sel_v[i].z, m);
    else for (i = 0; i < nsel_t; i++) {                 /* the triangle alone: its own material (the finest level) */
        if (is_tin(sel_t[i].r)) { tin_paint_tri(sel_t[i].x, sel_t[i].z, m); continue; }   /* (the mesh's: its cells, the mesh made again round them) */
        if (sel_t[i].r) { ed_nfar++; continue; }
        tri_own(sel_t[i].x, sel_t[i].z, m < 0 ? 0 : m);
    }
    ed_handpaint = 0;
    undo_mark();
    recompute();
}
static int paint_last_r = -1, paint_last_x, paint_last_z;
static void paint_here(void) {
    int k;
    if (hov_tid < 0) return;
    ed_nchg = ed_nhid = 0;
    ed_handpaint = 1;
    if (ed_mode == 0) {
        int r = tsrc[hov_tid].r, x = tsrc[hov_tid].x[hov_corner], z = tsrc[hov_tid].z[hov_corner];
        double gx, gz;
        if (ed_cells == 1) tri_square(&tsrc[hov_tid], &x, &z);
        /* on the mesh: where the mouse is (its triangle's corner can be cells off: a big triangle on the volcano's
           cone painted round the side) */
        else if (is_tin(r) && mouse_ground(&gx, &gz)) { x = (int)lrint(gx * 16); z = (int)lrint(gz * 16); }
        if (r == paint_last_r && (is_tin(r) && ed_cells != 1 ? abs(x - paint_last_x) < 8 && abs(z - paint_last_z) < 8 : x == paint_last_x && z == paint_last_z)) { ed_handpaint = 0; return; }   /* (the same place still: on the mesh, half a cell) */
        paint_last_r = r; paint_last_x = x; paint_last_z = z;
        vert_paint(r, x, z, MATS[ed_mat].m);
    } else {                                         /* the triangle alone */
        ed_nfar = 0;
        if (is_tin(tsrc[hov_tid].r)) {
            if (paint_last_r == hov_tid) { ed_handpaint = 0; return; }   /* (the same triangle still: once) */
            paint_last_r = hov_tid;
            tin_paint_tri(tsrc[hov_tid].x, tsrc[hov_tid].z, MATS[ed_mat].m);
        }
        else if (tsrc[hov_tid].r) ed_nfar = 1;
        else tri_own(tsrc[hov_tid].x, tsrc[hov_tid].z, MATS[ed_mat].m);
    }
    ed_handpaint = 0;
    recompute();
    if (ed_nchg || ed_nfar) edit_msg(mat_name(ed_mat));
}

/* ---- the panel ---- */
static void panel(HDC dc) {
    char b[256];
    int y = 8, i, k;
    RECT rc = { VW, 0, WW, VH };
    HBRUSH bg = CreateSolidBrush(RGB(32, 32, 36));
    FillRect(dc, &rc, bg);
    DeleteObject(bg);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(230, 230, 230));
#define LINE(...) do { snprintf(b, sizeof b, __VA_ARGS__); TextOutA(dc, VW + 10, y, b, (int)strlen(b)); y += 17; } while (0)
    LINE("camera %.1f, %.1f  height %.1f  yaw %d pitch %d", ed_cam.x / 256.0, ed_cam.z / 256.0,
         (ed_cam.y - (double)ground8(ed_cam.x, ed_cam.z) * HS / 256) / 256.0, ed_cam.yaw, ed_cam.pitch > 512 ? ed_cam.pitch - 1024 : ed_cam.pitch);
    LINE("render %.0f ms  speed %.2f  k %d (%s, O)", ed_ms, ed_speed, opt_curv, ed_globe ? "the globe's" : "the game's blend");
    if (ed_mode == 5) {
        LINE("mode: SKY (Tab)   %d stars (%d at most), %d constellations   %s", nstar, NSTARS, nskycon, sky_authored ? "this world's" : "the scattered ones (not saved yet)");
        LINE("the hour %.1f ( - = )   seen from %s ( [ ] )   a new star's brightness %d (1 2 3)", sun_tod * 24.0 / 1024, sky_phi_force > 1e8 ? "here" : "another latitude", ed_slv);
        if (ed_scon >= 0) LINE("working on: %s%s, %d lines ( , . )", skycons[ed_scon].name, ed_naming ? "_" : "", skycons[ed_scon].n);
        else LINE("no constellation worked on (C: a new one; , . : one there is)");
    }
    else if (ed_mode == 4) {
        LINE("mode: BOUNDARY (Tab)   %d lines, %d segments   drawing: %d points", nbound, nbseg, ed_bln);
        if (ed_brad >= 2048) LINE("the guess (N): the whole world, slope %d ( - = )   ( [ ] its box )", ed_bthr);
        else LINE("the guess (N): %d cells round the mouse ( [ ] ), slope %d ( - = )", ed_brad, ed_bthr);
    }
    else if (ed_mode == 3) {
        int bi = cliff_nearest(NULL, NULL);
        LINE("mode: CLIFF (Tab)   %d cliffs   drawing: %d points", ncliff, ed_cln);
        if (!ed_cln && roof_nearest() >= 0) {
            const roof_t *Rf = &roofs[roof_nearest()];
            LINE("on roof %d of %d: half width %.2f ( [ ] ), %s %.0f ( , . ), length ( - = )  B: by its %s  Del", roof_nearest() + 1, nroof, Rf->half, Rf->thick > 0 ? "thickness" : "clearance", Rf->thick > 0 ? Rf->thick : Rf->clear, Rf->thick > 0 ? "clearance" : "thickness");
        }
        else if (bi >= 0 && !ed_cln) LINE("by the mouse: cliff %d: %s, slope %.1f ( - = ), overhang %.1f ( [ ] )", bi + 1, MNAME[cliffs[bi].mat & 15], cliffs[bi].slope, cliffs[bi].over);
        else LINE("the next cliff: %s, slope %.1f ( - = ), overhang %.1f ( [ ] )", MNAME[(ed_cmat ? ed_cmat : CL_MAT) & 15], ed_slope, ed_over);
        LINE("the next cliff's height: %s%.0f units ( , . )   the ramp behind: %.0f cells ( ; ' )", ed_craise > 0 ? "top side up " : ed_craise < 0 ? "foot's side down " : "none, ", fabs(ed_craise), ed_cramp);
    }
    else if (ed_mode == 2 && ed_sc == 5) LINE("mode: SCULPT (Tab)   trench (1-7)  half width %d ( [ ] )  depth %.0f units ( - = )  %s (P), %s (L)", ed_rad < 1 ? 1 : ed_rad, TRENCH_UNITS * ed_str, TRSHAPE[ed_trshape], TRFILL[ed_trfill]);
    else if (ed_mode == 2 && ed_sc == 6) LINE("mode: SCULPT (Tab)   crater (1-7)  foot %.0f cells ( [ ] )  rim %.0f units ( - = )  press: its middle, let go: its spill", fmax(8, fmin(60, 3.0 * ed_rad)), CRATER_K * fmax(8, fmin(60, 3.0 * ed_rad)) * ed_str);
    else if (ed_mode == 2 && ed_sc == 4) LINE("mode: SCULPT (Tab)   lift (1-7)  radius %d ( [ ] )  lift %.0f height units = %.1f cells ( - = )", ed_rad, LIFT_UNITS * ed_str, LIFT_UNITS * ed_str * HS / 256.0);
    else if (ed_mode == 2) LINE("mode: SCULPT (Tab)   %s (1-7)  radius %d%s ( [ ] )  strength %.2f ( - = )", SCNAME[ed_sc], ed_rad, ed_rad ? "" : " (one vertex)", ed_str);
    else LINE("mode: %s (Tab)   brush %d (  [ ]  )", ed_mode ? "TRIANGLE" : ed_cells ? "SQUARE" : "VERTEX", ed_brush);
    LINE("sculpting: materials %s (M)", ed_automat ? "follow the generator's rules" : "stay as they are");
    LINE("view: %s (C)   edges %s (G)", ed_cells ? "SQUARES (to edit: the cells)" : "FINAL (the triangle mesh)", ed_edges ? "on" : "off");
    LINE("trees %s (T)  rings on %s (H)  flows %s (Y)", opt_trees ? "on" : "off", ed_hero ? "hero ahead" : "camera", ed_anim ? "running" : "still");
    y += 6;
    for (i = 0; i < 10 && ed_mode == 2; i++) {        /* sculpting: the tools where the materials were */
        snprintf(b, sizeof b, "%s", i < 4 ? "" : " ");
        if (i < 7) { snprintf(b, sizeof b, "%d  %s%s", i + 1, SCNAME[i], i == ed_sc ? "   <" : ""); TextOutA(dc, VW + 38, y, b, (int)strlen(b)); }
        y += 17;
    }
    for (i = 0; i < NMATS && ed_mode != 2; i++) {
        const uint8_t *c = MATS[i].m == 14 ? GRAYSTONE : MATS[i].m == LAVA_M ? PAL1_DAY[11] : PAL1_DAY[MATS[i].m];
        RECT sw = { VW + 10, y, VW + 30, y + 15 };
        HBRUSH br = CreateSolidBrush(RGB(c[0] * 8, c[1] * 8, c[2] * 8));
        FillRect(dc, &sw, br);
        DeleteObject(br);
        if (i == ed_mat) { HBRUSH w = CreateSolidBrush(RGB(255, 255, 255)); FrameRect(dc, &sw, w); DeleteObject(w); }
        if (i < 10 && ed_mode == 4) snprintf(b, sizeof b, "%d  %s%s", (i + 1) % 10, mat_name(i), (ed_bmats >> (MATS[i].m & 15)) & 1 ? "   off limits" : "");
        else if (i < 10) snprintf(b, sizeof b, "%d  %s%s", (i + 1) % 10, mat_name(i), i == ed_mat ? "   <" : "");
        else snprintf(b, sizeof b, "Shift+%d  %s%s", i - 9, mat_name(i), i == ed_mat ? "   <" : "");
        TextOutA(dc, VW + 38, y, b, (int)strlen(b));
        y += 17;
    }
    y += 6;
    if (ed_mode == 5) {
        LINE("click in the sky: a star   click a star: picked (Esc: none)");
        LINE("a star picked, click another: a line in the constellation (again: out)");
        LINE("C: a new constellation   N: its name   X: it out   Del: a star out");
        LINE("G: 150 faint stars more   right-drag: look up");
    }
    else if (ed_mode == 4) {
        LINE("where a walker may not go: lines it doesn't cross (not drawn in the game)");
        LINE("N: guess them from the slope   click: a point   Enter: ends the line");
        LINE("on its first point: a loop   Backspace: a point back   Esc: drop it");
        LINE("drag a point: move it   I: a point in   X: the point out   Del: the line");
        LINE("O: one-way (over it toward its ticks)   P: turn it round   1-9, 0: a material off limits");
    }
    else if (ed_mode == 3) {
        LINE("click: a point   Enter: ends it, raised by its height   on its first point: a loop");
        LINE("Backspace: a point back   Esc: drop it   Del: the cliff by the mouse");
        LINE("ticks: the top side   P: flip   , . : the top down, up   ; ' : the ramp");
        LINE("drag a point: move it   I: a point in   X: the point out   U: undo");
        LINE("[ ]: the overhang   - =: the slope   1-9, 0: its material");
        LINE("B: the line drawn is a roof: along the way under it (a tunnel, a bridge), or bank to bank (a bridge)");
    }
    else if (ed_mode == 2) LINE("left-drag sculpts   edited marks %s (V)", ed_marks ? "on" : "off");
    else LINE("selected: %d %s (Enter applies)   edited marks %s (V)", ed_mode ? nsel_t : nsel_v, ed_mode ? "triangles" : "vertices", ed_marks ? "on" : "off");
    if (hov_tid >= 0 && is_tin(tsrc[hov_tid].r)) {      /* a mesh triangle */
        const tsrc_t *t = &tsrc[hov_tid];
        int cls;
        tinv va, vb, vc;
        va.x = t->x[0] / 16.0f; va.z = t->z[0] / 16.0f; vb.x = t->x[1] / 16.0f; vb.z = t->z[1] / 16.0f; vc.x = t->x[2] / 16.0f; vc.z = t->z[2] / 16.0f;
        tin_label(&va, &vb, &vc, &cls);
        y += 6;
        LINE("mesh triangle: level %d   its material: %s", t->r & 0xFF, MNAME[cls & 15]);
        for (k = 0; k < 3; k++) {
            SetTextColor(dc, ed_mode == 0 && k == hov_corner ? RGB(255, 255, 140) : RGB(230, 230, 230));
            LINE("  %c (%.2f, %.2f) h %.1f", 'a' + k, t->x[k] / 16.0, t->z[k] / 16.0, nu_h(hgt, t->x[k] / 16.0, t->z[k] / 16.0));
        }
        SetTextColor(dc, RGB(230, 230, 230));
        LINE("painting it: its cells; the tiles round it made again");
    } else if (hov_tid >= 0) {
        const tsrc_t *t = &tsrc[hov_tid];
        int A, B, cx[3], cz[3], r = t->r;
        for (k = 0; k < 3; k++) { cx[k] = t->x[k]; cz[k] = t->z[k]; }
        opt_matblend = 1;
        mb_pair(r, cx, cz, &A, &B);
        view_opts();
        y += 6;
        if (ed_cells == 1) { int X, Z; tri_square(t, &X, &Z); LINE("square (%d, %d): %s, level %d", X & (GN - 1), Z & (GN - 1), MNAME[CELL(matL[r], X, Z)], r); }
        LINE("triangle: level %d (step %d)%s", r, 1 << r, r ? "  (far: come closer to give it its own)" : "");
        { int om = r ? 0 : tri_override(t->x[0], t->z[0], t->x[1], t->z[1], t->x[2], t->z[2]); if (om) LINE("  its own material: %s", MNAME[om]); }
        LINE("  its pair: %s / %s", MNAME[A], MNAME[B]);
        for (k = 0; k < 3; k++) {
            int x = t->x[k], z = t->z[k];
            SetTextColor(dc, ed_mode == 0 && k == hov_corner ? RGB(255, 255, 140) : RGB(230, 230, 230));
            LINE("  %c (%d, %d) h %d%s", 'a' + k, x & (GN - 1), z & (GN - 1), CELL(hraw, x, z), CELL(hraw, x, z) < SEA ? " (under the sea)" : "");
            LINE("     cell %s%s, level %s", MNAME[CELL(mat, x, z)],
                 CELL(mat, x, z) != ed_orig[(z & (GN - 1)) * GN + (x & (GN - 1))] ? " (edited)" : "", MNAME[CELL(matL[r], x, z)]);
            LINE("     blend %s %d/16 + %s %d/16", MNAME[CELL(vm1[r], x, z)], 16 - CELL(vw[r], x, z), MNAME[CELL(vm2[r], x, z)], CELL(vw[r], x, z));
        }
        SetTextColor(dc, RGB(230, 230, 230));
    }
    y = VH - 17 * 9;
    SetTextColor(dc, RGB(160, 160, 170));
    LINE("WASD move, R/F up/down, Q/E turn");
    LINE("right-drag look, wheel speed, Shift fast");
    LINE("click select, Shift+click add/remove (Tab: sculpt)");
    LINE("Ctrl+drag paint, Enter apply to the selection");
    LINE("Del: selection back to the generator's");
    LINE("Esc clear, Ctrl+Z undo, Ctrl+S save");
    SetTextColor(dc, ed_dirty_save ? RGB(255, 200, 120) : RGB(160, 160, 170));
    { const char *f = strrchr(ed_path, '\\'); LINE("%s%s", ed_dirty_save ? "unsaved edits: " : "edits: ", f ? f + 1 : ed_path); }
    SetTextColor(dc, RGB(140, 220, 255));
    LINE("%s", ed_msg);
#undef LINE
}

/* ---- the window ---- */
static HWND ed_wnd;
static int ed_need = 1, ed_rdrag, ed_lx, ed_ly;
static void paint(HWND w) {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(w, &ps), mdc = CreateCompatibleDC(dc);
    HBITMAP bm = CreateCompatibleBitmap(dc, WW, VH), old = SelectObject(mdc, bm);
    BITMAPINFO bi;
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader; bi.bmiHeader.biWidth = VW; bi.bmiHeader.biHeight = -VH;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
    SetDIBitsToDevice(mdc, 0, 0, VW, VH, 0, 0, 0, VH, ed_px, &bi, DIB_RGB_COLORS);
    SelectObject(mdc, GetStockObject(DEFAULT_GUI_FONT));
    panel(mdc);
    BitBlt(dc, 0, 0, WW, VH, mdc, 0, 0, SRCCOPY);
    SelectObject(mdc, old); DeleteObject(bm); DeleteDC(mdc);
    EndPaint(w, &ps);
}
static void refresh(void) {
    render();
    pick();
    compose();
    InvalidateRect(ed_wnd, NULL, FALSE);
}
static int key(int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; }
static void tick(void) {
    double sp = ed_speed * (key(VK_SHIFT) ? 4 : 1), fx = SIN[ed_cam.yaw & 1023] / 16384.0, fz = SIN[(ed_cam.yaw + 256) & 1023] / 16384.0;
    int moved = 0;
    if (ed_anim) { anim_t++; ed_need = 1; }              /* (the water and the lava run) */
    if (GetForegroundWindow() != ed_wnd || ed_naming) goto out;     /* (the keys only when it's in front, and not typed into a name) */
    if (key('W')) { ed_cam.x += (i64)(fx * sp * 256); ed_cam.z += (i64)(fz * sp * 256); moved = 1; }
    if (key('S')) { ed_cam.x -= (i64)(fx * sp * 256); ed_cam.z -= (i64)(fz * sp * 256); moved = 1; }
    if (key('D')) { ed_cam.x += (i64)(fz * sp * 256); ed_cam.z -= (i64)(fx * sp * 256); moved = 1; }
    if (key('A')) { ed_cam.x -= (i64)(fz * sp * 256); ed_cam.z += (i64)(fx * sp * 256); moved = 1; }
    if (key('R')) { ed_cam.y += (i64)(sp * 256 * HS / 24); moved = 1; }
    if (key('F')) { ed_cam.y -= (i64)(sp * 256 * HS / 24); moved = 1; }
    if (key('Q')) { ed_cam.yaw = (ed_cam.yaw - 8) & 1023; moved = 1; }
    if (key('E')) { ed_cam.yaw = (ed_cam.yaw + 8) & 1023; moved = 1; }
    if (moved) {
        i64 fl = ground8(ed_cam.x, ed_cam.z) * HS / 256 + 2 * 256;   /* not under the ground */
        if (ed_cam.y < fl) ed_cam.y = fl;
        ed_need = 1;
    }
out:
    if (ed_sculpting) {
        sculpt_tick(ed_scx, ed_scz);
        ed_need = 1;
    }
    if (ed_need) { ed_need = 0; refresh(); }
}
static LRESULT CALLBACK wproc(HWND w, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
    case WM_PAINT: paint(w); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_TIMER: tick(); return 0;
    case WM_MOUSEMOVE: {
        int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
        if (ed_rdrag) {
            int p = ed_cam.pitch > 512 ? ed_cam.pitch - 1024 : ed_cam.pitch;
            ed_cam.yaw = (ed_cam.yaw + (x - ed_lx)) & 1023;
            p += (y - ed_ly);
            p = p < -200 ? -200 : p > 250 ? 250 : p;
            ed_cam.pitch = p & 1023;
            ed_lx = x; ed_ly = y; ed_need = 1;
            return 0;
        }
        ed_mx = x < VW ? x : -1; ed_my = y;
        pick();
        if (ed_sculpting && hov_tid >= 0) {             /* (the stroke follows the mouse) */
            ed_scx = tsrc[hov_tid].x[hov_corner]; ed_scz = tsrc[hov_tid].z[hov_corner];
            if (is_tin(tsrc[hov_tid].r)) { ed_scx = (int)lrint(ed_scx / 16.0); ed_scz = (int)lrint(ed_scz / 16.0); }
        }
        if (ed_dragging) { double gx, gz; if (mouse_ground(&gx, &gz)) { ed_dragx = (float)gx; ed_dragz = (float)gz; } }   /* (a cliff's point follows the mouse) */
        if (ed_bdrag) { double gx, gz; if (mouse_ground(&gx, &gz)) { ed_bdx = (float)wnear(gx, bounds[ed_bdl].x[ed_bdp]); ed_bdz = (float)wnear(gz, bounds[ed_bdl].z[ed_bdp]); } }
        if ((wp & MK_LBUTTON) && (wp & MK_CONTROL)) { paint_here(); ed_need = 1; return 0; }
        compose();
        InvalidateRect(w, NULL, FALSE);
        return 0;
    }
    case WM_LBUTTONDOWN:
        SetFocus(w);
        if (ed_mode == 2) {                              /* a stroke: from here until the button comes up */
            if (hov_tid >= 0) {
                undo_mark();
                ed_stroke++;
                ed_scx = tsrc[hov_tid].x[hov_corner]; ed_scz = tsrc[hov_tid].z[hov_corner];
                if (is_tin(tsrc[hov_tid].r)) { ed_scx = (int)lrint(ed_scx / 16.0); ed_scz = (int)lrint(ed_scz / 16.0); }
                ed_ftarget = CELL(hraw, ed_scx, ed_scz);
                nlift = 0; ntr = 0; lava_stroke++;        /* (the lift: a new stroke's level; the trench's path; the lava's stroke) */
                ed_crx = ed_scx; ed_crz = ed_scz;         /* (the crater: its centre) */
                {   /* (begun by a cliff: that side's only) */
                    double dd, nx, nz;
                    int sd = 0;
                    ed_scside = ncliff && cliff_near(ed_scx, ed_scz, ed_rad + CL_NEAR + 2, &dd, &sd, &nx, &nz) ? sd : 0;
                }
                ed_sculpting = 1;
                SetCapture(w);
                snprintf(ed_msg, sizeof ed_msg, "%s ...", SCNAME[ed_sc]);
            }
        }
        else if (ed_mode == 3) {                         /* cliff mode: a point */
            double gx, gz;
            int ci, pi;
            if (!ed_cln && cliff_point_near(1.0, &ci, &pi)) {   /* (not drawing, on a cliff's point: drag it) */
                ed_dragging = 1; ed_dragc = ci; ed_dragp = pi; ed_dragx = cliffs[ci].x[pi]; ed_dragz = cliffs[ci].z[pi];
                SetCapture(w);
                snprintf(ed_msg, sizeof ed_msg, "cliff %d: point %d ... (let go where it should be)", ci + 1, pi + 1);
            }
            else if (ed_cln >= 3 && ed_cln < CLIFF_MAXP && mouse_ground(&gx, &gz) && hypot(gx - ed_clx[0], gz - ed_clz[0]) < 1.2) {   /* (on its first point: a loop, ended) */
                ed_clx[ed_cln] = ed_clx[0]; ed_clz[ed_cln] = ed_clz[0]; ed_cln++;
                cliff_finish();
            }
            else if (ed_cln < CLIFF_MAXP && mouse_ground(&gx, &gz)) {
                ed_clx[ed_cln] = (float)gx; ed_clz[ed_cln] = (float)gz; ed_cln++;
                snprintf(ed_msg, sizeof ed_msg, "cliff: %d points (Enter ends it, Backspace takes one back, Esc drops it)", ed_cln);
            }
        }
        else if (ed_mode == 4) bound_click(w);
        else if (ed_mode == 5) sky_click();
        else if (wp & MK_CONTROL) { undo_mark(); paint_last_r = -1; lava_stroke++; paint_here(); }
        else select_click((wp & MK_SHIFT) != 0);
        ed_need = 1;
        return 0;
    case WM_LBUTTONUP:
        if (ed_dragging) { cliff_drag_end(); ReleaseCapture(); ed_need = 1; return 0; }
        if (ed_bdrag) { bound_drag_end(); ReleaseCapture(); ed_need = 1; return 0; }
        if (ed_sculpting && ed_sc == 6) {                  /* the crater: where it began, spilling toward here */
            double dx = ed_scx - ed_crx, dz = ed_scz - ed_crz;
            crater_apply(ed_crx, ed_crz, hypot(dx, dz) < 1.5 ? 0 : atan2(dz, dx));
            ed_sculpting = 0; ReleaseCapture(); ed_need = 1;
            return 0;
        }
        if (ed_sculpting && ed_sc == 5 && ed_trshape == 3) trench_cliffs();   /* (a ravine: its walls) */
        if (ed_sculpting) { ed_sculpting = 0; undo_mark(); ReleaseCapture(); snprintf(ed_msg, sizeof ed_msg, "%s: done (Ctrl+Z undoes the stroke)", SCNAME[ed_sc]); ed_need = 1; }
        else if (wp & MK_CONTROL) undo_mark();
        return 0;
    case WM_RBUTTONDOWN: ed_rdrag = 1; ed_lx = GET_X_LPARAM(lp); ed_ly = GET_Y_LPARAM(lp); SetCapture(w); return 0;
    case WM_RBUTTONUP: ed_rdrag = 0; ReleaseCapture(); return 0;
    case WM_MOUSEWHEEL:
        ed_speed *= GET_WHEEL_DELTA_WPARAM(wp) > 0 ? 1.25 : 0.8;
        if (ed_speed < 0.05) ed_speed = 0.05;
        if (ed_speed > 8) ed_speed = 8;
        ed_need = 1;
        return 0;
    case WM_CHAR:
        if (ed_naming && ed_scon >= 0) {                 /* a constellation's name, typed */
            char *nm = skycons[ed_scon].name;
            int l = (int)strlen(nm);
            if (wp == 13 || wp == 27) { ed_naming = 0; if (!nm[0]) snprintf(nm, 24, "Constellation %d", ed_scon + 1); snprintf(ed_msg, sizeof ed_msg, "named: %s", nm); sky_own(); }
            else if (wp == 8) { if (l) nm[l - 1] = 0; }
            else if (wp >= 32 && wp < 127 && l < 22) { nm[l] = (char)wp; nm[l + 1] = 0; }
            ed_need = 1;
            return 0;
        }
        break;
    case WM_KEYDOWN: {
        int ctrl = key(VK_CONTROL);
        if (ed_naming) return 0;                         /* (typing a name: WM_CHAR has the keys) */
        /* a held key repeats: only the brush's and the strength's keys step on with it; a toggle once a press
           (John, 2026-11-10: C held went round its three views and back) */
        if (((lp >> 30) & 1) && wp != VK_OEM_4 && wp != VK_OEM_6 && wp != VK_OEM_MINUS && wp != VK_OEM_PLUS && wp != VK_OEM_COMMA && wp != VK_OEM_PERIOD && wp != VK_OEM_1 && wp != VK_OEM_7) return 0;
        if (ctrl && wp == 'Z') do_undo();
        else if (ctrl && wp == 'S') save();
        else if (wp >= '1' && wp <= '7' && ed_mode == 2) ed_sc = (int)wp - '1';
        else if (wp == 'L' && ed_mode == 2) { ed_trfill = (ed_trfill + 1) % 5; snprintf(ed_msg, sizeof ed_msg, "the trench's bed: %s", TRFILL[ed_trfill]); }
        else if (wp == 'P' && ed_mode == 2) { ed_trshape = (ed_trshape + 1) % 4; snprintf(ed_msg, sizeof ed_msg, "the trench's shape: %s", TRSHAPE[ed_trshape]); }
        else if (ed_mode == 4 && !key(VK_CONTROL) && bound_key(wp)) ;
        else if (ed_mode == 5 && !key(VK_CONTROL) && sky_key(wp)) ;
        else if (wp >= '1' && wp <= '6' && key(VK_SHIFT) && ed_mode != 2) { ed_mat = 10 + (int)wp - '1'; if (ed_mode == 3) cliff_set(0, MATS[ed_mat].m == LAVA_M ? 13 : MATS[ed_mat].m); }   /* (Shift: the second set) */
        else if (wp >= '0' && wp <= '9' && !key(VK_SHIFT)) { ed_mat = wp == '0' ? 9 : (int)wp - '1'; if (ed_mode == 3) cliff_set(0, MATS[ed_mat].m); }   /* (cliff mode: the cliff by the mouse's material) */
        else if (wp == VK_TAB) {                 /* (a mode's selection not left tinted in the next; the squares: no triangle mode) */
            if (ed_mode == 5) sky_mode_set(0);
            ed_mode = (ed_mode + 1) % 6; ed_bln = 0; ed_bdrag = 0;
            if (ed_mode == 5) sky_mode_set(1);
            if (ed_mode == 1 && ed_cells) ed_mode = 2;
            ed_cln = 0; ed_dragging = 0;
            ed_sculpting = 0; nsel_v = nsel_t = 0;
        }
        else if (wp == 'M') ed_automat ^= 1;
        else if (wp == VK_OEM_MINUS && ed_mode != 3) { ed_str /= 1.5; if (ed_str < 0.1) ed_str = 0.1; }
        else if (wp == VK_OEM_PLUS && ed_mode != 3) { ed_str *= 1.5; if (ed_str > 8) ed_str = 8; }
        else if (wp == VK_RETURN && ed_mode == 2) ;
        else if (wp == 'B' && ed_mode == 3) { if (ed_cln >= 2) roof_finish(); else roof_kind(); }
        else if (ed_mode == 3 && !ed_cln && roof_nearest() >= 0 && (wp == VK_OEM_4 || wp == VK_OEM_6 || wp == VK_OEM_COMMA || wp == VK_OEM_PERIOD || wp == VK_OEM_MINUS || wp == VK_OEM_PLUS || wp == VK_DELETE)) {   /* (over a roof: its own) */
            int ri = roof_nearest();
            if (wp == VK_DELETE) roof_delete(ri);
            else if (wp == VK_OEM_MINUS || wp == VK_OEM_PLUS) roof_adjust(ri, 2, wp == VK_OEM_MINUS ? -0.5 : 0.5);
            else roof_adjust(ri, wp == VK_OEM_COMMA || wp == VK_OEM_PERIOD, wp == VK_OEM_4 ? -0.25 : wp == VK_OEM_6 ? 0.25 : wp == VK_OEM_COMMA ? -1 : 1);
        }
        else if (wp == VK_RETURN && ed_mode == 3) cliff_finish();
        else if (wp == 'U' && ed_mode == 3) do_undo();   /* (as Ctrl+Z) */
        else if (wp == 'P' && ed_mode == 3) cliff_flip();   /* (F is the camera's down) */
        else if (wp == 'I' && ed_mode == 3) cliff_insert();
        else if (wp == 'X' && ed_mode == 3) cliff_remove_point();
        else if (wp == VK_OEM_COMMA && ed_mode == 3) cliff_height(-4);
        else if (wp == VK_OEM_PERIOD && ed_mode == 3) cliff_height(4);
        else if (wp == VK_OEM_1 && ed_mode == 3) { ed_cramp = (float)fmax(2, ed_cramp - 2); snprintf(ed_msg, sizeof ed_msg, "the ramp behind a raised cliff: %.0f cells", ed_cramp); }
        else if (wp == VK_OEM_7 && ed_mode == 3) { ed_cramp = (float)fmin(60, ed_cramp + 2); snprintf(ed_msg, sizeof ed_msg, "the ramp behind a raised cliff: %.0f cells", ed_cramp); }
        else if (wp == VK_BACK && ed_mode == 3) { if (ed_cln) ed_cln--; }
        else if (wp == VK_DELETE && ed_mode == 3) cliff_delete_near();
        else if (wp == VK_ESCAPE && ed_mode == 3) { ed_cln = 0; snprintf(ed_msg, sizeof ed_msg, "cliff dropped"); }
        else if (wp == VK_OEM_4 && ed_mode == 3) cliff_overhang(-0.5);
        else if (wp == VK_OEM_MINUS && ed_mode == 3) cliff_set(1, -0.5);
        else if (wp == VK_OEM_PLUS && ed_mode == 3) cliff_set(1, 0.5);
        else if (wp == VK_OEM_6 && ed_mode == 3) cliff_overhang(0.5);
        else if (wp == VK_RETURN) {
            if (!(ed_mode ? nsel_t : nsel_v)) snprintf(ed_msg, sizeof ed_msg, "nothing selected (click a %s first)", ed_mode ? "triangle" : "vertex");
            else { lava_stroke++; apply_sel(MATS[ed_mat].m); edit_msg(mat_name(ed_mat)); }
        }
        else if (wp == VK_DELETE) { apply_sel(-1); edit_msg("back to the generator's"); }
        else if (wp == 'V') ed_marks ^= 1;
        else if (wp == VK_ESCAPE) nsel_v = nsel_t = 0;
        else if (wp == VK_OEM_4 && ed_mode == 2) { if (ed_rad > 0) ed_rad--; }   /* (0: one vertex) */
        else if (wp == VK_OEM_6 && ed_mode == 2) { if (ed_rad < 40) ed_rad++; }
        else if (wp == VK_OEM_4) { if (ed_brush) ed_brush--; }
        else if (wp == VK_OEM_6) { if (ed_brush < 12) ed_brush++; }
        else if (wp == 'G') ed_edges ^= 1;
        else if (wp == 'T') opt_trees ^= 1;
        else if (wp == 'H') ed_hero ^= 1;
        else if (wp == 'C') {                    /* the squares (to edit: the cells, flat, the finest level to 64 cells) or the final look (the mesh) */
            ed_cells = !ed_cells;
            nsel_v = nsel_t = 0;
            if (ed_mode == 1 && ed_cells) ed_mode = 0;
            if (ed_cells) { opt_tin = 0; ed_lod = 0; ed_nrings0 = nrings; ed_ring0 = RING_OUT[0]; nrings = 1; RING_OUT[0] = LOD_OFF_R; }
            else { opt_tin = 1; ed_lod = 1; nrings = ed_nrings0; RING_OUT[0] = ed_ring0; }
            snprintf(ed_msg, sizeof ed_msg, ed_cells ? "squares: the cells, flat; paint square by square (C: the final look)" : "the final look: the triangle mesh, made from the cells");
        }
        else if (wp == 'Y') { ed_anim ^= 1; snprintf(ed_msg, sizeof ed_msg, ed_anim ? "the flows run (the falls, the rivers, the lava)" : "the flows still"); }
        else if (wp == 'O') {
            ed_globe ^= 1;
            snprintf(ed_msg, sizeof ed_msg, ed_globe ? "the globe's curve at every height: things rise over its horizon" : "the game's curve: a quarter on the ground, all of it flying");
        }
        else return 0;
        ed_need = 1;
        return 0;
    }
    case WM_CLOSE:
        if (ed_dirty_save) {
            int a = MessageBoxA(w, "Save the edits first?", "r3d_edit", MB_YESNOCANCEL | MB_ICONQUESTION);
            if (a == IDCANCEL) return 0;
            if (a == IDYES) save();
        }
        DestroyWindow(w);
        return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcA(w, m, wp, lp);
}

int WINAPI WinMain(HINSTANCE hi, HINSTANCE hp, LPSTR cmd, int show) {
    /* the emulator's world (emu/r3d.c world_bake), the edits loaded below */
    char *argv[] = { "r3d", "-clouds", "-volcano", "-worldc", "2048", "-curvc", "-flatmap", "60",
                     "-sunk", "0.25", "-skyk", "0.03125",
                     "-fam", "-fixedlight", "-skydith", "-skyhorizon", "-skycurve", "-splitmtn", "-nodusk",
                     "-graymtn", "-tall", "-grassbake", "-mbsoft", "4", "-mbfam", "-flatground", "-despeckle", "8",
                     "-treestamp", "32", "-trunkcol", "-clusters", "-cloudstamp", "-cloudr", "280", "-cloudfade", "100", "-tinlowmerge", "-fallvol", "emu", NULL };   /* (the far pines and puffs as stamps, the trunks as columns, the pines from clusters; the mesh's low ground borders no edges: 2026-11-11) */
    WNDCLASSA wc;
    RECT wr = { 0, 0, WW, VH };
    MSG msg;
    (void)hp; (void)show;
    if (cmd && *cmd) { static char p[512]; snprintf(p, sizeof p, "%s", cmd); if (p[0] == '"') { memmove(p, p + 1, strlen(p)); p[strcspn(p, "\"")] = 0; } ed_path = p; }
    else {   /* the repo's: build\r3d_edit.exe -> tools\r3d_edits.txt */
        static char p[MAX_PATH + 64];
        char *s;
        GetModuleFileNameA(NULL, p, MAX_PATH);
        if ((s = strrchr(p, '\\'))) { *s = 0; if ((s = strrchr(p, '\\'))) { strcpy(s, "\\tools\\r3d_edits.txt"); ed_path = p; } }
    }
    if (getenv("R3D_EDIT_DESPECKLE")) argv[27] = getenv("R3D_EDIT_DESPECKLE");   /* (R3D_EDIT_DESPECKLE=0: the generator's spots as they were) */
    r3d_ref_main(40, argv);
    opt_bands = 0; opt_adaptive = 0; opt_sprites = 0;
    ed_kfly = opt_curv; ed_kwalk = ed_kfly / 4;
    ed_soft = opt_mbsoft;
    /* the generator's materials, then the edits over them (matedit_load, as -matedit does) */
    ed_orig = malloc(GN * GN);
    memcpy(ed_orig, mat, GN * GN);
    ed_orig_h = malloc(GN * GN);
    memcpy(ed_orig_h, hraw, GN * GN);
    ed_stamp = calloc(GN * GN, sizeof *ed_stamp);
    opt_matedit = ed_path;
    matedit_load();
    flow_bake_all();                                     /* (the edits' water and lava: where they run) */
    {   /* (the edits loaded: their painted cells stay as painted) */
        int i2;
        ed_painted = calloc((size_t)GN * GN, 1);
        for (i2 = 0; i2 < GN * GN; i2++) ed_painted[i2] = (uint8_t)(mat[i2] != ed_orig[i2]);
    }
    ed_hf = malloc(GN * GN * sizeof *ed_hf);
    { int i; for (i = 0; i < GN * GN; i++) ed_hf[i] = hraw[i]; }
    if (matedit_n) { lod_maps(); cull_maps(); nudge_classes(); mix_maps(); nudge_bake(); snprintf(ed_msg, sizeof ed_msg, "%d edited cells loaded", matedit_n); }
    else snprintf(ed_msg, sizeof ed_msg, "no edits yet; %ld cells despeckled", despeckle_n);
    tin_build();                                         /* the final look: the triangle mesh, made from the cells (~10 s) */
    opt_tin = 1;
    if (getenv("R3D_EDIT_CAM")) {   /* R3D_EDIT_CAM=x,z,height,yaw,pitch: the panel's first line (to look again at a view) */
        double x = 0, z = 0, h = 14; int yaw = 0, pitch = 59;
        sscanf(getenv("R3D_EDIT_CAM"), "%lf,%lf,%lf,%d,%d", &x, &z, &h, &yaw, &pitch);
        ed_cam.x = (i64)(x * 256); ed_cam.z = (i64)(z * 256); ed_cam.yaw = yaw & 1023; ed_cam.pitch = pitch & 1023;
        ed_cam.y = ground8(ed_cam.x, ed_cam.z) * HS / 256 + (i64)(h * 256);
    } else
    {   /* the game's start, by the volcano (snes/r3d_game: 181.6, 9.0, facing 913), from behind */
        double x = 0xB5A4 / 256.0, z = 0x0908 / 256.0;
        int yaw = 913;
        ed_cam.yaw = yaw; ed_cam.pitch = 59;
        ed_cam.x = (i64)((x - HERO_BACK * SIN[yaw] / 16384.0) * 256);
        ed_cam.z = (i64)((z - HERO_BACK * SIN[(yaw + 256) & 1023] / 16384.0) * 256);
        ed_cam.y = rground8(ed_cam.x, ed_cam.z) * HS / 256 + 14 * 256;
    }
    memset(&wc, 0, sizeof wc);
    wc.lpfnWndProc = wproc; wc.hInstance = hi; wc.lpszClassName = "r3d_edit";
    wc.hCursor = LoadCursor(NULL, IDC_CROSS);
    RegisterClassA(&wc);
    AdjustWindowRect(&wr, WS_OVERLAPPEDWINDOW & ~WS_THICKFRAME & ~WS_MAXIMIZEBOX, FALSE);
    ed_wnd = CreateWindowA("r3d_edit", "r3d_edit -- HX-422 terrain", WS_OVERLAPPEDWINDOW & ~WS_THICKFRAME & ~WS_MAXIMIZEBOX,
                           CW_USEDEFAULT, CW_USEDEFAULT, wr.right - wr.left, wr.bottom - wr.top, NULL, NULL, hi, NULL);
    ShowWindow(ed_wnd, SW_SHOW);
    SetTimer(ed_wnd, 1, 30, NULL);
    refresh();
    while (GetMessageA(&msg, NULL, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessageA(&msg); }
    return 0;
}
