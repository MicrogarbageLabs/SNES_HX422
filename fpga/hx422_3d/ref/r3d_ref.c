/* ============================================================
 *  r3d_ref.c -- the 3D core's reference model (docs/3d-core.md).
 *
 *  Terrain and a camera in; the frame records the core will write, and a
 *  preview of what the SNES will show, out. Every step the RTL will do is
 *  written here as the hardware will do it, in integers: the transform on
 *  Q14 sines, the curvature, the reciprocal by normalise-and-table, edge
 *  functions with a top-left rule, Z as a 16-bit inverse depth on a
 *  screen-space plane, the light dithered by a 4 x 4 ordered pattern, the
 *  SNES planar encode, and the record in the order the SNES DMAs it. Only
 *  the terrain bake (heights, materials, baked light) uses floats: that is
 *  data preparation, done before the core sees it.
 *
 *  The preview is decoded back out of a simulated VRAM through the static
 *  tilemap and the parity's char bases, as the PPU would read it, and
 *  compared pixel for pixel with what was rendered: the layout's round trip.
 *
 *  Near-plane clipping is in camera space, before projection: a triangle
 *  across z = ZNEAR (one cell) is cut to the corners in front, one or two
 *  triangles, the cut points by the same reciprocal unit.
 *
 *    r3d_ref [opts] shot <prefix> <x> <z> <alt> <yaw> <pitch>
 *        one frame: <prefix>.png (the preview), <prefix>.rec (the record)
 *        x, z, alt in cells; yaw, pitch in 1024ths of a turn (pitch down +)
 *    r3d_ref [opts] fly <dir> <frames>
 *        a circling flight: <dir>/fNNN.png and .rec, the even and odd
 *        parities in turn, <dir>/cgram.bin, and a summary
 *        (tools/r3d_hxv.c packs it into a clip the 192hq player plays)
 *    r3d_ref [opts] test
 *        clipping against a ray-cast ground truth (-noclip must fail it)
 *  opts: -seed N   the terrain        -nodither  rounded light levels
 *        -noclip   drop triangles across the near plane, the old way
 *        -curv K   curvature (6)      -haze K    haze with distance (13)
 *        -focal F  pixels (170)       -scale S   preview scale (3)
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>

typedef int64_t i64;

/* ---- the picture and its layout (docs/3d-core.md, tools/vram3d.py) ---- */
#define SW      240
#define SH      192
#define TCOL    30
#define TROW    24
#define NTILE   720
#define RT      32                      /* a render tile, 32 x 32 */
#define RTX     8                       /* 240 / 32, the last half a tile */
#define RTY     6
#define OFF     512                     /* odd frames: tile number = slot - 512 */
#define NSHARE  208                     /* slots 512..719, in both frames */
#define BG1_POOL 0x0000
#define BG3_POOL 0xA000
#define MAP     0xF000
#define PAL     2                       /* BG1 colours 32-47, BG3 8-11 */
#define REC_BYTES (NTILE * 48)

/* ---- the terrain ---- */
#ifndef GN
#define GN      256                     /* the grid window, cells (wraps); -DGN=2048: a whole world (r3d_live's full-size test) */
#endif
#define BIGWORLD (GN > 256)             /* a whole world, not the window: continents, a windowed shadow sweep */
static int hs_unit = 24;                        /* a height unit, in 1/256 cells (-tall: 40) */
#define HS      hs_unit
#define SEA     70
static uint8_t hgt[GN * GN], mat[GN * GN], shd[GN * GN], hraw[GN * GN];   /* hraw: below the sea too */
/* The forests (-nocanopy: none). John: not part of the terrain map. The ground stays the ground;
   a forest is its own mesh over it (forest_mesh): a lid at its floor following the ground, walls
   straight down where it ends (a crisp edge, no slope blending it into the hills), small trees on
   the lid near the camera, and coarser lids far off. hgtg is a copy of the ground (ground8: walking,
   the world engine, placement); rground8 is what's drawn there, the forest's lid included. */
static uint8_t hgtg[GN * GN], fmask[GN * GN];
static uint16_t fid[GN * GN];                            /* the forest a cell is in, 1.. (0 none) */
static uint8_t fdist[GN * GN];                           /* steps from it to a cell outside its forest */
static uint16_t fblk4[(GN / 4) * (GN / 4)], fblk8[(GN / 8) * (GN / 8)];   /* the far blocks' forest, 0 none */
static float fv[GN * GN];                                /* the forest mask blurred (3 x 3, twice): its 0.5 contour is the outline */
static int opt_canopy = 1, opt_trees = 1, nforest = 0, opt_cellforest = 0;
static int opt_woodpines = 0;                            /* -woodpines: a wood under 120 cells is pines (the middling kind), as the larger ones */
#define MAXFOREST (BIGWORLD ? 16384 : 512)
static int ffloor[MAXFOREST];                            /* its mesh's lid, height units over the ground */
/* the taller forests are pines (John): no body, each cell a pine on a trunk, its crown raised off
   the ground; the low woods keep their rounded body (the head pokes out of it) */
static int fh_small = 13;                               /* a small wood's canopy, height units (13 at HS 24) */
#define FPINE(f) (fheight[f] > fh_small)
static int fsize[MAXFOREST], fheight[MAXFOREST], fcx[MAXFOREST], fcz[MAXFOREST], fdeep[MAXFOREST];   /* cells, canopy (height units), its deepest cell */
#define CELL(a, x, z) a[(((z) & (GN - 1)) * GN) + ((x) & (GN - 1))]
/* the vertex maps per LOD level (0 = the bake's own, 1 = step 2, 2 = step 4):
 * a level's vertex has the commonest material of the s x s cells round it
 * and their average light, so a coarse ring keeps the fine one's colours
 * on average instead of taking one corner cell's. Baked, as the SRAM
 * copies are: nothing for the core to compute. */
#define NLV 4                                   /* the LOD levels: steps 1, 2, 4, 8 (ring 3 to 256 cells; -rings3: the old three) */
static uint8_t matL[NLV][GN * GN], shdL[NLV][GN * GN];
static int opt_lodmat = 1, opt_tri = 1, opt_snap = 0, opt_water = 1, opt_mix = 1;
static uint16_t qmix[NLV][GN * GN];   /* per quad at levels 1-3: two materials and a mix (lod_maps) */
static uint8_t qshd[NLV][GN * GN];    /* and the quad's mean light */
static int opt_qlight = 0;

/* ---- parameters ---- */
static int opt_clip = 1;
static int opt_seed = 1, opt_dither = 1, opt_curv = 6, opt_haze = 13, opt_focal = 170, opt_scale = 3;
static double opt_hblur = 1.5;                            /* -hblur S: the height field blurred (sigma S cells) before it is made whole; the default 1.5 (chosen 2026-11-13: the shore's notch gone, the narrow ravines kept, the bridge's deck seen from above); -hblur 0: the raw heights */

/* ---- tables the core holds ---- */
static int16_t SIN[1024];               /* Q14 */
static uint16_t RTAB[512];              /* 2^20 / m, m = 512..1023 */
static const uint8_t BAYER[4][4] = { { 0, 8, 2, 10 }, { 12, 4, 14, 6 }, { 3, 11, 1, 9 }, { 15, 7, 13, 5 } };
/* -dither2: dithering no coarser than 2 x 2. The light: the 4 levels and a checkerboard halfway
 * between each two, 7 shades a material. Material blends and opacity: the 2 x 2 ordered
 * pattern (quarters), its thresholds in the 16ths the 4 x 4 one uses (the middle of each quarter) */
static int opt_dither2 = 1, opt_water4 = 1;              /* opt_water4: under -dither2 the water keeps the 4 x 4 (-nowater4: not) */
static const uint8_t B2T[2][2] = { { 2, 10 }, { 14, 6 } };
#define DTH(i, j) (opt_dither2 ? B2T[(i) & 1][(j) & 1] : BAYER[(i) & 3][(j) & 3])

/* ---- the palette (5-bit RGB): BG1 materials, BG3 light, by adding ---- */
/* PAL1 16-79: the SNES sprite (OBJ) palettes 4-7 (CGRAM 192-255; 4-7 take colour math, so the light
 * layer adds to them as to BG1), colour c of OBJ palette P at 16 + (P - 4) x 16 + c (-objmock) */
static uint8_t PAL1[80][3], ADD3[4][3];         /* this frame's (set_palette), from the day's below */
/* -nomerge: dark rock (11) keeps a colour of its own. By default it merges into dark forest (8, one
   dark mossy grey for both), and colour 11 becomes the night light: the sun's colour, the stars and
   the BG1 moon (SUNC), so colour 13 goes back to the road and the town's walls. */
static int opt_merge = 1;
#define SUNC  (opt_merge ? 11 : 13)
#define DROCK (opt_merge && !opt_split ? 8 : 11)   /* (-split: dark rock is rock, not the merged dark moss, which -split draws dark green) */
static const uint8_t OBJ_DAY[64][3] = {
    /* 4: the hero: skin, hair, tunic, its trim, boots, trousers, eyes */
    { 0, 0, 0 }, { 28, 20, 15 }, { 11, 6, 2 }, { 4, 9, 24 }, { 26, 22, 6 }, { 8, 5, 3 }, { 15, 12, 8 }, { 2, 2, 3 },
    { 0, 0, 0 }, { 0, 0, 0 }, { 0, 0, 0 }, { 0, 0, 0 }, { 0, 0, 0 }, { 0, 0, 0 }, { 0, 0, 0 }, { 0, 0, 0 },
    /* 5: the airship: hull, hull dark, envelope, its stripe, fin, brass, propeller */
    { 0, 0, 0 }, { 16, 9, 4 }, { 9, 5, 2 }, { 27, 25, 19 }, { 25, 6, 5 }, { 6, 11, 22 }, { 27, 21, 6 }, { 12, 12, 13 },
    { 0, 0, 0 }, { 0, 0, 0 }, { 0, 0, 0 }, { 0, 0, 0 }, { 0, 0, 0 }, { 0, 0, 0 }, { 0, 0, 0 }, { 0, 0, 0 },
    /* 6: the castle: stone, dark stone, roofs, flag, door, banner */
    { 0, 0, 0 }, { 21, 21, 23 }, { 13, 13, 16 }, { 6, 8, 23 }, { 29, 26, 4 }, { 8, 5, 3 }, { 25, 4, 6 }, { 0, 0, 0 },
    { 0, 0, 0 }, { 0, 0, 0 }, { 0, 0, 0 }, { 0, 0, 0 }, { 0, 0, 0 }, { 0, 0, 0 }, { 0, 0, 0 }, { 0, 0, 0 },
    /* 7: the windmill: whitewash, timber, roof, sails, sail frame */
    { 0, 0, 0 }, { 27, 26, 22 }, { 10, 6, 3 }, { 22, 8, 4 }, { 25, 24, 19 }, { 9, 6, 4 }, { 0, 0, 0 }, { 0, 0, 0 },
    { 0, 0, 0 }, { 0, 0, 0 }, { 0, 0, 0 }, { 0, 0, 0 }, { 0, 0, 0 }, { 0, 0, 0 }, { 0, 0, 0 }, { 0, 0, 0 } };
static void obj_palette(int d, int w) {               /* by the day like the ground's: night 1/3, warmed at sunset */
    int i, k;
    for (i = 0; i < 64; i++)
        for (k = 0; k < 3; k++) {
            int day = OBJ_DAY[i][k], night = day * 85 / 256 + (k == 2), v = (night * (256 - d) + day * d) >> 8;
            v += k == 0 ? (w * 3) >> 8 : k == 2 ? -((w * 2) >> 8) : 0;
            PAL1[16 + i][k] = (uint8_t)(v < 0 ? 0 : v > 31 ? 31 : v);
        }
}
static uint8_t PAL1_DAY[16][3] = {                       /* (8 changed by the merge, at init) */
    { 0, 0, 0 },                                  /* 0: transparent, never drawn (the backdrop) */
    { 2, 5, 14 }, { 3, 10, 18 }, { 22, 20, 12 },   /* deep water, shallow, sand */
    { 12, 19, 6 }, { 8, 15, 5 }, { 5, 11, 4 },     /* light grass, grass, dark grass */
    { 3, 9, 4 }, { 2, 6, 3 }, { 14, 10, 6 },       /* forest, dark forest, dirt */
    { 12, 11, 10 }, { 8, 8, 8 }, { 23, 24, 26 },   /* rock, dark rock, snow */
    { 16, 14, 10 }, { 18, 9, 7 }, { 8, 14, 26 },   /* road, town, the sky */
};
static const uint8_t ADD3_DAY[4][3] = { { 0, 0, 0 }, { 2, 2, 3 }, { 5, 5, 6 }, { 9, 9, 10 } };

/* ---- the sun and the time of day (-sun) ----
 * The world is WORLD_C cells round (the 256-cell terrain repeats in it for
 * now); the sun's hour angle at a vertex is the time plus its longitude,
 * so one side of the world has day while the other has night, and the
 * line between them sweeps round. A vertex's light is its slope (height
 * differences over its level's step) dotted with the sun: a few multiplies
 * and a 1/sqrt table. The mood (night's dark, sunset's warmth, the sky) is
 * the palette, sent with every frame anyway. Off: the baked light, the
 * day's palette, as before. */
static int opt_worldc = 8192;                             /* -worldc C: the world's circumference, cells (pole to pole C / 2); the world data's, from the globe tool */
static int opt_sun = 0, opt_time = 0, opt_tilt = 70;   /* time: 1024ths of a day, 0 = noon at x = 0; tilt ~25 deg */
/* -flatground [-flatlevel L] (John, 2026-11-08: the grassland shimmers under its light): the
 * land and the sand take one light, L 16ths (32: exactly two levels, so no dither at all), no
 * slope, no terrain shadow, no haze; lanterns still add. The low woods' flat tops too (their
 * rims, the pines, the sea, lava and every object keep their own). */
static int opt_flatground = 0, opt_flatlevel = 32;
/* -graymtn (John, 2026-11-09: "some gray mountains"): rock in some ranges gray, not tan. A slow world noise
   (256 cells) picks the ranges; their rock cells are material 14 (on the land only: a mesh's 14 is still
   dirt, and in the sky 14 is the stars'), drawn from BG1's index 12, violet's dark base, which nothing
   draws with -skydith: it becomes a gray stone, its four shades as the tan's.
   -tall (John: "taller mountains"): the height unit 24 -> 40 (1/256 cells), the land's heights remapped
   g(u) = u x 24/40 + a u^2 above the sea, so the lowlands stand as they were and the peaks rise 1.67x
   (17 cells over the sea -> 29). The materials are decided before, on the old heights: the same world,
   stretched upward. On the core: the height unit a world constant (it was the spec's fixed 24) */
static int opt_graymtn = 0, opt_tall = 0;
/* -grassbake (John, 2026-11-09: "get all of the lighting baked into the terrain grass ... brown pops in and out as
   I walk past grass. It might be LOD changing too close to the character"): a coarse level's triangle takes one
   material pair, its level's, so where light, mid and dark grass speckled cell by cell a triangle's colour
   flipped whole as the rings (on the camera, 14 cells behind the hero: ring 0's edge passes ~14 cells to each
   side of it) moved. Now the grass is one pair, light grass (4) and grass (5), everywhere and at every level,
   and its variety is the material blend's per-vertex share of 5, baked: the slope under the bake's fixed sun,
   a slow noise (meadows), darker up high (where dark grass was). A coarse vertex takes its block's mean share,
   and the morph slides the shares between levels, so nothing flips. The core: as the material blend is */
static int opt_grassbake = 0;
static uint8_t gshare[GN * GN];                          /* a grass cell's share of 5, 16ths (-grassbake) */
static uint8_t hpg[GN * GN], hpr[GN * GN];               /* the heights (drawn, true) bake() made the light and materials from: before -tall */
static int cur_land = 0;                                 /* (the ground's grid triangles: a 14 is gray rock) */
/* -dry T (John, 2026-11-09: variety instead of lighting): grass cells where a world-fixed noise (32- and
   8-cell scales) passes T become dry grass, material 13 (not with -volcano, whose crust it is); the map
   a world editor would paint. ~0.47 makes a fifth to a third of the grass dry */
static double opt_dry = 0;
/* ... but the mountains keep a dull shading (John, 2026-11-08): rock, dark rock (merged into 8) and
   snow take their usual light pulled halfway to the flat level, on the fine dither, so a slope
   reads without stepping a whole level */
#define FG_DULL(m)    ((m) == 10 || (m) == 12 || (m) == DROCK || (opt_graymtn && (m) == 14))
#define FG_DULLED(l)  (l)                        /* (was halfway to the flat level; John, 2026-11-09: "the brown
                                                    mountains lose their definition": the whole shading now) */
static int opt_days = 1;                                /* fly -sun: days over the flight */
static int sun_tod, day_k = 256, haze_k, sun_gain = 256;    /* this frame's time, daylight at the camera (0..256), haze, exposure (Q8) */
/* the 65816's time of day (ops 4-7): the sky's base colour (5-bit RGB, replacing the day's), the sun's and the moon's
 * directions (world, unit vectors), the star globe's angle (1024ths). Each is the FPGA's only while set; until then the
 * hour (sun_tod) drives them as before */
static int cmd_sky_set, cmd_sun_on, cmd_moon_on, cmd_star_on;
static int cmd_sky_rgb[3];
static double cmd_sun[3], cmd_moon[3], cmd_star_rot;
static int cmd_sun_az, cmd_sun_el, cmd_moon_az, cmd_moon_el;   /* the 65816's angles (1024ths): the stamps' positions */
static int sun_warm = 0;                                /* set_palette's sunset warmth, w (0..256; -fam: the land's dusk blend) */
/* the time register is 16 bits, 1/65536 of a day: sun_tod the 1024ths, sun_frac the 64ths of one, so a
 * 20-30 minute day moves the sun a little every frame (with only the 1024ths a step came every ~1.5 s and
 * flipped every triangle near a dither threshold at once); the sine table is interpolated by the fraction */
static int sun_frac = 0;
static int sinq(int i, int frac64) { int a = SIN[i & 1023], b = SIN[(i + 1) & 1023]; return a + (((b - a) * frac64) >> 6); }
/* the camera's pitch between its 1024ths, in 64ths (John, 2026-11-09: the globe was jumpy on a climb: a whole pitch
   step is ~ a row, so a slow tilt moved the picture a row at a time while the height moved it smoothly, and the two
   took turns, a row back and forth). 0 unless a flight sets it (FLY_CAM): the transform, the culling and the sky
   take the sine and cosine between the table's entries. On the core: the angle in finer units, the table read
   with one interpolation (as the sun's already is) */
static int cam_pf = 0;
static int cam_yf = 0;                                  /* and the yaw's (John, 2026-11-09: "fix the yaw stepping too"): a slow turn moved */
                                                         /*   the picture ~a pixel at the sides a step; the flight's circle rounded its angle */
static int opt_expose = 1, opt_expmax = 1024;
/* -fixedlight (John, 2026-11-09: no dynamic lighting from the sun at all; shadows only under objects, to
   steer by): every surface lit by one fixed light (the baked one: from the north-west, ~50 degrees up),
   so nothing changes as the sun moves (the sun's light crossing a shade's threshold was what flipped
   whole patches: the shimmer and the pops). The sun still sets the time of day: the palette (or the
   families' tint and brightness), the haze, the sky's bodies. No exposure, no terrain shadow sweep, no
   cloud shadows on the ground; a model's shadow falls straight down, outlined by its faces up */
static int opt_fixedlight = 0;
/* -solid (-fam; John, 2026-11-09: "I don't like the dithering", and a sky band darker than the one above it
   toward the horizon): no dither anywhere. Each pixel one whole shade (rounded), a material blend the larger
   share, the sky one family colour a row (the nearest to the old sky's, never darker than the row above:
   at night the nearest pairs had stepped down and back up), the levels (clouds, the moon) rounded, and no
   dusk blend. The palette as -fam: BG1's 16 never change, only the 4 shades and the brightness */
static int opt_solid = 0;
/* -solidsky (John, 2026-11-09: "just no dithering for the sky"): only -solid's sky (one colour a row, never
   darker than the row above); the land, water, objects and clouds keep their dither. -solid includes it */
static int opt_solidsky = 0;
/* -skybd (-fam; John, 2026-11-09: the sky in the families' colours looked worse, "go back to not using BG1"):
   BG1 leaves the sky transparent: the backdrop, CGRAM 0, any colour, set each frame to the old palette's sky
   (so the dusk fades as before), less BG3's 4 shades in bands by the light (darker up), no dither. Every HDMA
   channel is the siphon's, so no per-line colour; this costs one CGRAM word a frame. The stars and the moon
   are BG1's white. Index 0 was the gray family's dark base: gray shades 0-3 go (rock's to the blue's dark
   base, slate; snow's to 4). BG1's 1-15 never change */
static int opt_skybd = 0;
static int opt_skyflat = 0;
/* -skyline (-skybd; John, 2026-11-09: "smooth background gradients down the screen"): the backdrop a colour a
   line, written by an HDMA channel taken from the siphon ($2121 twice, $2122 twice: 4 B a line, ~2.3 KB a
   game frame of the ~12 KB spare). Each line's colour is the old palette's sky at that row's elevation
   (b2_skycol: it follows the pitch), so the sky is a 15-bit gradient, no dither, no bands; BG1's 1-15 never
   change. The sky's BG3 is 0 (COLDATA). <prefix>.bd: the 192 lines' backdrop words (BGR555, little end) */
static int opt_skyline = 0;
/* -skybg2 (John, 2026-11-09: the gradient on its own background, colour 0 left alone): the sky's gradient on
   BG2, below BG1 and out of the colour math, one opaque tile everywhere in BG2's colour 1, which the HDMA
   channel rewrites each line (CGADD 17: $2121 twice, $2122 twice). BG1's index 0 (transparent) shows it: the
   sky. The gray family's dark base, which was the backdrop through index 0, takes red's dark slot (BG1 index
   2); red keeps its light base, lava's crust (red's only dark) goes to orange's dark. Rock and snow are as
   they were. The backdrop (CGRAM 0) stays black (the side columns). <prefix>.bd: BG2 colour 1 by line */
static int opt_skybg2 = 0, opt_splitmtn = 0;
/* -skyld (John, 2026-11-09, after the HDMA gradient failed on the cart: "go back to line dither but even lower
   in contrast"): no HDMA, the sky in BG1's colours again, a whole line one colour: each row the pair nearest
   the old sky there, the rows taking the upper by an 8-line order (the mix in 16ths), and the pair's contrast
   weighted SKYK (4) times as before, so close pairs win. Gray's dark base stays in red's slot (-skybg2's,
   for -splitmtn's stone); the backdrop black. Neither dark (gray's, red's) is a sky colour */
static int opt_skyld = 0;
static uint8_t fam_bdline[192][3];
/* -skytiles (John, 2026-11-09: "only two bands show during the day; use the extra background with a gradient
   colour not linked to colour 0"): the sky on BG2, no HDMA. 15 solid tiles (colours 1-15 of BG2's palette 1,
   CGRAM 17-31) and a map whose row R is band clamp(R - 7, 1, 15) in every column, set once by the player; BG2
   under BG1 (whose index 0 is the sky) and out of the colour math. Band k spans the level camera's rows
   8 (k - 1) .. 8 k - 1 (map pixel rows 64 more), and its colour is the old sky's at the band's middle: 15
   bands from the zenith (29 degrees up) to the horizon, ~12 of them in a level view. BG2VOFS each frame puts
   the map on the elevations (the pitch): the moon's 6 bytes carry it (WH2 8, WH3 247, HOFS 0). The colours
   ride in the frame's CGRAM. <prefix>.b2r: the 192 rows' colours as BG2 shows them (the packer's check);
   <prefix>.b2v: BG2VOFS */
static int opt_skytiles = 0, fam_b2vofs = 0;
static uint8_t fam_b2col[16][3];                             /* -skyflat (-skybd; John, 2026-11-09): the sky one colour, the old sky's at half its light, no bands */
static int opt_nodusk = 0;                              /* -nodusk: no dusk blend on the land (John: "looks worse") */
/* -split (John, 2026-11-09, after the families' dusk looked worse): BG1's 16 colours split, 7 for the
   terrain and 7 for the objects, so neither's colours touch the other's; each colour's 4 shades are the 4
   gray modifiers (BG3 + COLDATA) subtracted; the shades are baked (the fixed light, -fixedlight); day and
   night only change the modifiers' intensity (all 4 alike, gray), never BG1 and never the brightness.
   Colour 0 (the backdrop) is the sky, 15 the sun, moon and stars. Implies -fam and -fixedlight */
static int opt_split = 0;
/* -farclean N (-split; John, 2026-11-09: the far snow caps kept brown and green pixels, "just get rid
   of dither for snow at a certain distance"): past N cells a triangle with snow (12) in it is drawn
   without dither: a pixel takes the larger of the blend's two materials (the snow line a clean edge)
   and its shade rounded to a whole one. Everything else keeps its dither. 0: dither everywhere.
   For the core: the raster's own depth against a register, the blend's share against a half */
static int opt_farclean = 40;
/* -farlight: and far snow's light rounded to a whole shade too (the way -farclean was): its shading stopped at
   that distance, a ring travelling with the camera over the snow caps (John, 2026-11-10: "When traveling across the
   snow caps, I can see in a ring distance the shading stop"). Off: far snow keeps its light's dither, only its
   materials' blend goes (the brown and green pixels) */
static int opt_farlight = 0;
/* -hdark N (-split; John, 2026-11-09, picked over a fade into the sky, whose dots read as noise):
   the terrain darkens toward the horizon, from N cells to 2 whole shades darker by 256 (the far ring's
   edge), in half shades. 0: off. For the core: the pixel's depth through a small table to a subtract */
static int opt_hdark = 96;
/* -skygrad (-split; John, 2026-11-09: "the sky has a band that is not really a gradient"): the sky's
   shade in 16ths, dithered 4 x 4 between its two shades, instead of half shades on a checkerboard
   (7 flat bands). 0 (-noskygrad): as before. For the core: the row's level through the 4 x 4 pattern */
static int opt_skygrad = 1;
static int opt_bg2sky = 1;                              /* -split: the sky on BG2 (see b2s_frame); -nobg2sky: BG1's backdrop, as before */
static int opt_skylines = 1;                            /* -bg2sky: a line's colour dithered between lines (John, 2026-11-09); -noskylines: rounded */
static int opt_skytv = 1;                               /* -bg2sky -skylines: the pattern moves down each TV frame; -noskytv: still */
static int opt_skyshow = -1;                            /* -skyshow T: the preview shows TV frame T (0-2); -1: their mean (what the eye sees) */
static void sun_q14(i64 cam_x, double *sv);
static uint16_t NRM[1024];                              /* Q14 1/sqrt(1 + i/16) */
#define AMB     4                                       /* moonlight, 16ths of a level */

/* ============================================================ the terrain bake */
static uint32_t hash2(int x, int z) {
    uint32_t h = (uint32_t)x * 374761393u + (uint32_t)z * 668265263u + (uint32_t)opt_seed * 2246822519u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return h ^ (h >> 16);
}
static double vnoise(double x, double z, int period) {
    int x0 = (int)floor(x), z0 = (int)floor(z);
    double fx = x - x0, fz = z - z0;
    double sx = fx * fx * (3 - 2 * fx), sz = fz * fz * (3 - 2 * fz);
#define LAT(i, j) ((hash2(((i) % period + period) % period, ((j) % period + period) % period) & 0xFFFF) / 65535.0)
    double a = LAT(x0, z0), b = LAT(x0 + 1, z0), c = LAT(x0, z0 + 1), d = LAT(x0 + 1, z0 + 1);
#undef LAT
    return (a + (b - a) * sx) * (1 - sz) + (c + (d - c) * sx) * sz;
}

/* -volcano [X,Z,A]: a volcano baked into the terrain (John, 2026-11-07: lava in a crater, leaking out of
 * the side). A cone of radius VO_R over the ground, a rim at VO_RIM with a notch toward A degrees (atan2
 * of z, x) a little lower than the lake, the lake (VO_LAKE) filling the crater, and a flow from the notch
 * down the flank, winding, carved 3 units into it, widening, out past the foot. Lava is colours 13 (the
 * crust, (22, 6, 2)) and 11 (the hot glow, (31, 22, 6)), fixed day and night: a lava vertex takes no
 * light (level 0: the colour as it is), so it glows in the dark and in shadow. The core needs nothing new:
 * two materials, a light of 0. The game's world tool paints it; here it's placed by hand, in the 256-cell
 * tile, clear of the towns' rings. */
static int opt_volcano = 0, vo_x = 220, vo_z = 40;
static double vo_ang = 219;
#define VO_R     30.0                                   /* the cone's foot, cells */
#define VO_RC    7.0                                    /* the rim, cells from the centre */
#define VO_RIM   222.0
#define VO_LAKE  204.0
#define VO_NOTCH 22.0                                   /* the rim's dip toward the flow (below the lake: it spills) */
#define VO_FLOW  (VO_R + 10.0)                          /* the flow's end, cells from the centre */
static void vo_polar(int x, int z, double *r, double *a) {   /* (wrapped in the tile) */
    int dx = ((x - vo_x) % GN + GN + GN / 2) % GN - GN / 2, dz = ((z - vo_z) % GN + GN + GN / 2) % GN - GN / 2;
    *r = hypot(dx, dz);
    *a = atan2(dz, dx) - vo_ang * M_PI / 180;
    while (*a > M_PI) *a -= 2 * M_PI;
    while (*a < -M_PI) *a += 2 * M_PI;
}
/* how far across the flow a cell is (0 the middle, 1 its edge; > 1 outside), and how far along (0..1) */
static double vo_flow(double r, double a, double *along) {
    double lat, hw;
    *along = (r - VO_RC) / (VO_FLOW - VO_RC);
    if (r < VO_RC - 1 || r > VO_FLOW || cos(a) <= 0) return 9;
    lat = r * sin(a) - 3.0 * sin(r * 0.33) * (r - VO_RC) / (VO_FLOW - VO_RC);   /* the path winds more as it goes */
    hw = 2.6 + 0.1 * (r - VO_RC);                      /* (half its width: wider, so crust, core and crust are two cells or more each and nudged
                                                            make lines: John, 2026-11-10, "not a smooth contour still"; was 1.3 + 0.09) */
    return fabs(lat) / hw;
}
static double vo_height(int x, int z, double h) {
    double r, a, along, u, rim, f;
    vo_polar(x, z, &r, &a);
    if (r >= VO_R && r > VO_FLOW) return h;
    rim = VO_RIM - VO_NOTCH * pow(fmax(0, cos(a)), 12);  /* the notch */
    if (r < VO_RC - 2) h = VO_LAKE;                      /* the lake */
    else if (r < VO_RC) h = VO_LAKE + (rim - VO_LAKE) * (r - (VO_RC - 2)) / 2;   /* the crater's inner wall */
    else if (r < VO_R) {
        u = (r - VO_RC) / (VO_R - VO_RC);
        h = h + (rim - h) * pow(1 - u, 1.6);             /* the cone, down to the ground at its foot */
    }
    f = vo_flow(r, a, &along);
    if (f < 1 && r >= VO_RC - 1) h -= 3 * (1 - f * f);   /* the channel the flow cuts */
    return h;
}
/* the volcano's material for a cell, or -1 for the ground's own */
/* (John, 2026-11-10, "Could I get the lava cleaned up": the hot and the crust were a cell's hash each, so
   neighbours flipped at random and the flow was spikes, worse nudged. Now shapes a few cells across: the
   hot core a band down the flow's middle, narrowing as it cools, its edge wavering by a 4-cell noise; the
   crust's cracks and the lake's glow where another such noise is high) */
static int vo_mat(int x, int z, int h) {
    double r, a, along, f, v, w;
    vo_polar(x, z, &r, &a);
    v = vnoise(x / 4.0 + 11.3, z / 4.0 + 2.9, GN / 4);
    w = vnoise(x / 4.0 + 5.1, z / 4.0 + 8.7, GN / 4);
    if (r < VO_RC - 2) return r > VO_RC - 3.2 || v > 0.62 ? 11 : 13;   /* the lake: crust, glowing cracks; hot at its shore */
    f = vo_flow(r, a, &along);
    if (f < 1 && h >= SEA) {
        if (f < 0.55 - 0.3 * along + 0.12 * (v - 0.5)) return 11;   /* the flow's hot middle, cooling as it goes (its edge wavering a little: not broken) */
        return w > 0.72 ? 11 : 13;                       /* the crust, a crack glowing here and there */
    }
    if (r < VO_R) return 10;                             /* the cone: bare rock */
    return -1;
}
static int vo_lava(int x, int z) { return opt_volcano && opt_merge && (CELL(mat, x, z) == 13 || CELL(mat, x, z) == 11); }

static void bake(void) {
    static double hf[GN * GN];
    double lo = 1e9, hi = -1e9;
    int x, z;
    for (z = 0; z < GN; z++)
        for (x = 0; x < GN; x++) {
            double v = 0, amp = 1, tot = 0;
            int sp;
            for (sp = 64; sp >= 4; sp >>= 1) {
                v += amp * vnoise((double)x / sp, (double)z / sp, GN / sp);
                tot += amp;
                amp *= 0.5;
            }
            v /= tot;
            if (BIGWORLD) {                              /* continents: slow noise (GN/4, /8, /16: 512, 256, 128 cells at 2,048) decides land and sea, the window's hills ride on it */
                double c = 0, ca = 1, ct = 0;
                for (sp = GN / 4; sp >= GN / 16; sp >>= 1) { c += ca * vnoise((double)x / sp + 17.3, (double)z / sp + 5.1, GN / sp); ct += ca; ca *= 0.55; }
                c /= ct;
                v = 0.5 * v + 1.15 * (c - 0.5);
            }
            hf[z * GN + x] = v;
            if (v < lo) lo = v;
            if (v > hi) hi = v;
        }
    if (opt_hblur > 0) {                                 /* -hblur S: a Gaussian of sigma S cells over the field, wrapping, before the heights are made whole */
        int R = (int)ceil(3 * opt_hblur), W1 = 2 * R + 1, i, j;
        double *kn = malloc(sizeof(double) * W1 * W1), *hb = malloc(sizeof(double) * GN * GN);
        for (j = -R; j <= R; j++)
            for (i = -R; i <= R; i++)
                kn[(j + R) * W1 + (i + R)] = exp(-(double)(i * i + j * j) / (2 * opt_hblur * opt_hblur));
        for (z = 0; z < GN; z++)
            for (x = 0; x < GN; x++) {
                double s = 0, n = 0;
                for (j = -R; j <= R; j++)
                    for (i = -R; i <= R; i++) {
                        double k = kn[(j + R) * W1 + (i + R)];
                        s += k * hf[((z + j + GN) % GN) * GN + (x + i + GN) % GN];
                        n += k;
                    }
                hb[z * GN + x] = s / n;
            }
        memcpy(hf, hb, sizeof(double) * GN * GN);
        free(kn); free(hb);
    }
    for (z = 0; z < GN; z++)
        for (x = 0; x < GN; x++) {
            double v = (hf[z * GN + x] - lo) / (hi - lo);
            int h = (int)(v * v * 255.0 * 1.15);          /* lowlands wider, peaks sharper */
            if (h > 255) h = 255;
            if (opt_volcano) h = (int)lrint(vo_height(x, z, h));
            if (h > 255) h = 255;
            CELL(hgt, x, z) = (uint8_t)(h < SEA ? SEA : h);
            CELL(hraw, x, z) = (uint8_t)h;
            CELL(mat, x, z) = (uint8_t)h;                 /* the true height, for now */
        }
    /* materials and the baked light: the sun's angle on the cell, 0..40 of 48 */
    {
        double sl = sqrt(0.55 * 0.55 + 0.75 * 0.75 + 0.35 * 0.35);
        double sun[3] = { -0.55 / sl, 0.75 / sl, -0.35 / sl };
        for (z = 0; z < GN; z++)
            for (x = 0; x < GN; x++) {
                int h0 = CELL(mat, x, z), h = CELL(hgt, x, z);
                double gx = (CELL(hgt, x + 1, z) - CELL(hgt, x - 1, z)) * HS / 512.0;
                double gz = (CELL(hgt, x, z + 1) - CELL(hgt, x, z - 1)) * HS / 512.0;
                double nl = sqrt(gx * gx + 1 + gz * gz);
                double b = (-gx * sun[0] + sun[1] - gz * sun[2]) / nl;
                double slope = sqrt(gx * gx + gz * gz);
                int m, n = (int)(hash2(x * 7, z * 13) & 3);
                if (b < 0) b = 0;
                if (h0 < SEA)       m = h0 < SEA - 15 ? 1 : 2;
                else if (h < SEA + 5)  m = 3;
                else if (slope > 1.1)  m = h > 170 ? DROCK : 10;
                else if (h < 95)       m = n ? 4 : 5;
                else if (h < 125)      m = n ? 5 : 6;
                else if (h < 155)      { m = n ? 7 : 8; CELL(fmask, x, z) = 1; }   /* the forest */
                else if (h < 195)      m = slope > 0.6 ? DROCK : 10;
                else                   m = 12;
                if (opt_dry > 0 && !opt_volcano && (m == 4 || m == 5 || m == 6)
                    && 0.65 * vnoise(x / 32.0, z / 32.0, GN / 32) + 0.35 * vnoise(x / 8.0, z / 8.0, GN / 8) > opt_dry)
                    m = 13;                              /* -dry: dry grass */
                if (opt_graymtn && m == 10 && vnoise(x / 256.0 + 3.7, z / 256.0 + 9.2, GN / 256) > 0.5)
                    m = 14;                              /* -graymtn: a gray range's rock */
                if (opt_volcano && opt_merge) {
                    int vm = vo_mat(x, z, h);
                    if (vm >= 0) { m = vm; CELL(fmask, x, z) = 0; }   /* (no forest on the cone) */
                }
                CELL(shd, x, z) = (uint8_t)(m <= 2 ? 22 : (int)(b * 40.0 + 0.5));
                CELL(mat, x, z) = (uint8_t)m;
            }
    }
    if (opt_grassbake)                                   /* -grassbake: the grass one material, its shading a share */
        for (z = 0; z < GN; z++)
            for (x = 0; x < GN; x++) {
                int m = CELL(mat, x, z), h = CELL(hgt, x, z);
                double lit = (CELL(shd, x, z) - 14) / 22.0, w;
                if (m != 4 && m != 5 && m != 6) continue;
                lit = lit < 0 ? 0 : lit > 1 ? 1 : lit;
                w = 13 * (1 - lit) + 5 * (vnoise(x / 16.0 + 4.1, z / 16.0 + 7.7, GN / 16) - 0.5) + (h >= 95 ? 3 : 0);
                CELL(gshare, x, z) = (uint8_t)(w < 0 ? 0 : w > 16 ? 16 : lrint(w));
                CELL(mat, x, z) = 4;
            }
    memcpy(hpg, hgt, sizeof hpg); memcpy(hpr, hraw, sizeof hpr);   /* (for cell_rebake, the editor's) */
    if (opt_tall) {                                      /* -tall: the land's heights for the new unit */
        double a = (185.0 - 185.0 * 24 / HS) / (185.0 * 185.0);
        for (z = 0; z < GN; z++)
            for (x = 0; x < GN; x++) {
                int k;
                for (k = 0; k < 2; k++) {
                    uint8_t *ph = k ? &CELL(hraw, x, z) : &CELL(hgt, x, z);
                    double u = *ph - SEA, hn;
                    if (u <= 0) continue;
                    hn = SEA + u * 24 / HS + a * u * u;
                    *ph = (uint8_t)(hn > 255 ? 255 : lrint(hn));
                }
            }
    }
    memcpy(hgtg, hgt, sizeof hgtg);
    if (opt_canopy) {
        /* each forest (4-connected cells) and how deep each cell is in it (steps to a cell outside) */
        static int stack[GN * GN], dist[GN * GN];
        int i, sp, q0, q1;
        nforest = 0;
        memset(fid, 0, sizeof fid);
        for (i = 0; i < GN * GN; i++) dist[i] = fmask[i] ? 1 << 20 : 0;
        q0 = q1 = 0;
        for (i = 0; i < GN * GN; i++) if (!fmask[i]) stack[q1++] = i;
        while (q0 < q1) {                                /* breadth-first from every cell outside */
            int c = stack[q0++], cx = c % GN, cz = c / GN, k;
            static const int DX[4] = { 1, -1, 0, 0 }, DZ[4] = { 0, 0, 1, -1 };
            for (k = 0; k < 4; k++) {
                int nx = (cx + DX[k]) & (GN - 1), nz = (cz + DZ[k]) & (GN - 1), nn = nz * GN + nx;
                if (dist[nn] > dist[c] + 1) { dist[nn] = dist[c] + 1; stack[q1++] = nn; }
            }
        }
        for (i = 0; i < GN * GN; i++) {
            if (!fmask[i] || fid[i] || nforest >= MAXFOREST - 1) continue;
            nforest++;
            fsize[nforest] = 0; fdeep[nforest] = 0; fcx[nforest] = i % GN; fcz[nforest] = i / GN;
            sp = 0; stack[sp++] = i; fid[i] = (uint16_t)nforest;
            while (sp) {
                int c = stack[--sp], cx = c % GN, cz = c / GN, k;
                static const int DX[4] = { 1, -1, 0, 0 }, DZ[4] = { 0, 0, 1, -1 };
                fsize[nforest]++;
                if (dist[c] > fdeep[nforest]) { fdeep[nforest] = dist[c]; fcx[nforest] = cx; fcz[nforest] = cz; }
                for (k = 0; k < 4; k++) {
                    int nn = ((cz + DZ[k]) & (GN - 1)) * GN + ((cx + DX[k]) & (GN - 1));
                    if (fmask[nn] && !fid[nn]) { fid[nn] = (uint16_t)nforest; stack[sp++] = nn; }
                }
            }
            /* its height by its size: small woods to the hero's hair (the head pokes out), middling
               ones just over it, big old forests well over (the hero's silhouette shows) */
            fh_small = (int)lrint(13 * 24.0 / HS);       /* (in cells as at HS 24: -tall makes the hills, not the trees, taller) */
            fheight[nforest] = fsize[nforest] < 120 && !opt_woodpines ? fh_small : (int)lrint((fsize[nforest] < 500 ? 17 : 26) * 24.0 / HS);   /* (-woodpines: the small woods pines too, no rounded body) */
        }
        for (i = 0; i < GN * GN; i++) fdist[i] = (uint8_t)(dist[i] > 255 ? 255 : dist[i]);
        /* each forest's floor, the lid of its mesh over the ground: a low wood at the hero's
           brow (only the head shows), others at 70% of their height, under their trees */
        for (i = 1; i <= nforest; i++) ffloor[i] = fheight[i] <= 13 ? 13 : fheight[i] * 7 / 10;
        {   /* the field the objects' outlines are traced in: the mask, blurred twice */
            static float t0[GN * GN];
            int pass, x, z;
            for (i = 0; i < GN * GN; i++) fv[i] = fmask[i] ? 1.0f : 0.0f;
            for (pass = 0; pass < 2; pass++) {
                memcpy(t0, fv, sizeof t0);
                for (z = 0; z < GN; z++)
                    for (x = 0; x < GN; x++) {
                        float a = 0;
                        int u, v;
                        for (v = -1; v <= 1; v++) for (u = -1; u <= 1; u++) a += CELL(t0, x + u, z + v);
                        CELL(fv, x, z) = a / 9.0f;
                    }
            }
        }
        {   /* the far rings' blocks (4 x 4 and 8 x 8 quads): a forest's where half or more is it */
            int lv;
            for (lv = 0; lv < 2; lv++) {
                int B = 4 << lv, nb = GN / B, bx, bz;
                for (bz = 0; bz < nb; bz++)
                    for (bx = 0; bx < nb; bx++) {
                        int cnt[MAXFOREST > 64 ? 64 : MAXFOREST], u, v, best = 0, bf = 0, k;
                        static int ids[64];
                        int nid = 0;
                        for (u = 0; u < B * B; u++) {
                            int f = CELL(fid, bx * B + u % B, bz * B + u / B);
                            if (!f) continue;
                            for (k = 0; k < nid && ids[k] != f; k++) ;
                            if (k == nid) { if (nid == 64) continue; ids[nid] = f; cnt[nid++] = 0; }
                            cnt[k]++;
                        }
                        for (v = 0; v < nid; v++) if (cnt[v] > best) { best = cnt[v]; bf = ids[v]; }
                        (lv ? fblk8 : fblk4)[bz * nb + bx] = (uint16_t)(best * 2 >= B * B ? bf : 0);
                    }
            }
        }
    }
}

/* ============================================================ the core's arithmetic */
/* 2^30 / z, z > 0: normalise z to a 10-bit mantissa m (512..1023) and an
 * exponent k (z ~ m * 2^k, low bits dropped), then 2^20/m from the table,
 * shifted by 10 - k. One table, a leading-zero count and two shifters. */
/* the region lod_maps and mix_maps compute (cells, x0 <= x < x1; wrapping): all of it but in the terrain
   editor, which recomputes round an edit */
static int rg_x0 = 0, rg_z0 = 0, rg_x1 = GN, rg_z1 = GN;

/* -matedit FILE: hand edits to the ground (tools/r3d_edit.c writes it), over the generator's: lines
   "x z material", "h x z height" (the true ground, as hraw), "t x z corner material" (a triangle's own, below)
   and "d x z diagonal" (a quad's, kept: 1 a-d, 0 b-c), cells; '#' a comment. A missing file is no edits. Applied after the
   bake, before the maps, so the levels, the blend and the edits' neighbours all follow */
static const char *opt_matedit;
static int matedit_n;
/* ---- hand-edited heights (the terrain editor's brushes) ----
 * bake() makes the light (shd) and the materials from the heights before -tall stretches them (kept: hpg,
 * hpr), so a cell whose height is changed is re-baked from those, an edited one's taken back to that scale
 * (h_pre: -tall's map inverted). cell_rebake: its light, the grass's share, and with domat its material by bake()'s rules (a
 * forest's band outside a forest is grass: the forests stay where the generator put them) */
static double h_pre(double h) {
    double a, b;
    if (!opt_tall || h <= SEA) return h;
    a = (185.0 - 185.0 * 24 / HS) / (185.0 * 185.0); b = 24.0 / HS;
    return SEA + (-b + sqrt(b * b + 4 * a * (h - SEA))) / (2 * a);
}
static void cell_rebake(int x, int z, int domat) {
    double sl = sqrt(0.55 * 0.55 + 0.75 * 0.75 + 0.35 * 0.35);
    double sun[3] = { -0.55 / sl, 0.75 / sl, -0.35 / sl };
    double h = CELL(hpg, x, z), h0 = CELL(hpr, x, z);
    double gx = (CELL(hpg, x + 1, z) - CELL(hpg, x - 1, z)) * HS / 512.0;
    double gz = (CELL(hpg, x, z + 1) - CELL(hpg, x, z - 1)) * HS / 512.0;
    double nl = sqrt(gx * gx + 1 + gz * gz), b = (-gx * sun[0] + sun[1] - gz * sun[2]) / nl, slope = sqrt(gx * gx + gz * gz);
    int m = CELL(mat, x, z), n = (int)(hash2(x * 7, z * 13) & 3);
    if (b < 0) b = 0;
    if (domat) {
        if (h0 < SEA)          m = h0 < SEA - 15 ? 1 : 2;
        else if (h < SEA + 5)  m = 3;
        else if (slope > 1.1)  m = h > 170 ? DROCK : 10;
        else if (h < 95)       m = n ? 4 : 5;
        else if (h < 125)      m = n ? 5 : 6;
        else if (h < 155)      m = CELL(fmask, x, z) ? (n ? 7 : 8) : 5;
        else if (h < 195)      m = slope > 0.6 ? DROCK : 10;
        else                   m = 12;
        if (opt_dry > 0 && !opt_volcano && (m == 4 || m == 5 || m == 6)
            && 0.65 * vnoise(x / 32.0, z / 32.0, GN / 32) + 0.35 * vnoise(x / 8.0, z / 8.0, GN / 8) > opt_dry)
            m = 13;
        if (opt_graymtn && m == 10 && vnoise(x / 256.0 + 3.7, z / 256.0 + 9.2, GN / 256) > 0.5) m = 14;
        if (opt_volcano && opt_merge) { int vm = vo_mat(x, z, (int)lrint(h)); if (vm >= 0) m = vm; }
    }
    CELL(shd, x, z) = (uint8_t)(m <= 2 ? 22 : (int)(b * 40.0 + 0.5));
    if (opt_grassbake && (m == 4 || m == 5 || m == 6)) {
        double lit = (CELL(shd, x, z) - 14) / 22.0, w;
        lit = lit < 0 ? 0 : lit > 1 ? 1 : lit;
        w = 13 * (1 - lit) + 5 * (vnoise(x / 16.0 + 4.1, z / 16.0 + 7.7, GN / 16) - 0.5) + (h >= 95 ? 3 : 0);
        CELL(gshare, x, z) = (uint8_t)(w < 0 ? 0 : w > 16 ? 16 : lrint(w));
        m = 4;
    }
    if (domat) CELL(mat, x, z) = (uint8_t)m;
}
/* ---- a triangle's own material (the terrain editor; John, 2026-11-10: "I just want to be able to assign one
 * small triangle") ----
 * A triangle's colours come from its corners, so a vertex's material shows in all six triangles round it.
 * Here a finest-level triangle can have a material of its own, drawn solid in it alone. A quad (x, z its low
 * corner) has four possible triangles, named by the corner off the diagonal (a (x, z), b (x+1, z), c (x, z+1),
 * d (x+1, z+1): the a-d diagonal's two are b's and c's, the b-c's a's and d's); tov holds a material a nibble
 * for each (0 none), tdg the diagonal kept for it (1 b-c, 2 a-d), so a later edit doesn't turn the quad's
 * triangles. The finest level only: past ring 0 the coarse levels draw the corners' blend. Hardware: a quad's
 * byte (two nibbles, as the diagonal it's drawn with; 2 bytes here) and a compare in the triangle's set-up */
static uint16_t tov[GN * GN];
static uint8_t tdg[GN * GN];
/* a finest-level triangle by its corners: its quad and the corner off its diagonal (0..3), or -1 */
static int tri_lone(int ax, int az, int bx, int bz, int qx, int qz, int *X, int *Z) {
    int xs[3] = { ax, bx, qx }, zs[3] = { az, bz, qz }, x0 = ax, z0 = az, x1 = ax, z1 = az, k, have = 0, miss;
    for (k = 1; k < 3; k++) {
        if (xs[k] < x0) x0 = xs[k];
        if (xs[k] > x1) x1 = xs[k];
        if (zs[k] < z0) z0 = zs[k];
        if (zs[k] > z1) z1 = zs[k];
    }
    if (x1 - x0 != 1 || z1 - z0 != 1) return -1;
    for (k = 0; k < 3; k++) have |= 1 << ((xs[k] - x0) + 2 * (zs[k] - z0));
    miss = 15 & ~have;
    *X = x0; *Z = z0;
    return miss == 8 ? 0 : miss == 1 ? 3 : miss == 2 ? 2 : miss == 4 ? 1 : -1;
}
static int tri_override(int ax, int az, int bx, int bz, int qx, int qz) {
    int X, Z, k = tri_lone(ax, az, bx, bz, qx, qz, &X, &Z);
    return k < 0 ? 0 : (CELL(tov, X, Z) >> (4 * k)) & 15;
}
/* ---- -despeckle N: small spots of a contrasting material cleaned up (John, 2026-11-10: "intelligent patching of
 * small spots ... on the edge of things like mountain transitions or small amounts of a non mountain texture
 * on the side of the mountain") ----
 * At the bake, before the hand edits: the materials as drawn (the grass's shades one, the forest floor's one),
 * 1) a cell with at most one 4-neighbour of its own takes its 8 neighbours' commonest (a sliver, a lone
 * cell); 2) a 4-connected patch of at most N cells takes the commonest material round it. Water (1, 2) and,
 * with -volcano, the lava (11, 13) are left as they are and only counted. The changed cells re-baked (their
 * light, the grass's share). Trees stay where they were (fmask) */
static int opt_despeckle = 0;
static long despeckle_n;
static int ds_cls(int m, int f) { return m == 5 || m == 6 ? 4 : m == 8 && f ? 7 : m; }   /* (f: in a forest; 8 is dark rock too) */
static int ds_keep(int m) { return m <= 2 || (opt_volcano && (m == 11 || m == 13)); }
static int ds_lava(int m) { return opt_volcano && (m == 11 || m == 13); }   /* (a lava speck: to the other lava only, the flow's outline kept) */
static void ds_set(int x, int z, int m) {
    if (CELL(mat, x, z) == m) return;
    CELL(mat, x, z) = (uint8_t)m;
    despeckle_n++;
}
static void cell_rebake(int x, int z, int domat);
static void height_set(int x, int z, int h);
/* 3) by the sea's level (John, 2026-11-10, "the closing of small triangles": a three-cell pond in a beach): a
   4-connected patch of at most N cells under the sea in the land, a pond, comes up to the sea's level in
   the land's commonest material round it; a patch over it in the water, an islet, goes just under it as
   shallow water. The lava is left as it is */
static void ds_sea(uint8_t *chg) {
    int *stk = malloc(sizeof(int) * GN * GN), *lab = calloc(GN * GN, sizeof(int)), i, k;
    for (i = 0; i < GN * GN; i++) {
        int under = hraw[i] < SEA, n = 0, sp = 0, cnt[16] = { 0 }, best = -1, j, lava = 0;
        static const int DX[4] = { -1, 1, 0, 0 }, DZ[4] = { 0, 0, -1, 1 };
        if (lab[i]) continue;
        stk[sp++] = i; lab[i] = 1;
        for (j = 0; j < sp; j++) {                       /* (the whole patch: a big one labelled once) */
            int q = stk[j], qx = q % GN, qz = q / GN;
            n++;
            lava |= ds_keep(mat[q]) && mat[q] > 2;
            for (k = 0; k < 4; k++) {
                int nn = ((qz + DZ[k]) & (GN - 1)) * GN + ((qx + DX[k]) & (GN - 1));
                if (!lab[nn] && (hraw[nn] < SEA) == under) { lab[nn] = 1; stk[sp++] = nn; }
            }
        }
        if (n > opt_despeckle || lava) continue;
        for (j = 0; j < sp; j++) {                       /* the rim's materials (its 8 neighbours off it) */
            int q = stk[j], qx = q % GN, qz = q / GN, dx, dz;
            for (dz = -1; dz <= 1; dz++)
                for (dx = -1; dx <= 1; dx++) {
                    int nn = ((qz + dz) & (GN - 1)) * GN + ((qx + dx) & (GN - 1));
                    if ((hraw[nn] < SEA) != under) cnt[mat[nn]]++;
                }
        }
        for (k = 0; k < 16; k++) if (cnt[k] && (under ? k > 2 : k <= 2) && (best < 0 || cnt[k] > cnt[best])) best = k;
        if (best < 0 || (under && ds_keep(best))) continue;
        for (j = 0; j < sp; j++) {
            int q = stk[j], qx = q % GN, qz = q / GN, dx, dz;
            height_set(qx, qz, under ? SEA : SEA - 1);
            if (mat[q] != best) { mat[q] = (uint8_t)best; }
            despeckle_n++;
            for (dz = -1; dz <= 1; dz++) for (dx = -1; dx <= 1; dx++) chg[((qz + dz) & (GN - 1)) * GN + ((qx + dx) & (GN - 1))] = 1;   /* (their light: the slopes round them) */
        }
    }
    free(stk); free(lab);
}
static void despeckle(void) {
    static uint8_t chg[GN * GN];
    int *stk, *lab, x, z, i, k, pass;
    despeckle_n = 0;
    if (opt_despeckle <= 0) return;
    memset(chg, 0, sizeof chg);
    for (pass = 0; pass < 2; pass++)                     /* 1) slivers and lone cells (twice: a two-cell sliver) */
        for (z = 0; z < GN; z++)
            for (x = 0; x < GN; x++) {
                static const int DX[8] = { -1, 1, 0, 0, -1, 1, -1, 1 }, DZ[8] = { 0, 0, -1, 1, -1, -1, 1, 1 };
                int m = CELL(mat, x, z), c = ds_cls(m, CELL(fmask, x, z)), same = 0, cnt[16] = { 0 }, best = -1;
                if (ds_keep(m) && !ds_lava(m)) continue;
                for (k = 0; k < 4; k++) same += ds_cls(CELL(mat, x + DX[k], z + DZ[k]), CELL(fmask, x + DX[k], z + DZ[k])) == c;
                if (same > 1) continue;
                for (k = 0; k < 8; k++) cnt[CELL(mat, x + DX[k], z + DZ[k])]++;
                for (k = 0; k < 16; k++) if (ds_cls(k, k == 8 && c == 7) != c && cnt[k] && (best < 0 || cnt[k] > cnt[best])) best = k;
                if (best < 0 || cnt[best] < 4 || (ds_lava(m) ? !ds_lava(best) : ds_keep(best))) continue;   /* (a clear majority round it, not water; lava to lava) */
                ds_set(x, z, best); chg[z * GN + x] = 1;
            }
    stk = malloc(sizeof(int) * GN * GN); lab = calloc(GN * GN, sizeof(int));
    for (i = 0; i < GN * GN; i++) {                      /* 2) small patches */
        int c, n = 0, sp = 0, cnt[16] = { 0 }, best = -1, j;
        if (lab[i] || (ds_keep(mat[i]) && !ds_lava(mat[i]))) continue;
        c = ds_cls(mat[i], fmask[i]);
        stk[sp++] = i; lab[i] = 1;
        while (sp && n <= opt_despeckle) {               /* (stops counting past N: a big patch isn't touched) */
            int q = stk[--sp], qx = q % GN, qz = q / GN;
            static const int DX[4] = { -1, 1, 0, 0 }, DZ[4] = { 0, 0, -1, 1 };
            n++;
            for (k = 0; k < 4; k++) {
                int nn = ((qz + DZ[k]) & (GN - 1)) * GN + ((qx + DX[k]) & (GN - 1));
                if (!lab[nn] && (!ds_keep(mat[nn]) || ds_lava(mat[nn])) && ds_cls(mat[nn], fmask[nn]) == c) { lab[nn] = 1; stk[sp++] = nn; }
            }
        }
        if (n > opt_despeckle) {                         /* big: label the rest of it, so it isn't walked again */
            while (sp) {
                int q = stk[--sp], qx = q % GN, qz = q / GN;
                static const int DX[4] = { -1, 1, 0, 0 }, DZ[4] = { 0, 0, -1, 1 };
                for (k = 0; k < 4; k++) {
                    int nn = ((qz + DZ[k]) & (GN - 1)) * GN + ((qx + DX[k]) & (GN - 1));
                    if (!lab[nn] && (!ds_keep(mat[nn]) || ds_lava(mat[nn])) && ds_cls(mat[nn], fmask[nn]) == c) { lab[nn] = 1; stk[sp++] = nn; }
                }
            }
            continue;
        }
        /* small: the commonest material on its rim (the 8 neighbours of its cells, not its own class) */
        sp = 0; stk[sp++] = i; lab[i] = 2;
        for (j = 0; j < sp; j++) {
            int q = stk[j], qx = q % GN, qz = q / GN, dx, dz;
            for (dz = -1; dz <= 1; dz++)
                for (dx = -1; dx <= 1; dx++) {
                    int nn = ((qz + dz) & (GN - 1)) * GN + ((qx + dx) & (GN - 1));
                    if (ds_cls(mat[nn], fmask[nn]) == c && (!ds_keep(mat[nn]) || ds_lava(mat[nn]))) {
                        if (lab[nn] != 2 && !dx != !dz) { lab[nn] = 2; stk[sp++] = nn; }   /* (4-connected: its own) */
                    } else cnt[mat[nn]]++;
                }
        }
        for (k = 0; k < 16; k++) if (cnt[k] && (best < 0 || cnt[k] > cnt[best])) best = k;
        if (best < 0 || (ds_lava(mat[i]) ? !ds_lava(best) : ds_keep(best))) continue;   /* (a patch by the water stays: a beach, a reed bed; lava to lava) */
        for (j = 0; j < sp; j++) { ds_set(stk[j] % GN, stk[j] / GN, best); chg[stk[j]] = 1; }
    }
    free(stk); free(lab);
    ds_sea(chg);
    for (z = 0; z < GN; z++)                             /* the changed cells' light, the grass's share */
        for (x = 0; x < GN; x++)
            if (chg[z * GN + x]) cell_rebake(x, z, 0);
}
/* a cell's height (the true ground; the drawn ground and a forest's floor from it) */
static void height_set(int x, int z, int h) {
    h = h < 0 ? 0 : h > 255 ? 255 : h;
    CELL(hraw, x, z) = (uint8_t)h;
    CELL(hgt, x, z) = (uint8_t)(h < SEA ? SEA : h);
    CELL(hgtg, x, z) = CELL(hgt, x, z);
    CELL(hpr, x, z) = (uint8_t)lrint(h_pre(h));
    CELL(hpg, x, z) = (uint8_t)lrint(h_pre(CELL(hgt, x, z)));
}
/* ---- cliff lines (John, 2026-11-11: "Let's talk about being able to add cliffs", "Straight down is fine, do
 * the cliff lines first"; overhangs later, each optional) ----
 * A cliff is a line (cells, a polyline) the heights don't blend across: the cells stay the ground's truth, but a
 * point within CL_NEAR of the line takes its height from the cells on its own side only. The mesh puts pairs of
 * points CL_EPS either side of the line along it (CL_SP apart, coarser at the far levels), and where it crosses
 * a tile's edge, a pair on the edge (the edge's own: both tiles have it, no crack); no other point within
 * CL_EXCL of it. The thin strip between the pairs is the cliff's face: near-vertical, its triangles the cliff's
 * material (CL_MAT, gray rock) and lit by their slope as any. Seen from the top side it's back-facing (gone).
 * A cliff's edits line: c <overhang> [m<material>] [s<slope width>] x z x z ... (the overhang 0: none; the slope 0:
 * straight down).
 * Only the mesh (-tin) draws cliffs: the grid's rings blend across them */
#define CLIFF_MAX 256
#define CLIFF_MAXP 128
typedef struct { int n; float x[CLIFF_MAXP], z[CLIFF_MAXP]; float over, slope; int mat; } cliff_t;   /* over: its overhang; slope: its width (0 straight down); mat: its face's material */
static cliff_t cliffs[CLIFF_MAX];
static int ncliff;
static int CL_MAT = 14;                                  /* -cliffmat M */
#define CL_EPS 0.1                                       /* the pair's half spacing across the line, cells (0.02: the Delaunay bridged it, a low point's circle through two bottom ones holding the top one) */
#define CL_NEAR 2.0                                      /* within it, a point's height is its own side's */
#define CL_EXCL 0.75                                     /* no other point of the mesh within it */
static void cliff_parse(const char *ln) {               /* "<overhang> x z x z ..." */
    cliff_t *C;
    int k, used;
    double v[2];
    if (ncliff >= CLIFF_MAX) return;
    C = &cliffs[ncliff];
    C->n = 0;
    if (sscanf(ln, "%f%n", &C->over, &used) != 1) return;
    ln += used;
    C->mat = CL_MAT; C->slope = 0;
    for (;;) {                                           /* (optional: m<material> s<slope>) */
        while (*ln == ' ' || *ln == '\t') ln++;
        if (*ln == 'm' && sscanf(ln + 1, "%d%n", &C->mat, &used) == 1) { ln += 1 + used; continue; }
        if (*ln == 's' && sscanf(ln + 1, "%f%n", &C->slope, &used) == 1) { ln += 1 + used; continue; }
        break;
    }
    if (C->mat < 1 || C->mat > 15) C->mat = CL_MAT;
    if (C->slope < 0) C->slope = 0;
    if (C->slope > 12) C->slope = 12;
    while (C->n < CLIFF_MAXP && sscanf(ln, "%lf %lf%n", &v[0], &v[1], &used) == 2) { C->x[C->n] = (float)v[0]; C->z[C->n] = (float)v[1]; C->n++; ln += used; }
    (void)k;
    if (C->n >= 2) ncliff++;
}
/* ---- roofs: land bridges and tunnels (John, 2026-11-11: "land bridges that you can walk over and under, as well
 * as tunnels") ----
 * The height map holds one surface at a place. A roof is a second one over a passage: a line along the passage
 * (the way under it), a half width (to the passage's banks each side). Its top is the banks' ground carried across
 * (each bank's height at its edge, straight across, a crown more at the middle); its underside an arch over the
 * passage's floor. A short one over a ravine is a land bridge (t: its thickness at the crown, units); a long one
 * over a cut through a hill is a tunnel (h: the arch's height over the floor, units). The terrain's mesh isn't
 * touched: the passage is the ground's own (a ravine, a valley).
 * An edits line: r <half width> [m<material>] [t<thickness>] [h<clearance>] [k<crown>] x z x z ... */
#define ROOF_MAX 64
#define ROOF_MAXP 32
typedef struct { int n; float x[ROOF_MAXP], z[ROOF_MAXP]; float half, thick, clear, crown; int mat; } roof_t;
static roof_t roofs[ROOF_MAX];
static int nroof;
static void roof_parse(const char *ln) {
    roof_t *Rf;
    int used;
    double v[2];
    if (nroof >= ROOF_MAX) return;
    Rf = &roofs[nroof];
    memset(Rf, 0, sizeof *Rf);
    if (sscanf(ln, "%f%n", &Rf->half, &used) != 1) return;
    ln += used;
    Rf->mat = 14; Rf->thick = 0; Rf->clear = 0; Rf->crown = 0;
    for (;;) {
        while (*ln == ' ' || *ln == '\t') ln++;
        if (*ln == 'm' && sscanf(ln + 1, "%d%n", &Rf->mat, &used) == 1) { ln += 1 + used; continue; }
        if (*ln == 't' && sscanf(ln + 1, "%f%n", &Rf->thick, &used) == 1) { ln += 1 + used; continue; }
        if (*ln == 'h' && sscanf(ln + 1, "%f%n", &Rf->clear, &used) == 1) { ln += 1 + used; continue; }
        if (*ln == 'k' && sscanf(ln + 1, "%f%n", &Rf->crown, &used) == 1) { ln += 1 + used; continue; }
        break;
    }
    if (Rf->mat < 1 || Rf->mat > 15) Rf->mat = 14;
    if (Rf->half < 0.5) Rf->half = 0.5;
    if (Rf->half > 12) Rf->half = 12;
    if (Rf->thick <= 0 && Rf->clear <= 0) Rf->thick = 6;
    while (Rf->n < ROOF_MAXP && sscanf(ln, "%lf %lf%n", &v[0], &v[1], &used) == 2) { Rf->x[Rf->n] = (float)v[0]; Rf->z[Rf->n] = (float)v[1]; Rf->n++; ln += used; }
    if (Rf->n >= 2) nroof++;
}
/* ---- the stars' catalogue and the constellations (John, 2026-11-11: "a sky of constellations that changed
 * depending on your position on the globe"; invented, clearly different skies north and south, made in the
 * editor) ----
 * A star: its right ascension and declination on the celestial sphere (1024ths of a turn), its brightness 1-3.
 * A constellation: a name and lines between stars (by their numbers). The game draws the stars; the lines and
 * names are the editor's, and a viewing game's later.
 * The edits: `* ra dec level` a star (in order: their numbers), `K name a-b a-b ...` a constellation (the name
 * with _ for its spaces). With no star in the edits the sky is the 400 scattered as before (stars_scatter).
 * -skylat K: the stars' answer to the observer's latitude (1: true: at 60 degrees north the pole star stands 60
 * up and the southern cap, 30 degrees round its pole, never rises; -1: as -skyk, the old rule: 1/32 in the
 * emulator, two degrees over the whole world). The travel east and west stays -skyk's */
#define NSTARS 512
static double star_ra[NSTARS], star_dec[NSTARS];
static int star_lv[NSTARS], nstar, stars_made, sky_authored;   /* stars_made: the catalogue is there; sky_authored: from the edits or the editor (saved) */
#define SKY_MAXC 64
#define SKY_MAXL 48
typedef struct { char name[24]; int n; uint16_t a[SKY_MAXL], b[SKY_MAXL]; } skycon_t;
static skycon_t skycons[SKY_MAXC];
static int nskycon;
static double opt_skylat = -1, sky_phi_force = 1e9;      /* sky_phi_force: the stars seen from this latitude (1024ths, + south; the editor's preview), 1e9 the camera's */
static int sky_star;                                     /* (sky_dir: a star's, not the sun's or the moon's) */
static void star_parse(const char *ln) {
    double ra, dec;
    int lv;
    if (nstar >= NSTARS || sscanf(ln, "%lf %lf %d", &ra, &dec, &lv) != 3) return;
    if (!sky_authored) { nstar = 0; nskycon = 0; }       /* (the first: the edits' sky, not the scattered one) */
    star_ra[nstar] = ra; star_dec[nstar] = dec < -256 ? -256 : dec > 256 ? 256 : dec; star_lv[nstar] = lv < 1 ? 1 : lv > 3 ? 3 : lv;
    nstar++; stars_made = 1; sky_authored = 1;
}
static void skycon_parse(const char *ln) {
    skycon_t *K;
    int used, a, b;
    if (nskycon >= SKY_MAXC) return;
    K = &skycons[nskycon];
    memset(K, 0, sizeof *K);
    if (sscanf(ln, "%23s%n", K->name, &used) != 1) return;
    ln += used;
    { char *q; for (q = K->name; *q; q++) if (*q == '_') *q = ' '; }
    while (K->n < SKY_MAXL && sscanf(ln, "%d-%d%n", &a, &b, &used) == 2) { if (a >= 0 && b >= 0 && a < NSTARS && b < NSTARS && a != b) { K->a[K->n] = (uint16_t)a; K->b[K->n] = (uint16_t)b; K->n++; } ln += used; }
    nskycon++;
}

/* ---- boundaries: where a walker may not go (John, 2026-11-11: "better collision boundaries ... it is not clean
 * bounded areas"; invisible) ----
 * The pass map's WALK was by each 2 x 2-cell block's slope: a ragged edge a little way up every hill. A boundary
 * is a line on the map (as a cliff's, with no height and nothing drawn): a walker doesn't cross it, either way,
 * and slides along it. With any boundary in the world the lines are the rule: the pass map's WALK is then dry
 * ground alone (w3d.c). An edits line: b x z x z ... (BOUND_MAXP points at most; a longer line is several, end to
 * end; a loop ends on its first point) */
#define BOUND_MAXP 128
typedef struct { int n, oneway; float x[BOUND_MAXP], z[BOUND_MAXP]; } bound_t;   /* oneway: crossed from its left to its right only (b o x z ...): a ledge to drop off */
static bound_t *bounds;
static int nbound, cbound, bound_stale = 1;              /* (bound_stale: the index (w3d.c) to be made again) */
static bound_t *bound_new(void) {
    if (nbound == cbound) { cbound = cbound ? cbound * 2 : 256; bounds = realloc(bounds, sizeof *bounds * cbound); }
    memset(&bounds[nbound], 0, sizeof *bounds);
    bound_stale = 1;
    return &bounds[nbound++];
}
static void bound_parse(const char *ln) {
    bound_t *B;
    double v[2];
    int used, wk = 0, oneway = 0, rid = -1, rdis = 0;
    for (;;) {                                          /* the tokens before the points: w<kind> i<id> d o */
        while (*ln == ' ' || *ln == '\t') ln++;
        if (*ln == 'w' && ln[1] >= '0' && ln[1] <= '9') { wk = atoi(ln + 1); while (*ln && *ln != ' ' && *ln != '\t') ln++; }
        else if (*ln == 'i' && ln[1] >= '0' && ln[1] <= '9') { rid = atoi(ln + 1); while (*ln && *ln != ' ' && *ln != '\t') ln++; }
        else if (*ln == 'd' && (ln[1] == ' ' || ln[1] == '\t' || ln[1] == '\0')) { rdis = 1; ln++; }
        else if (*ln == 'o' && (ln[1] == ' ' || ln[1] == '\t' || ln[1] == '\0')) { oneway = 1; ln++; }
        else break;
    }
    if (wk) return;                                    /* a weather boundary (b w<kind>): the 65816 holds those now */
    B = bound_new();
    B->oneway = oneway;
    while (B->n < BOUND_MAXP && sscanf(ln, "%lf %lf%n", &v[0], &v[1], &used) == 2) { B->x[B->n] = (float)v[0]; B->z[B->n] = (float)v[1]; B->n++; ln += used; }
    if (B->n < 2) nbound--;
}
static const char *opt_cliffadd;                         /* -cliff "0 x z x z ...": a cliff (testing) */
static double opt_cliffraise, opt_cliffw;                /* -cliffraise D W: its left side's cells raised (testing) */
static uint8_t *iwat;                                    /* inland water (see sandify) */
static int iw_at(int x, int z) { return iwat && CELL(iwat, x, z); }
static void patch_parse(const char *ln);
static void patch_apply_pending(void);

static void matedit_load(void) {
    FILE *f;
    char ln[4096];
    int x, z, m, pass;
    matedit_n = 0;
    if (!opt_matedit || !(f = fopen(opt_matedit, "r"))) return;
    for (pass = 0; pass < 3; pass++) {                   /* the heights, their cells' light, then the materials */
        rewind(f);
        while (fgets(ln, sizeof ln, f)) {
            if (ln[0] == '#') continue;
            if (ln[0] == 'c') { if (pass == 0) cliff_parse(ln + 1); continue; }   /* a cliff line */
            if (ln[0] == 'r') { if (pass == 0) roof_parse(ln + 1); continue; }    /* a roof: a land bridge, a tunnel */
            if (ln[0] == 'p') { if (pass == 0) patch_parse(ln + 1); continue; }   /* a patch: p<id> x z height, off until patch_set */
            if (ln[0] == 'b') { if (pass == 0) bound_parse(ln + 1); continue; }   /* a boundary */
            if (ln[0] == '*') { if (pass == 0) star_parse(ln + 1); continue; }    /* a star */
            if (ln[0] == 'K') { if (pass == 0) skycon_parse(ln + 1); continue; }  /* a constellation */
            if (ln[0] == 'h') {
                if (pass == 2 || sscanf(ln + 1, "%d %d %d", &x, &z, &m) != 3) continue;
                if (pass == 0) { height_set(x, z, m); matedit_n++; }
                else { int i, j; for (j = -1; j <= 1; j++) for (i = -1; i <= 1; i++) cell_rebake(x + i, z + j, 0); }
            } else if (ln[0] == 't') {
                int k;
                if (pass == 2 && sscanf(ln + 1, "%d %d %d %d", &x, &z, &k, &m) == 4 && k >= 0 && k < 4 && m >= 0 && m < 16) {
                    CELL(tov, x, z) = (uint16_t)((CELL(tov, x, z) & ~(15 << (4 * k))) | m << (4 * k)); matedit_n++;
                }
            } else if (ln[0] == 'w') {                  /* inland water */
                if (pass == 2 && sscanf(ln + 1, "%d %d", &x, &z) == 2) { if (!iwat) iwat = calloc((size_t)GN * GN, 1); CELL(iwat, x, z) = 1; }
            } else if (ln[0] == 'd') {
                if (pass == 2 && sscanf(ln + 1, "%d %d %d", &x, &z, &m) == 3) CELL(tdg, x, z) = (uint8_t)(m ? 2 : 1);
            } else if (pass == 2 && sscanf(ln, "%d %d %d", &x, &z, &m) == 3 && m >= 0 && m < 16) { CELL(mat, x, z) = (uint8_t)m; matedit_n++; }
        }
    }
    fclose(f);
}
static void lod_maps(void) {
    int r, x, z, i, j;
    for (z = rg_z0; z < rg_z1; z++)
        for (x = rg_x0; x < rg_x1; x++) { CELL(matL[0], x, z) = CELL(mat, x, z); CELL(shdL[0], x, z) = CELL(shd, x, z); }
    for (r = 1; r < NLV; r++) {
        int sz = 1 << r;
        for (z = rg_z0; z < rg_z1; z++)
            for (x = rg_x0; x < rg_x1; x++) {
                int cnt[16] = { 0 }, best = CELL(mat, x, z), sum = 0;
                if (!opt_lodmat) { CELL(matL[r], x, z) = CELL(mat, x, z); CELL(shdL[r], x, z) = CELL(shd, x, z); continue; }
                for (j = -sz / 2; j < sz - sz / 2; j++)
                    for (i = -sz / 2; i < sz - sz / 2; i++) { cnt[CELL(mat, x + i, z + j)]++; sum += CELL(shd, x + i, z + j); }
                for (i = 0; i < 16; i++) if (cnt[i] > cnt[best]) best = i;   /* ties: the vertex's own, then the lower */
                CELL(matL[r], x, z) = (uint8_t)best;
                CELL(shdL[r], x, z) = (uint8_t)((sum + sz * sz / 2) / (sz * sz));
            }
        /* per s x s quad (cells x..x+s-1): the commonest material, the next,
         * and the next's share in 16ths, packed m | m2 << 4 | f << 8. A
         * coarse triangle dithers the two, so on average it shows what the
         * fine cells under it show and a ring stepping over it changes the
         * texture, not the colour. Baked: a table, nothing to compute. */
        for (z = rg_z0 & ~(sz - 1); z < rg_z1; z += sz)
            for (x = rg_x0 & ~(sz - 1); x < rg_x1; x += sz) {
                int cnt[16] = { 0 }, m1 = -1, m2 = -1, f, sum;
                for (j = 0; j < sz; j++)
                    for (i = 0; i < sz; i++) cnt[CELL(mat, x + i, z + j)]++;
                for (i = 0; i < 16; i++) if (cnt[i] && (m1 < 0 || cnt[i] > cnt[m1])) m1 = i;
                for (i = 0; i < 16; i++) if (cnt[i] && i != m1 && (m2 < 0 || cnt[i] > cnt[m2])) m2 = i;
                if (m2 < 0) m2 = m1;
                f = (cnt[m2] * 16 + sz * sz / 2) / (sz * sz);
                if (m2 == m1) f = 0;
                CELL(qmix[r], x, z) = (uint16_t)(m1 | m2 << 4 | f << 8);
                for (sum = 0, j = 0; j < sz; j++)
                    for (i = 0; i < sz; i++) sum += CELL(shd, x + i, z + j);
                CELL(qshd[r], x, z) = (uint8_t)((sum + sz * sz / 2) / (sz * sz));
            }
    }
}

/* a triangle's material and light from its three vertices at level r: the
 * material two of them share, else the first's; the light their mean
 * (x 171 >> 9, a divide by 3 the RTL can do). -notri: the old way, the
 * cell under the centroid, passed in (cx, cz). */
/* ---- shadows: a sweep along the sun ----
 * Lines of the grid are walked away from the sun, one cell of the major
 * axis a step (the minor axis moving by the fraction the sun's heading
 * needs, its height read between two vertices). A running shadow line
 * falls by the sun's slope each step and is pushed up by every height
 * passed; a vertex under it is in shadow, by how far under (soft over
 * opt_soft height units), 0..16. The world wraps, so each line walks a
 * lap first to pick up what casts across the seam, then records the
 * second. Two laps of 256 steps for 256 lines: ~131k steps, each a lerp,
 * a subtract, a max and a compare, so ~1.4 ms at a step a clock; the sun
 * moves slowly, so the core can spread it over frames. One sun for the
 * window (the camera's). Each level averages it over its s x s cells, as
 * the light, so a ring stepping doesn't pop it. */
static uint8_t shad[GN * GN], shL[NLV][GN * GN];
static int opt_shadow = 1, opt_soft = 8, opt_shadowbreak = 0;

/* the sun at the camera, its hour angle in 1024ths with the fraction (the camera's own longitude,
 * not rounded to the 2-cell step a vertex uses: rounded, the exposure, the palette and the shadows
 * all jumped a step every 2 cells the camera moved, -dither2 showing it as whole areas flipping;
 * the core: the sine table interpolated) */
/* -sunk K: the sun answers travel east at K of the true rate, as if the world were C / K round for the
   sun alone (the stars have their own, -skyk); every hour from longitude goes through sun_c() */
static double opt_sunk = 1.0;
static double sun_c(void) { return opt_worldc / opt_sunk; }
static double cam_hour(i64 cam_x) { return sun_tod + sun_frac / 64.0 + cam_x * 4.0 / sun_c(); }   /* (2048: cam_x / 512) */
/* -globe: latitude (option 1: world z runs pole to pole, 1,024 cells, half the 2,048-cell way round;
 * it doesn't wrap: the poles' ice is the edge). Latitude = (z - opt_zeq) / 2 1024ths of a turn, so
 * 2 cells a 1024th, clamped at the poles. The sun at hour angle H, latitude phi, declination delta
 * (opt_tilt, the season), as east, up and -north (+z is south): up = sin phi sin delta + cos phi cos delta
 * cos H, east = -cos delta sin H, north = cos phi sin delta - sin phi cos delta cos H. At the equator
 * it is the flat world's sun exactly. */
static int opt_globe = 1, opt_zeq = 128, opt_globebreak = 0;   /* -noglobe: the flat world's sun */
static i64 cam_zq = 128 * 256;                           /* the camera's z (Q8), for the camera's sun */
/* -flatmap L: the flat map that wraps both ways (FF8's kind): no poles; the map is C x C/2 and z wraps
   too. Latitude is a gentle band by z, a sine over the map's height reaching L degrees: the equator at
   zeq and at zeq + C/4, the coldest south a quarter of the map below zeq, the coldest north a quarter
   above. Nobody stands on a pole, so the band need only be smooth and wrap. 0: the globe's. */
static double opt_flatmap = 0;
static double lat_raw(double zcells) {                   /* latitude, 1024ths of a turn, + south (unclamped) */
    if (opt_flatmap > 0)
        return opt_flatmap * 1024.0 / 360 * sin((zcells - opt_zeq) * 2 * M_PI / (BIGWORLD ? GN : opt_worldc / 2.0)) * (opt_globebreak ? -1 : 1);   /* (a whole world: over its own z, which wraps with it) */
    return (zcells - opt_zeq) * 1024.0 / opt_worldc * (opt_globebreak ? -1 : 1);
}
static void sun_at(double hour, double zcells, double *sv) {
    double phi = opt_globe ? lat_raw(zcells) : 0, a = hour * 2 * M_PI / 1024, d = opt_tilt * 2 * M_PI / 1024;
    double up, east, north;
    if (phi > 256) phi = 256;
    if (phi < -256) phi = -256;
    phi = -phi * 2 * M_PI / 1024;                        /* +z is south: z above the equator's is south latitude */
    up = sin(phi) * sin(d) + cos(phi) * cos(d) * cos(a);
    east = -cos(d) * sin(a);
    north = cos(phi) * sin(d) - sin(phi) * cos(d) * cos(a);
    sv[0] = east; sv[1] = up; sv[2] = -north;
}
static void sun_cam(i64 cam_x, i64 *sx, i64 *sy, i64 *sz) {   /* Q14 */
    double a = cam_hour(cam_x) * 2 * M_PI / 1024, t = opt_tilt * 2 * M_PI / 1024;
    if (opt_globe) {
        double sv[3];
        sun_at(cam_hour(cam_x), cam_zq / 256.0, sv);
        *sx = (i64)lrint(sv[0] * 16384); *sy = (i64)lrint(sv[1] * 16384); *sz = (i64)lrint(sv[2] * 16384);
        return;
    }
    *sx = (i64)lrint(-sin(a) * cos(t) * 16384); *sy = (i64)lrint(cos(a) * cos(t) * 16384); *sz = (i64)lrint(-sin(t) * 16384);
}

static void shadow_sweep(i64 cam_x) {
    int l, i, r, x, z;
    i64 sx, sy, sz;
    sun_cam(cam_x, &sx, &sy, &sz);
    memset(shad, 0, sizeof shad);
    if (sy <= 0) memset(shad, 16, sizeof shad);          /* the sun is down: all of it */
    else {
        int alongx = (sx < 0 ? -sx : sx) >= (sz < 0 ? -sz : sz);
        i64 maj = alongx ? sx : sz, mnr = alongx ? sz : sx, am = maj < 0 ? -maj : maj;
        int dir = maj > 0 ? -1 : 1;                      /* away from the sun */
        i64 k16 = -mnr * 65536 / am;                     /* the minor axis a step, Q16 */
        i64 drop8 = (sy * 256 * 256 / (am * HS)) << opt_shadowbreak;   /* the shadow line's fall a step, height x 256 */
        if (BIGWORLD) {
            /* a whole world: only a window round the camera (SW_W cells each way, past the outer ring's 128),
               each line marched in from 256 cells upstream (as the window's own lead-in); a line is named by
               its minor coordinate at the window's middle, so the lines' drift across it is covered */
            const int SW_W = 160, LEAD = 256;
            int ac = (int)((alongx ? cam_x : cam_zq) >> 8), mc = (int)((alongx ? cam_zq : cam_x) >> 8);
            int ic = LEAD + SW_W, a0 = ac - dir * ic;
            for (l = mc - 2 * SW_W; l <= mc + 2 * SW_W; l++) {
                i64 S8 = -(1 << 30);
                for (i = 0; i <= ic + SW_W; i++) {
                    int a = a0 + dir * i;
                    i64 m16 = (i64)l * 65536 + (i64)(i - ic) * k16;
                    int m0 = (int)(m16 >> 16), f = (int)(m16 & 0xFFFF), mv = (int)((m16 + 32768) >> 16);
                    int h0 = alongx ? CELL(hgt, a, m0) : CELL(hgt, m0, a), h1 = alongx ? CELL(hgt, a, m0 + 1) : CELL(hgt, m0 + 1, a);
                    int hv = alongx ? CELL(hgt, a, mv) : CELL(hgt, mv, a);
                    i64 h8 = ((i64)h0 * (65536 - f) + (i64)h1 * f) >> 8;
                    S8 -= drop8;
                    if (i >= LEAD && mv >= mc - SW_W && mv <= mc + SW_W) {
                        i64 under = S8 - (i64)hv * 256;
                        int amt = under <= 0 ? 0 : under >= (i64)opt_soft * 256 ? 16 : (int)(under * 16 / ((i64)opt_soft * 256));
                        if (alongx) CELL(shad, a, mv) = (uint8_t)amt; else CELL(shad, mv, a) = (uint8_t)amt;
                    }
                    if (h8 > S8) S8 = h8;
                }
            }
        } else
        for (l = 0; l < GN; l++) {
            i64 S8 = -(1 << 30);
            for (i = 0; i < 2 * GN; i++) {
                int a = (dir * i) & (GN - 1);
                i64 m16 = (i64)l * 65536 + i * k16;
                int m0 = (int)(m16 >> 16), f = (int)(m16 & 0xFFFF), mv = (int)((m16 + 32768) >> 16);
                int h0 = alongx ? CELL(hgt, a, m0) : CELL(hgt, m0, a), h1 = alongx ? CELL(hgt, a, m0 + 1) : CELL(hgt, m0 + 1, a);
                int hv = alongx ? CELL(hgt, a, mv) : CELL(hgt, mv, a);
                i64 h8 = ((i64)h0 * (65536 - f) + (i64)h1 * f) >> 8;
                S8 -= drop8;
                if (i >= GN) {
                    i64 under = S8 - (i64)hv * 256;
                    int amt = under <= 0 ? 0 : under >= (i64)opt_soft * 256 ? 16 : (int)(under * 16 / ((i64)opt_soft * 256));
                    if (alongx) CELL(shad, a, mv) = (uint8_t)amt; else CELL(shad, mv, a) = (uint8_t)amt;
                }
                if (h8 > S8) S8 = h8;
            }
        }
    }
    memcpy(shL[0], shad, sizeof shad);
    for (r = 1; r < NLV; r++) {
        int sz2 = 1 << r, j, ii;
        int zlo = 0, zhi = GN, xlo = 0, xhi = GN;           /* a whole world: the window only */
        if (BIGWORLD) { zlo = (int)(cam_zq >> 8) - 272; zhi = zlo + 545; xlo = (int)(cam_x >> 8) - 272; xhi = xlo + 545; }
        for (z = zlo; z < zhi; z++)
            for (x = xlo; x < xhi; x++) {
                int sum = 0;
                for (j = -sz2 / 2; j < sz2 - sz2 / 2; j++)
                    for (ii = -sz2 / 2; ii < sz2 - sz2 / 2; ii++) sum += CELL(shad, x + ii, z + j);
                CELL(shL[r], x, z) = (uint8_t)((sum + sz2 * sz2 / 2) / (sz2 * sz2));
            }
    }
}

/* ---- clouds (-clouds) ----
 * One cover map (0..255, wrapping, its own noise) drives all of it: puffs
 * where it's high, a thin mist sheet high up where it's moderate (fog in
 * the sky, thicker toward the horizon), and the clouds' shadows on the
 * ground, offset along the sun from the puffs' height. The wind moves the
 * map (wind_x, wind_z: Q8 cells). Baked, as the terrain is. */
static uint8_t cov[GN * GN];
static int opt_clouds = 0, opt_wind = 40, opt_mist = 1, opt_mists = 16, opt_mistmin = 640;   /* opt_mistmin: a mist triangle kept with a corner's opacity over it (John's walking views: none of the sheet's triangles under 640 drew a pixel; 2026-11-11) */   /* opt_mists: the mist sheet's triangles, cells (-mists N, a power of 2) */
/* (opt_wind: Q8 cells a frame along x, and half along z) */
static int opt_fpitch = 56;                               /* fly: the camera's pitch (1024ths, down +) */
static i64 wind_x, wind_z;
/* the clouds' heights and reach (John, 2026-11-10: "could the clouds be moved higher? Also could they appear
   farther away so they don't look like they suddenly inflate into existence?"): the puffs at 44 cells, over
   -tall's peaks (~40 cells; they were at ~31, among them), the mist at 52 (was ~40); drawn to opt_cloudr cells
   (186: the world's fall now starts at 192; it was 106, clear of the old fall at 112), thinning from 66 cells
   before that (was 26). -cloudy C (the puffs' height, cells; the mist 8 over), -cloudr R */
static double opt_cloudy = 44, opt_cloudr = 186, opt_cloudfade = 66;
#define CLOUD_Y   ((int)lrint(opt_cloudy * 256 / HS))  /* the puffs' centres, height units */
#define MIST_Y    ((int)lrint((opt_cloudy + 8) * 256 / HS))   /* the mist sheet */
#define CSHADE_MAX 13                   /* a cloud's shadow takes up to 13/16 of the sun */

static void cloud_map(void) {
    int x, z, seed = opt_seed;
    opt_seed = seed * 31 + 7;                            /* not the terrain's noise */
    for (z = 0; z < GN; z++)
        for (x = 0; x < GN; x++) {
            double v = 0.6 * vnoise(x / 32.0, z / 32.0, GN / 32) + 0.3 * vnoise(x / 16.0, z / 16.0, GN / 16)
                     + 0.1 * vnoise(x / 8.0, z / 8.0, GN / 8);
            int c = (int)((v - 0.42) * 2.4 * 255);
            CELL(cov, x, z) = (uint8_t)(c < 0 ? 0 : c > 255 ? 255 : c);
        }
    opt_seed = seed;
}

/* the cover over world cell (x, z) now, the wind's drift taken off */
static int cover_at(i64 xq, i64 zq) {   /* Q8 cells */
    return CELL(cov, (int)((xq - wind_x) >> 8), (int)((zq - wind_z) >> 8));
}

/* the clouds' shadow on a ground vertex, 0..CSHADE_MAX of 16: the cover where the
 * sun's ray from it meets the puffs' height (sx, sy, sz the sun, Q14) */
static int cloud_shade(int x, int z, int h, i64 sx, i64 sy, i64 sz) {
    i64 up, ox, oz;
    int cv;
    if (!opt_clouds || sy < 1000) return 0;
    up = (i64)(CLOUD_Y - h) * HS;                        /* Q8 cells up to the cloud layer */
    if (up < 0) return 0;
    ox = up * sx / sy; oz = up * sz / sy;
    cv = cover_at((i64)x * 256 + ox, (i64)z * 256 + oz);
    cv = cv < 100 ? 0 : (cv - 100) * CSHADE_MAX / 50;     /* from just under where the puffs start (110), full by 150 */
    return cv > CSHADE_MAX ? CSHADE_MAX : cv;
}

/* ---- point lights (the snapshot's, from the world engine: w3d.c) ----
 * Each adds (1 - d^2/r^2) x level to a vertex's light (terrain and models),
 * d in 3D; none in range adds nothing, so a world without lights renders
 * byte for byte as before. The core would list the lights touching each
 * terrain block at the block test, so a vertex looks at those only. */
typedef struct { i64 x, z, h8; int radius, level, on; } plight_t;   /* x, z Q8 cells; h8 height x 256 */
static plight_t lsnap[8];
static int nlsnap;
static int plight(i64 xq, i64 zq, i64 h8) {
    int i, sum = 0;
    for (i = 0; i < nlsnap; i++) {
        const plight_t *L = &lsnap[i];
        double dx, dz, dy, d2, r2;
        if (!L->on || !L->radius) continue;
        dx = (xq - L->x) / 256.0; dz = (zq - L->z) / 256.0; dy = (h8 - L->h8) * HS / 65536.0;
        d2 = dx * dx + dy * dy + dz * dz; r2 = (double)L->radius * L->radius;
        if (d2 < r2) sum += (int)(L->level * (1.0 - d2 / r2));
    }
    return sum;
}
#define PLV(x, z) (nlsnap ? plight((i64)(x) * 256, (i64)(z) * 256, (i64)CELL(hgt, x, z) * 256) : 0)

/* a vertex's light in the sun, 16ths of a level (0..48): kind 0 the
 * ground (its slope over its level's step, 2s cells), 1 flat ground (the
 * coast's sand), 2 the sea (flat, darker) */
static int vlight(int r, int x, int z, int kind) {
    int s = 1 << r, H = (sun_tod + (x >> 1)) & 1023, hf = sun_frac;   /* x >> 1: 1024 a turn of a 2,048-cell world */
    i64 ct = SIN[(opt_tilt + 256) & 1023], st = SIN[opt_tilt & 1023], sx, sy, sz;
    if (sun_c() != 2048) {                               /* another size: the longitude's share of a turn, in 64ths of a 1024th */
        i64 t64 = (i64)sun_tod * 64 + sun_frac + (i64)floor(x * 65536.0 / sun_c());
        H = (int)((t64 >> 6) & 1023); hf = (int)(t64 & 63);
    }
    sx = -(((i64)sinq(H, hf) * ct) >> 14); sy = ((i64)sinq(H + 256, hf) * ct) >> 14; sz = -st;
    if (opt_globe) {                                     /* the sun at this vertex's latitude too */
        double sv[3];
        sun_at(sun_tod + sun_frac / 64.0 + (sun_c() == 2048 ? (x >> 1) : x * 1024.0 / sun_c()), z, sv);
        sx = (i64)lrint(sv[0] * 16384); sy = (i64)lrint(sv[1] * 16384); sz = (i64)lrint(sv[2] * 16384);
    }
    i64 gx = 0, gz = 0, g2, dot, b;
    if (opt_fixedlight) {                                /* the baked light's direction, Q14 (sun_q14's, without a sun) */
        double fv[3];
        sun_q14(0, fv);
        sx = (i64)lrint(fv[0] * 16384); sy = (i64)lrint(fv[1] * 16384); sz = (i64)lrint(fv[2] * 16384);
    }
    if (kind == 0 && CELL(hraw, x, z) >= SEA) {          /* Q8 cells a cell: dh x HS / 256 / 2s x 256 */
        gx = ((i64)(CELL(hgt, x + s, z) - CELL(hgt, x - s, z)) * (HS / 2)) >> r;
        gz = ((i64)(CELL(hgt, x, z + s) - CELL(hgt, x, z - s)) * (HS / 2)) >> r;
    }
    g2 = (gx * gx + gz * gz) >> 12;                      /* Q4 */
    dot = -gx * sx + 256 * sy - gz * sz;                 /* Q22 */
    b = (dot * NRM[g2 > 1023 ? 1023 : g2]) >> 22;        /* Q14, the cosine */
    if (b < 0) b = 0;
    b = (b * sun_gain) >> 8;                             /* exposure: a low sun lights as much, the palette dims */
    if (b > 18000) b = 18000;
    if (opt_shadow) b = (b * (16 - CELL(shL[r], x, z))) >> 4;   /* the shadow takes the sun, not the moonlight */
    if (opt_clouds && !opt_fixedlight) b = (b * (16 - cloud_shade(x, z, CELL(hgt, x, z), sx, sy, sz))) >> 4;
    return AMB + (int)((b * (kind == 2 ? 29 : 40)) >> 14) + PLV(x, z);
}

/* this frame's palette from the sun's height where the camera is: e, the
 * sine of its elevation (Q14), makes the daylight d (0 at e = -0.1, full by
 * e = +0.39) and a sunset warmth w peaking at e = +0.1. Materials go from
 * night's (a third of the day's, a little blue) to the day's, warmed at
 * sunset; the town (14) lights its windows at night; the light layer dims
 * and turns blue at night, orange at sunset; the sky goes navy, orange,
 * blue. 256 B of CGRAM a frame, sent with the frame. */
static int clamp31(int v) { return v < 0 ? 0 : v > 31 ? 31 : v; }
/* -sky: colour SUNC is the sun's (11, dark rock's slot, merged into dark forest; -nomerge: 13, the
 * road's, the town's walls going to sand): warm white by day, deep orange at sunset (w, the warmth),
 * so the disc stays bright whatever the palette does to the ground (the snow it first used went grey
 * at dusk). The stars and the BG1 moon use it too; BG2's sun takes its colours from it. */
static int opt_sky, sky_cam_ok;
static void sun_colour(int w) {
    static const uint8_t DAY[3] = { 31, 30, 24 }, SET[3] = { 31, 15, 4 };
    int k;
    if (opt_merge) {                                     /* fixed, day and night: */
        static const uint8_t HOT[3] = { 31, 22, 6 }, LAVA[3] = { 22, 6, 2 }, STAR[3] = { 24, 24, 27 };
        memcpy(PAL1[SUNC], HOT, 3);                      /* 11: the sun's and lava's glow */
        memcpy(PAL1[13], LAVA, 3);                       /* 13: lava's body (the road's, merged into dirt) */
        memcpy(PAL1[14], STAR, 3);                       /* 14: the stars and the BG1 moon (the town's red: towns are sprites) */
        return;
    }
    if (!opt_sky) return;
    for (k = 0; k < 3; k++) PAL1[SUNC][k] = (uint8_t)((DAY[k] * (256 - w) + SET[k] * w) >> 8);
}
static void set_palette(i64 cam_x) {
    static const uint8_t SKY_N[3] = { 1, 2, 6 }, SKY_S[3] = { 24, 12, 9 }, TOWN_N[3] = { 24, 18, 6 };
    int e, d, w, i, k;
    if (!opt_sun && !cmd_sun_on) {
        memcpy(PAL1, PAL1_DAY, sizeof PAL1_DAY); memcpy(ADD3, ADD3_DAY, sizeof ADD3);
        obj_palette(256, 0);
        day_k = 256; haze_k = opt_haze; sun_warm = 0;
        sun_colour(0);
        return;
    }
    {
        i64 sx0, sy0, sz0;
        sun_cam(cam_x, &sx0, &sy0, &sz0);
        e = cmd_sun_on ? (int)lrint(cmd_sun[1] * 16384) : (int)sy0;   /* the commanded sun's elevation, Q14 as sun_cam's */
    }
    d = (e + 1638) * 256 / 8000; d = d < 0 ? 0 : d > 256 ? 256 : d;
    w = 256 - abs(e - 1638) * 256 / 4000; w = w < 0 ? 0 : w;
    day_k = d;
    sun_warm = w;
    /* exposure: 0.55 / sin(elevation), 1x to 4x (Q8); off: 1x */
    sun_gain = !opt_expose || opt_fixedlight || e >= 9011 ? 256 : e <= 2253 ? 1024 : (int)((i64)9011 * 256 / e);
    if (sun_gain > opt_expmax) sun_gain = opt_expmax;   /* -expmax G: the exposure's cap (Q8; 1024 = 4x) */
    haze_k = opt_haze * (32 + d * 224 / 256) / 256;
    for (i = 1; i < 16; i++)
        for (k = 0; k < 3; k++) {
            int day = PAL1_DAY[i][k], night = day * 85 / 256 + (k == 2), v;
            if (i == 14) night = TOWN_N[k];
            if (i == 15) { v = (SKY_N[k] * (256 - d) + PAL1_DAY[15][k] * d) >> 8; v = (v * (256 - w) + SKY_S[k] * w) >> 8; }
            else {
                v = (night * (256 - d) + day * d) >> 8;
                v += k == 0 ? (w * 3) >> 8 : k == 2 ? -((w * 2) >> 8) : 0;
            }
            PAL1[i][k] = (uint8_t)clamp31(v);
        }
    for (i = 0; i < 4; i++)
        for (k = 0; k < 3; k++) {
            int day = ADD3_DAY[i][k], night = day * (k == 2 ? 140 : k == 1 ? 90 : 70) / 256, v;
            v = (night * (256 - d) + day * d) >> 8;
            v = k == 0 ? v + ((w * (v + 2)) >> 9) : k == 2 ? v - ((w * v) >> 9) : v;
            ADD3[i][k] = (uint8_t)clamp31(v);
        }
    sun_colour(w);                                       /* (held at its deepest orange while the disc is in view: sky_bodies) */
    obj_palette(d, w);
}

static void tri_ml(int r, int ax, int az, int bx, int bz, int qx, int qz, int cx, int cz, int *m, int *l) {
    int ma = CELL(matL[r], ax, az), mb = CELL(matL[r], bx, bz), mq = CELL(matL[r], qx, qz);
    if (!opt_tri) { *m = CELL(mat, cx, cz); *l = CELL(shd, cx, cz); return; }
    *m = (ma == mb || ma == mq) ? ma : (mb == mq ? mb : ma);
    if (opt_volcano && opt_merge && (*m == 11 || *m == 13)) { *l = 0; return; }   /* lava: no light */
    if (opt_flatground && *m > 2 && !FG_DULL(*m)) {     /* -flatground: the land's one light (the sea keeps its own) */
        *l = opt_flatlevel + ((PLV(ax, az) + PLV(bx, bz) + PLV(qx, qz)) * 171 >> 9);
        return;
    }
    if (opt_sun) {
        int k = *m <= 2 ? 2 : 0;                         /* the open sea: flat */
        *l = ((vlight(r, ax, az, k) + vlight(r, bx, bz, k) + vlight(r, qx, qz, k)) * 171) >> 9;
    } else
        *l = ((CELL(shdL[r], ax, az) + PLV(ax, az) + CELL(shdL[r], bx, bz) + PLV(bx, bz) + CELL(shdL[r], qx, qz) + PLV(qx, qz)) * 171) >> 9;
    if (opt_flatground && *m > 2) *l = FG_DULLED(*l);   /* rock and snow: their shading, dulled */
}

static i64 recip30(i64 z) {
    int k = 0;
    i64 m = z, t;
    while (m >= 1024) { m >>= 1; k++; }
    while (m < 512)   { m <<= 1; k--; }
    t = RTAB[m - 512];
    return (10 - k) >= 0 ? (t << (10 - k)) : (t >> (k - 10));
}

typedef struct { i64 cx, cy, cz; i64 x, y; int iz; int al, mw, lt; i64 wx, wz, wh; int wdx, wdz, wdh, wa, wb; } vtx;   /* (wx, wz, wh: where transform_q was given it, for the pack's baked pieces) */   /* camera space, then Q4 screen; al: opacity x 256 (4096 solid) */
typedef struct {
    i64 x[3], y[3];                     /* Q4 screen */
    int iz0;
    i64 a16, b16;                       /* the Z plane, per Q4 unit, Q16 */
    int al0, aplane; i64 al0q, aa16, ab16;   /* the opacity plane (see-through models), as the Z plane */
    int mw0, mwplane; i64 ma16, mb16;   /* -matblend: material B's share, a plane the same way */
    int lt0, gplane; i64 la16, lb16;    /* -gouraud: the light (and haze) per vertex, a plane the same way */
    int px0, py0, px1, py1;             /* pixel bounds */
    uint8_t m, s;                       /* material, light (1/16 levels, 0..48) */
    uint8_t m2, f;                      /* the second material, on f/16 of the pixels (dithered) */
    uint8_t a, pat, terr, shadow;       /* opacity (16 solid, else a/16 of the pixels), its pattern's offset; terrain? a model's shadow? */
    uint8_t fine;                       /* its light keeps the 4 x 4 dither under -dither2 (the near ring's ground) */
    uint8_t sea;                        /* a sea triangle (the coast's flat sea, the open sea): -seabias favours it */
    uint8_t flow, fsp; int8_t fdx, fdy; /* flowing (water, lava): its blend's pattern the streaks, along (fdx, fdy) on the screen, fsp the speed */
} tri;

typedef struct { i64 x, y, z; int yaw, pitch; } camera;
#define ZNEAR   256                     /* one cell: 2^30/z >> 6 fills 16 bits there */
#define GUARD   (16384 * 16)            /* the guard band, Q4 */
#define CX16    (120 * 16)
#define CY16    (96 * 16)

/* The world's curve, k d^2, and past FALL_R0 cells a much steeper fall
 * (-fall K, 0 off): by the ring's edge everything, the highest peak seen
 * from the highest flight, is below the horizon, so the edge stepping as
 * the rings move is never seen; distant mountains rise over the horizon
 * as on a planet. d2 is (cells x 256)^2; one more multiply-add and a
 * clamp a vertex. Monotonic in d2, so the culling's box bounds hold. */
static int opt_fall = 480;   /* (John, 2026-11-09: mountains popped at the 128-cell edge: ring 3 to 256 cells, the fall from 192 over 64 cells, twice the old drop at the edge for twice the distance; -rings3: 112, 1800 as before) */
static int FALL_R0 = 192;   /* -fallr R */
/* A true sphere's curve for a world C cells round: drop = d^2 / 2R cells, R = C / 2 pi. In curve_drop's
   units (d2 in (cells x 256)^2, the drop in 1/256 cells, >> 24) that is k = 65536 pi / C: 8,192 cells
   25, 2,048 cells 101, 1,024 cells 201. The default k 6 is a planet ~34,000 cells round, gentler than
   any world we'd make. -curvc takes k from -worldc. */
#define CURV_K(C)   ((int)lrint(65536.0 * M_PI / (C)))
static int opt_curvc = 0;
static int sky_nofall = 0;                                /* (the clouds as stamps: the curve alone, no fall; they have no edge to hide) */
static i64 curve_drop(i64 d2) {
    i64 t = d2 - (i64)FALL_R0 * FALL_R0 * 65536, drop = (d2 * opt_curv) >> 24;
    if (t > 0 && !sky_nofall) drop += (t * opt_fall) >> 24;
    return drop;
}

/* into camera space: x right, y up, z ahead */
static vtx transform8(const camera *c, int xw, int zw, int h8);
static vtx transform(const camera *c, int xw, int zw, int h) { return transform8(c, xw, zw, h << 8); }
static vtx transform_q(const camera *c, i64 xq, i64 zq, i64 h8);
static vtx transform8(const camera *c, int xw, int zw, int h8) {   /* h8: the height x 256 (a morphed vertex's) */
    return transform_q(c, (i64)xw * 256, (i64)zw * 256, h8);
}
static vtx transform_q(const camera *c, i64 xq, i64 zq, i64 h8) {   /* x, z in Q8 cells (a model's vertex) */
    vtx v;
    i64 dx = xq - c->x, dz = zq - c->z, dy = ((h8 * HS) >> 8) - c->y;
    i64 sy = sinq(c->yaw, cam_yf), cy = sinq(c->yaw + 256, cam_yf);
    i64 sp = sinq(c->pitch, cam_pf), cp = sinq(c->pitch + 256, cam_pf);
    i64 x1, z1;
    dy -= curve_drop(dx * dx + dz * dz);                      /* the world's curve, and its fall past the horizon */
    x1 = (dx * cy - dz * sy) >> 14;
    z1 = (dx * sy + dz * cy) >> 14;
    v.cx = x1;
    v.cy = (dy * cp + z1 * sp) >> 14;
    v.cz = (z1 * cp - dy * sp) >> 14;
    v.x = v.y = 0; v.iz = 0; v.al = 4096; v.mw = 0; v.lt = -1;
    v.wx = xq; v.wz = zq; v.wh = h8; v.wdx = v.wdz = v.wdh = 0; v.wa = v.wb = 0;
    return v;
}

/* onto the screen: one reciprocal for x, y and Z (cz >= ZNEAR) */
static void project(vtx *v) {
    i64 r = recip30(v->cz), f16 = (i64)opt_focal * 16;
    v->x = CX16 + ((v->cx * f16 * r) >> 30);
    v->y = CY16 - ((v->cy * f16 * r) >> 30);
    r >>= 6;
    v->iz = (int)(r < 1 ? 1 : r > 65535 ? 65535 : r);
}

/* where the edge a (in front) -> b (behind) crosses z = ZNEAR: the
 * fraction t = (a.cz - ZNEAR) / (a.cz - b.cz) by the same reciprocal unit,
 * Q16, then x and y moved that far along the edge */
static vtx cut(const vtx *a, const vtx *b) {
    vtx p;
    i64 t16 = ((a->cz - ZNEAR) * recip30(a->cz - b->cz)) >> 14;
    if (t16 > 65536) t16 = 65536;
    p.cx = a->cx + (((b->cx - a->cx) * t16) >> 16);
    p.cy = a->cy + (((b->cy - a->cy) * t16) >> 16);
    p.cz = ZNEAR;
    p.al = a->al + (int)((((i64)b->al - a->al) * t16) >> 16);
    p.mw = a->mw + (int)((((i64)b->mw - a->mw) * t16) >> 16);
    p.lt = a->lt < 0 || b->lt < 0 ? -1 : a->lt + (int)((((i64)b->lt - a->lt) * t16) >> 16);
    project(&p);
    return p;
}

/* ---- stats for one frame ---- */
typedef struct { long gen, near, clipped, back, off, drawn, bins, tested, inside, written, holes, blocks, bculled, kept, sram, verts, stamps, sbins, bake, sptest, smade, sbytes, tcols, tcbins; } stats;   /* stamps: far trees drawn as stamps (-treestamp), their bin entries, the stamps' bake (pixels tested) */   /* verts: the kept triangles' distinct vertices (the vertex store) */
/* the pass's distinct vertices: a vertex shared by several triangles is transformed to the same
   camera-space point, so a set of those counts what a vertex store would hold */
#define VSET 32768
static i64 vset_k[VSET][3];
static uint8_t vset_u[VSET];
static int vset_n;
static void vset_clear(void) { memset(vset_u, 0, sizeof vset_u); vset_n = 0; }
static int vset_add(const void *vp) {
    const i64 *q = (const i64 *)vp;                       /* (cx, cy, cz: a vtx's first three) */
    uint64_t h = (uint64_t)q[0] * 0x9E3779B97F4A7C15ULL ^ (uint64_t)q[1] * 0xC2B2AE3D27D4EB4FULL ^ (uint64_t)q[2] * 0x165667B19E3779F9ULL;
    unsigned i = (unsigned)(h >> 40) & (VSET - 1);
    /* full enough: stop counting. A caller that never clears it (fogcheck calls gather and raster
       itself) filled every slot and then probed for an empty one forever: the check hung for hours
       (2026-11-08). Only frame() clears it, and only frame()'s counts are read. */
    if (vset_n >= VSET * 7 / 8) return 0;
    while (vset_u[i]) {
        if (vset_k[i][0] == q[0] && vset_k[i][1] == q[1] && vset_k[i][2] == q[2]) return 0;
        i = (i + 1) & (VSET - 1);
    }
    vset_u[i] = 1; vset_k[i][0] = q[0]; vset_k[i][1] = q[1]; vset_k[i][2] = q[2];
    vset_n++;
    return 1;
}   /* sram: bytes read besides the vertices (the forest's cells, block bounds) */   /* kept: set up and in a bin (the triangle store) */
/* The design is a band renderer (John, 2026-11-07): a Z and colour buffer for one 32-line band on
   chip, no bins and no triangle or vertex store; six passes, one a band, in the order the SNES needs
   them, each streaming the geometry (culled to its band) and rastering every triangle as it comes,
   then encoding the band's tiles. Its pictures are six passes' (identical to one pass); the model
   draws them that way and times them as the band renderer (opt_bandr). Measured against it and
   kept as options: -adaptive (tile bins sized by the last frame: its triangle and vertex stores
   would need ~52 M9K, more than the core has), -bands6 (six passes timed as binned tiles),
   -onepass (the frame in one pass). -bands: render the frame in three passes, in the order the SNES takes them (the delivery's thirds):
   each pass transforms the geometry again but bins and rasters only its band of render rows, so the
   bins hold a band's triangles, not the frame's. Measured on the forest route: the worst band 7,097
   bin entries against 8,088 in one pass (the first band holds the horizon, where far trees pile up),
   9.53 ms against 6.06, the camera's lead 7.51 ms against 3.69 (the whole first band before its
   first tile, not tile by tile). The pictures are identical. So one pass, in send order, stays the
   default; far trees are thinned instead (forest_tree) */
static int opt_bands = 6, opt_bandr = 1, band_rows = 0, band_y0 = 0, band_y1 = 192;   /* passes (0: one, -onepass); band_rows: this pass's render rows (0: all), band_y0/1 its pixel rows, for box_out */

#ifndef MAXTRI                          /* (the terrain editor's is bigger: the finest level far out) */
#define MAXTRI 65536
#endif
static tri tris[MAXTRI];
/* the terrain editor's pick (tools/r3d_edit.c, John 2026-11-10): each set-up triangle's source, a ground
   triangle's level and grid corners (r -1: not the ground), and per pixel the triangle drawn there (-1 none) */
typedef struct { int r, x[3], z[3]; } tsrc_t;
static tsrc_t cur_src = { -1, { 0 }, { 0 } }, tsrc[MAXTRI];
static int32_t fb_tid[SH][SW];
static int ntri;
static int cur_fine = 0, cur_sea = 0;
static int opt_seabias = 0;   /* -seabias N: a sea triangle's depth counts iz >> N nearer (it wins near-ties with the ground under it) */
static int cur_a = 16, cur_pat = 0, cur_terr = 1, cur_shadow = 0;   /* the next triangles' opacity, pattern offset, terrain flag, shadow */
/* the flow (John, 2026-11-11: "would we be able to get some sort of dynamic flow for the lava and water?"): a flowing
   triangle's two materials dithered not by the screen's fixed pattern but by streaks (FLOWPAT, 8 x 8: each column a
   short run, its phase its own) laid along its flow on the screen (one of 8 ways) and stepped along it each frame
   (anim_t, by its speed: fsp quarter pixels a frame), so the water and the lava run: a fall's down the screen, a
   river's and a lava flow's down their slope (faster the steeper), a lake's and the sea's not at all. The core: a
   flag, the way and the speed a triangle, the pattern's lookup turned and offset (adders), the frame's count */
static int cur_flow = 0, cur_fsp = 0, cur_fdx = 0, cur_fdy = 0, anim_t = 0;
/* -noflowpat: no flow patterns (John, 2026-11-11, the FPGA's demo: "flow patterns first" to go if it doesn't fit):
   a river, a fall, lava and a cliff's face are their materials' plain dither, still. The back end (-tridump)
   has none yet. -skytab: the dithered sky's shade from two small tables a frame (below, skytab_make), as the
   core has it, not each pixel's own ray */
static int opt_noflowpat = 0, opt_skytab = 0;
/* what the next triangles are, for measuring only (the .vtx's byte 7, r3d_cost): the core ignores it */
enum { K_GROUND, K_PINE, K_TRUNK, K_BROAD, K_WOOD, K_CLOUD, K_SPRITE, K_OTHER };
static int cur_kind = K_GROUND;
static int opt_matblend, opt_halfmix;                     /* (defined with the mix maps) */
static int opt_kshift = 0, opt_gouraud = 0;   /* -gouraud: the light per vertex, a plane across the triangle */
static int opt_mbswitch = 0;                              /* -mbswitch: the material blend switches at halfway in the slide (the old way) */
static int opt_tilebin = 1, opt_alpersp = 0;   /* bin by tile overlap; -alpersp: opacity blended in perspective (a divide a pixel; measured no better: fogcheck) */
static int *bin[RTX * RTY], nbin[RTX * RTY], cbin[RTX * RTY];

static void bin_add(int b, int t) {
    if (nbin[b] == cbin[b]) {
        cbin[b] = cbin[b] ? cbin[b] * 2 : 256;
        bin[b] = (int *)realloc(bin[b], sizeof(int) * cbin[b]);
    }
    bin[b][nbin[b]++] = t;
}

static int bitlen64(i64 n) {                             /* the bits of n's size (a negative's: of its complement) */
    int k = 0;
    if (n < 0) n = ~n;
    while (n) { k++; n >>= 1; }
    return k;
}
static void setup(const vtx *v0, const vtx *v1, const vtx *v2, int m, int s, stats *st) {   /* projected */
    tri *t;
    i64 D, mnx, mxx, mny, mxy, na, nb, rD;
    int haze, tx, ty, i = 0, slv = -1;
    D = (v1->x - v0->x) * (v2->y - v0->y) - (v2->x - v0->x) * (v1->y - v0->y);
    if (D < 16) { st->back++; return; }                       /* facing away, or a sliver */
    mnx = v0->x; if (v1->x < mnx) mnx = v1->x; if (v2->x < mnx) mnx = v2->x;
    mxx = v0->x; if (v1->x > mxx) mxx = v1->x; if (v2->x > mxx) mxx = v2->x;
    mny = v0->y; if (v1->y < mny) mny = v1->y; if (v2->y < mny) mny = v2->y;
    mxy = v0->y; if (v1->y > mxy) mxy = v1->y; if (v2->y > mxy) mxy = v2->y;
    if (mnx < -GUARD || mxx > GUARD || mny < -GUARD || mxy > GUARD) { st->off++; return; }  /* the guard band */
    if (ntri == MAXTRI) { st->off++; return; }
    t = &tris[ntri];
    t->px0 = (int)((mnx - 8 + 15) >> 4); t->px1 = (int)((mxx - 8) >> 4);   /* pixel centres inside */
    t->py0 = (int)((mny - 8 + 15) >> 4); t->py1 = (int)((mxy - 8) >> 4);
    if (t->px0 < 0) t->px0 = 0;
    if (t->py0 < 0) t->py0 = 0;
    if (t->px1 > SW - 1) t->px1 = SW - 1;
    if (t->py1 > SH - 1) t->py1 = SH - 1;
    if (t->px0 > t->px1 || t->py0 > t->py1) { st->off++; return; }
    t->x[0] = v0->x; t->x[1] = v1->x; t->x[2] = v2->x;
    t->y[0] = v0->y; t->y[1] = v1->y; t->y[2] = v2->y;
    t->iz0 = v0->iz;
    na = (i64)(v1->iz - v0->iz) * (v2->y - v0->y) - (i64)(v2->iz - v0->iz) * (v1->y - v0->y);
    nb = (i64)(v2->iz - v0->iz) * (v1->x - v0->x) - (i64)(v1->iz - v0->iz) * (v2->x - v0->x);
    rD = recip30(D);
    t->a16 = (na * rD) >> 14;
    t->b16 = (nb * rD) >> 14;
    t->aplane = v0->al < 4096 || v1->al < 4096 || v2->al < 4096;
    t->al0 = v0->al; t->aa16 = t->ab16 = 0;
    if (t->aplane) {
        /* in perspective (opt_alpersp): the plane is of al x iz, divided by the pixel's iz
         * in the raster, as a texture coordinate is; otherwise of al itself */
        i64 a0 = opt_alpersp ? (i64)v0->al * v0->iz : v0->al, a1 = opt_alpersp ? (i64)v1->al * v1->iz : v1->al;
        i64 a2 = opt_alpersp ? (i64)v2->al * v2->iz : v2->al;
        i64 qa = (a1 - a0) * (v2->y - v0->y) - (a2 - a0) * (v1->y - v0->y);
        i64 qb = (a2 - a0) * (v1->x - v0->x) - (a1 - a0) * (v2->x - v0->x);
        t->al0q = a0;
        t->aa16 = (qa * rD) >> 14; t->ab16 = (qb * rD) >> 14;
    }
    t->mwplane = opt_matblend && ((cur_flow == 5 && !opt_noflowpat) || (((m >> 4) & 15) && ((m >> 4) & 15) != (m & 15)));   /* (a cliff's face: its height's plane, one material or two) */
    t->mw0 = v0->mw; t->ma16 = t->mb16 = 0;
    if (t->mwplane) {
        i64 qa = (i64)(v1->mw - v0->mw) * (v2->y - v0->y) - (i64)(v2->mw - v0->mw) * (v1->y - v0->y);
        i64 qb = (i64)(v2->mw - v0->mw) * (v1->x - v0->x) - (i64)(v1->mw - v0->mw) * (v2->x - v0->x);
        t->ma16 = (qa * rD) >> 14; t->mb16 = (qb * rD) >> 14;
        /* (a sliver's blend plane can be steeper than the core's 32-bit fields (found by -tridump walking into a forest
           on the mesh: mb16 2.2e9): it is then no plane, the first corner's share its one. The test is by the
           factors' lengths, which the core has without the whole product: a slope's numerator and 1/D of 46 bits
           or more together (a slope that may be past 2^31: within a quarter of it or over) */
        if (bitlen64(qa) + bitlen64(rD) >= 46 || bitlen64(qb) + bitlen64(rD) >= 46) {
            int sh = v0->mw;
            t->mwplane = 0; t->ma16 = t->mb16 = 0;
            slv = sh < 0 ? 0 : sh > 15 * 256 ? 15 : (sh + 128) >> 8;
        }
    }
    t->gplane = opt_gouraud && v0->lt >= 0 && v1->lt >= 0 && v2->lt >= 0;
    t->lt0 = 0; t->la16 = t->lb16 = 0;
    if (t->gplane) {   /* each vertex its light plus its own haze (3 x its depth, so the mean is the triangle's) */
        i64 l0 = v0->lt + ((((3 * v0->cz) >> 8) * haze_k) >> 8) * 256, l1 = v1->lt + ((((3 * v1->cz) >> 8) * haze_k) >> 8) * 256;
        i64 l2 = v2->lt + ((((3 * v2->cz) >> 8) * haze_k) >> 8) * 256;
        i64 qa = (l1 - l0) * (v2->y - v0->y) - (l2 - l0) * (v1->y - v0->y);
        i64 qb = (l2 - l0) * (v1->x - v0->x) - (l1 - l0) * (v2->x - v0->x);
        t->lt0 = (int)l0; t->la16 = (qa * rD) >> 14; t->lb16 = (qb * rD) >> 14;
    }
    haze = (int)((((v0->cz + v1->cz + v2->cz) >> 8) * haze_k) >> 8);   /* haze_k: opt_haze, less by night */
    if (opt_flatground && (cur_terr == 1 || cur_terr == 3) && !cur_sea) haze = 0;   /* -flatground: no haze on the land or a wood's top (John, 2026-11-08): one solid level */
    s += haze;
    t->s = (uint8_t)(s > 48 ? 48 : s);
    t->m = (uint8_t)(m & 15);           /* m packs m | m2 << 4 | f << 8 */
    t->a = (uint8_t)cur_a; t->pat = (uint8_t)cur_pat; t->terr = (uint8_t)cur_terr; t->shadow = (uint8_t)cur_shadow; t->sea = (uint8_t)cur_sea;
    t->flow = (uint8_t)(opt_noflowpat ? 0 : cur_flow); t->fsp = (uint8_t)cur_fsp; t->fdx = (int8_t)cur_fdx; t->fdy = (int8_t)cur_fdy;
    /* -flatground: the land keeps the 4 x 4 dither. Its light is one level plus the haze, and -dither2's
       half-level steps turned the haze's one step (32 + haze crossing 36: solid to checkerboard) into a
       hard line at a fixed distance that travelled with the camera (John, 2026-11-08); the 4 x 4 steps a
       sixteenth, a gradient */
    t->fine = (uint8_t)(cur_fine || (opt_flatground && (cur_terr == 1 || cur_terr == 3) && !cur_sea));
    t->m2 = (uint8_t)((m >> 4) & 15);
    t->f = (uint8_t)(slv >= 0 ? slv : m >> 8);
    if (opt_merge && !(opt_graymtn && cur_land)) {       /* BG1 has no town red: a BG1 mesh's 14 is dirt */
        if (t->m == 14) t->m = 9;
        if (t->m2 == 14) t->m2 = 9;
    }
    if (m & (1 << 16)) {                                 /* -objmock: a sprite-layer colour, (OBJ palette - 4) in bits 17-18 */
        t->m = t->m2 = (uint8_t)(16 + ((m >> 17) & 3) * 16 + (m & 15));
        t->f = 0;
    }
    for (ty = t->py0 >> 5; ty <= t->py1 >> 5; ty++)
        for (tx = t->px0 >> 5; tx <= t->px1 >> 5; tx++) {
            /* only the tiles it can touch: a tile all of whose corner pixels are
             * outside one edge has none inside (the edge is linear). A long thin
             * triangle across the screen then costs the tiles under it, not its
             * whole bounding box. Three edges at a tile's 4 corners. */
            int e, out = 0;
            i64 xa = (i64)tx * RT * 16 + 8, xb = ((i64)tx * RT + RT - 1) * 16 + 8;
            i64 ya = (i64)ty * RT * 16 + 8, yb = ((i64)ty * RT + RT - 1) * 16 + 8;
            for (e = 0; e < 3 && opt_tilebin && !out; e++) {
                int a2 = e, b2 = (e + 1) % 3;
                i64 dx = t->x[b2] - t->x[a2], dy = t->y[b2] - t->y[a2];
#define EDGE(px, py) (dx * ((py) - t->y[a2]) - dy * ((px) - t->x[a2]))
                out = EDGE(xa, ya) < 0 && EDGE(xb, ya) < 0 && EDGE(xa, yb) < 0 && EDGE(xb, yb) < 0;
#undef EDGE
            }
            if (out) continue;
            if (band_rows && !((band_rows >> ty) & 1)) continue;   /* another band's tile */
            bin_add(ty * RTX + tx, ntri); st->bins++;
            i = -1;
        }
    if (i == -1) { st->kept++; st->verts += vset_add(v0) + vset_add(v1) + vset_add(v2); }
    tsrc[ntri] = cur_src;
    i = ntri++;
    (void)i;
    st->drawn++;
}

/* a triangle in camera space: all in front, set up; all behind, gone;
 * across the near plane, cut into the 3 or 4 corners in front (in order, so
 * the winding holds) and set up as one or two triangles */
/* -tridump's .vtx (step 3b): each triangle() call while vd_on, as the core's setup takes it (tridump has
   the format); vd_rec fills one, vd_band ORs in the bands the set-up pieces touch */
#define VTX_B 41
static int opt_fam;                                      /* (defined with the families) */
static int vd_on = 0, vd_n = 0, vd_cap = 0;
static uint8_t *vd_buf;
static void vd_put(uint8_t *p, int64_t v, int n) { int i; for (i = 0; i < n; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static int64_t vd_get(const uint8_t *p, int n) { int64_t v = 0; int i; for (i = 0; i < n; i++) v |= (int64_t)p[i] << (8 * i); return (v ^ ((int64_t)1 << (8 * n - 1))) - ((int64_t)1 << (8 * n - 1)); }   /* (signed) */
static int vd_fits(int64_t v, int bits) { return v >= -((int64_t)1 << (bits - 1)) && v < ((int64_t)1 << (bits - 1)); }
static void vd_rec(const vtx *const *v, int m, int s) {
    uint8_t *b;
    int k, mm = m & 15, m2 = (m >> 4) & 15, mwp = opt_matblend && m2 && m2 != mm;
    int flat = opt_flatground && (cur_terr == 1 || cur_terr == 3) && !cur_sea;
    if (m >> 16 || s < 0 || s > 255 || opt_gouraud || opt_alpersp || opt_seabias || !opt_clip) {
        fprintf(stderr, "-tridump: a triangle() the core's setup doesn't take (m %x s %d; -gouraud, -alpersp, -seabias, -noclip)\n", m, s);
        exit(1);
    }
    if (vd_n == vd_cap) { vd_cap = vd_cap ? vd_cap * 2 : 8192; vd_buf = (uint8_t *)realloc(vd_buf, (size_t)vd_cap * VTX_B); }
    b = vd_buf + (size_t)vd_n++ * VTX_B;
    memset(b, 0, VTX_B);
    if (opt_merge && !(opt_graymtn && cur_land)) { if (mm == 14) mm = 9; if (m2 == 14) m2 = 9; }
    b[1] = (uint8_t)(cur_terr | cur_shadow << 2 | (cur_fine || flat) << 4 | mwp << 5 | flat << 6);
    b[2] = (uint8_t)(mm | m2 << 4); b[3] = (uint8_t)(m >> 8); b[4] = (uint8_t)s; b[5] = (uint8_t)cur_a; b[6] = (uint8_t)cur_pat;
    b[7] = (uint8_t)(opt_fam ? cur_kind << 4 : cur_kind);   /* (measuring only; the families: the high half, bands 8-11 below) */
    for (k = 0; k < 3; k++) {
        int w = mwp ? v[k]->mw : v[k]->al;
        if (!vd_fits(v[k]->cx, 24) || !vd_fits(v[k]->cy, 24) || !vd_fits(v[k]->cz, 24) || !vd_fits(w, 16)) {
            fprintf(stderr, "-tridump: a camera-space vertex past its fields\n"); exit(1);
        }
        vd_put(b + 8 + 11 * k, v[k]->cx, 3); vd_put(b + 11 + 11 * k, v[k]->cy, 3); vd_put(b + 14 + 11 * k, v[k]->cz, 3);
        vd_put(b + 17 + 11 * k, w, 2);
    }
}

/* a wavering vertex (a fall's volume's sides; John, 2026-11-12: "I would prefer dynamic", the baked fall stood
   still): it lies at its place plus its sway (dx, dz, dh: Q8, a unit of the wave) times
       S = sin(a - 9 t) + 0.55 sin(b - 15 t)      (a, b: 256ths of a turn, the vertex's own; t: the frame)
   The same numbers made each frame by the model or read from the pack: the core's rule (two sines of its table
   and three multiplies a vertex). In whole numbers: the table's sines (Q14, every fourth entry: a 256th of a
   turn), S = s1 + (s2 x 9011 >> 14), a sway x S to the nearest (+ 8192 >> 14) */
static int anim_t;
static vtx wv_vertex(const camera *c, i64 x0, i64 z0, i64 h0, int dx, int dz, int dh, int a8, int b8) {
    i64 S = (dx | dz | dh) ? SIN[((a8 - 9 * anim_t) & 255) * 4] + ((SIN[((b8 - 15 * anim_t) & 255) * 4] * 9011) >> 14) : 0;
    vtx v = transform_q(c, x0 + ((dx * S + 8192) >> 14), z0 + ((dz * S + 8192) >> 14), h0 + ((dh * S + 8192) >> 14));
    v.wx = x0; v.wz = z0; v.wh = h0; v.wdx = dx; v.wdz = dz; v.wdh = dh; v.wa = a8; v.wb = b8;
    return v;
}
static int front_cap = 0;                                /* (-frontdump, tin.c: tin_front_dump) */
static int bake_on = 0;
static void bake_tri(const vtx *a, const vtx *b, const vtx *c, int m, int s);
static int stamp_cap = 0, cap_n = 0;                    /* (-treestamp: a tree's triangles caught, not drawn) */
static vtx cap_v[16][3];
static uint8_t cap_m[16], cap_s[16];
static void triangle(const vtx *a, const vtx *b, const vtx *c, int m, int s, stats *st) {
    const vtx *v[3];
    vtx p[4];
    int i, n = 0, in = 0;
    if (bake_on) { bake_tri(a, b, c, m, s); return; }    /* (tinpack.c: the pieces baked to triangles, not drawn) */
    if (front_cap) { const vtx *fv3[3] = { a, b, c }; vd_rec(fv3, m, s); return; }   /* (-frontdump: the ground's calls caught as the .vtx's records) */
    if (stamp_cap) {
        if (cap_n < 16) { cap_v[cap_n][0] = *a; cap_v[cap_n][1] = *b; cap_v[cap_n][2] = *c; cap_m[cap_n] = (uint8_t)m; cap_s[cap_n] = (uint8_t)s; cap_n++; }
        return;
    }
    v[0] = a; v[1] = b; v[2] = c;
    st->gen++;
    if (vd_on) {                                            /* (the pieces' bands: those set up from here) */
        uint8_t *r;
        int t0 = ntri;
        vd_rec(v, m, s);
        r = vd_buf + (size_t)(vd_n - 1) * VTX_B;
        vd_on = 0;
        triangle(a, b, c, m, s, st);
        vd_on = 1;
        st->gen--;
        for (i = t0; i < ntri; i++) {
            int y;
            if (opt_fam) { for (y = tris[i].py0 >> 4; y <= tris[i].py1 >> 4; y++) { if (y < 8) r[0] |= (uint8_t)(1 << y); else r[7] |= (uint8_t)(1 << (y - 8)); } }
            else for (y = tris[i].py0 >> 5; y <= tris[i].py1 >> 5; y++) r[0] |= (uint8_t)(1 << y);
        }
        return;
    }
    for (i = 0; i < 3; i++) in += v[i]->cz >= ZNEAR;
    if (in == 0 || (in < 3 && !opt_clip)) { st->near++; return; }
    if (in == 3) {
        for (i = 0; i < 3; i++) { p[i] = *v[i]; project(&p[i]); }
        setup(&p[0], &p[1], &p[2], m, s, st);
        return;
    }
    st->clipped++;
    for (i = 0; i < 3; i++) {
        const vtx *u = v[i], *w = v[(i + 1) % 3];
        int ui = u->cz >= ZNEAR, wi = w->cz >= ZNEAR;
        if (ui) { p[n] = *u; project(&p[n]); n++; }
        if (ui && !wi) p[n++] = cut(u, w);
        if (!ui && wi) p[n++] = cut(w, u);
    }
    setup(&p[0], &p[1], &p[2], m, s, st);
    if (n == 4) setup(&p[0], &p[2], &p[3], m, s, st);
}

/* the terrain: LOD rings around the camera, all centred on a multiple of
 * the coarsest step so they tile with no gaps or overlaps. A ring's outer
 * band, two quads wide, is built of 2 x 2 blocks fanned from their centre;
 * a block side on the ring's outer edge skips its middle vertex, so it is
 * the coarser ring's edge exactly (the same two vertices, the same
 * integers): no T-junctions, no cracks. */

/* a triangle by grid corners, turned to face up (the xz winding of
 * (a, c, b) in a quad), its material and light from the s-cell holding
 * its centroid */
static int opt_morph, opt_matblend, opt_halfmix;
static int quad_mix(int r, int X, int Z, int mx, int mz);
static void mb_pair(int r, const int *cx, const int *cz, int *A, int *B);
static int mb_share(int r, int x, int z, int B);
static int mb_share_coarse(int r, int x, int z, int B);
static void coarse_tri(int r, int mx, int mz, int *cx, int *cz);
static int vl(int r, int x, int z, int kind);

/* a packed material (m | m2 << 4 | f << 8) made all ground (water -> sand)
 * or all sea (land -> shallow water) */
static int remap(int m, int land) {
    int m1 = m & 15, m2 = (m >> 4) & 15, f = m >> 8;
    if (land) { if (m1 <= 2) m1 = 3; if (m2 <= 2) m2 = 3; }
    else      { if (m1 > 2) m1 = 2;  if (m2 > 2) m2 = 2; }
    if (!f || m1 == m2) return m1;
    return m1 | m2 << 4 | f << 8;
}
/* inland water (John, 2026-11-11: "I would like to be able to draw water for things like rivers and lakes without
   beach around it"): the sea's rule draws water above the sea's level as sand (the generator's water is only the
   sea); a cell marked inland water (the edits file's "w x z", the editor's painted water) keeps its water at any
   height, drawn on the ground there (a lake on flattened ground is flat, a river follows its bed), lit as the
   sea, with no sand round it but what's painted */
static int cur_iw;                                       /* (the triangle being drawn has an inland water corner) */
static int sandify(int m) { return opt_water && !cur_iw ? remap(m, 1) : m; }
/* a sloped surface's flow (x, z cells, h height units, its three corners): its downhill turned onto the screen, one of
   8 ways; its speed by the slope. 0: too flat to run (a lake, the sea) */
static int flow_surface(const camera *c, const double *x, const double *z, const double *h) {
    double ex = x[1] - x[0], ez = z[1] - z[0], fx = x[2] - x[0], fz = z[2] - z[0], eh = (h[1] - h[0]) * HS / 256.0, fh = (h[2] - h[0]) * HS / 256.0;
    double D = ex * fz - ez * fx, gx, gz, gl, cx = (x[0] + x[1] + x[2]) / 3, cz = (z[0] + z[1] + z[2]) / 3, ch = (h[0] + h[1] + h[2]) / 3, sx, sy;
    vtx a, b;
    if (fabs(D) < 1e-9) return 0;
    gx = (eh * fz - fh * ez) / D; gz = (fh * ex - eh * fx) / D;   /* the height's slope (cells a cell) */
    gl = hypot(gx, gz);
    if (gl < 0.04) return 0;
    a = transform_q(c, (i64)llround(cx * 256), (i64)llround(cz * 256), (i64)llround(ch * 256));
    b = transform_q(c, (i64)llround((cx - gx / gl) * 256), (i64)llround((cz - gz / gl) * 256), (i64)llround((ch - gl * 256.0 / HS) * 256));
    if (a.cz < ZNEAR || b.cz < ZNEAR) return 0;
    project(&a); project(&b);
    sx = (double)(b.x - a.x); sy = (double)(b.y - a.y);
    if (fabs(sx) < 1e-6 && fabs(sy) < 1e-6) return 0;
    cur_fdx = fabs(sx) > 2 * fabs(sy) ? (sx > 0 ? 1 : -1) : fabs(sy) > 2 * fabs(sx) ? 0 : (sx > 0 ? 1 : -1);
    cur_fdy = fabs(sy) > 2 * fabs(sx) ? (sy > 0 ? 1 : -1) : fabs(sx) > 2 * fabs(sy) ? 0 : (sy > 0 ? 1 : -1);
    cur_fsp = 2 + (int)fmin(10, gl * 12);
    cur_flow = 1;
    return 1;
}
/* ---- where the water and the lava run: a flow a cell, made with the world (John, 2026-11-11: "I would not want
 * dynamic water in standing pools, but rivers and winding water sources should follow a path. Same with lava") ----
 * A triangle's own slope gave each its own way (8 of them): a pool a patchwork of streaks, a river choppy. Now a
 * liquid cell (inland water, or lava) has a flow from the liquid of its kind within FLW_R cells of it:
 *   - steep (its plane's slope over FLW_STEEP): straight downhill, a cascade, whatever its shape;
 *   - a channel (the liquid's spread long one way, FLW_LONG x the other at least, and not filling the window): along
 *     its course toward its body's mouth (flow_bake, tin.c: a river runs one way, whatever the ground under it does);
 *   - else a pool (round, or wide): still, however uneven its bed.
 * A byte a cell: the way (16ths of a turn) and the speed (0 still). A triangle takes its middle's cell's */
/* a cliff's face (a triangle's flow 5; John, 2026-11-11: "do 5 and 7"): it was one flat colour. Its blend's plane
   carries the height (64ths of a unit); fsp its top's height there, fdx its foot's. A pixel:
   - within FACE_CAP of the top: the top's ground (its second material): the grass folds over the edge;
   - else the rock, its shade moved by its level: strata (4-unit bands by FACE_STRATA: a dark band, a pale one),
     level lines whatever the cliff's height; and darker toward its foot (FACE_FOOT units up from it).
   No pattern on the screen's x: nothing shimmers as the camera turns */
#define FACE_CAP 96                                      /* 1.5 units */
#define FACE_FOOT 4
static const int8_t FACE_STRATA[16] = { 0, -2, 0, 0, -1, 0, 1, 0, -2, -2, 0, 0, 1, 0, -1, 0 };
static int face_shade(i64 w, int foot) {                 /* the rock's shade moved, half steps */
    int sh = FACE_STRATA[(w >> 8) & 15], up = (int)(w - (i64)foot * 64);
    if (up < FACE_FOOT * 32) sh -= 2;                    /* (its foot: a shade down; half of one above it) */
    else if (up < FACE_FOOT * 64) sh -= 1;
    return sh;
}
#define FALL_TOP 3                                       /* a waterfall's white, 16ths: at its lip, at its foot */
#define FALL_FOOT 10
#define FALL_CREST (FALL_TOP * 256 + (FALL_FOOT - FALL_TOP) * 256 * 6 / 100)   /* (the plane's first 6%: white, the lip's crest) */
static int opt_fallvol = 0;                              /* -fallvol: a fall a sheet standing off the face (tin.c) */
static double opt_fvwater = 0.35, opt_fvreach = 0.9, opt_fvlava = 0.55;   /* its thickness (water, lava), the water's throw, cells */
#define FLW_R 5
#define FLW_STEEP 0.35                                   /* cells a cell: a cascade */
#define FLW_LONG 1.7
static uint8_t *flowmap;
static int liq_kind(int x, int z) {                      /* 1 inland water, 2 lava, 0 not a liquid */
    int m = CELL(mat, x, z);
    if (iw_at(x, z) && m >= 1 && m <= 2) return 1;
    if (opt_volcano && (m == 11 || m == 13)) return 2;
    return 0;
}
/* a triangle's flow: its way turned onto the screen (one of 8), its speed. 0: still (its middle's cell is).
   (John, 2026-11-11: "The lava in the emulator flows in non downward directions and changes direction with either
   LOD or going higher in the airship": the way was its middle's one cell's, so two triangles side by side, or the
   same ground at another level, took two cells' ways, and each snapped to its own of the 8.) Now the way is the
   FLW_PATCH x FLW_PATCH cells' its middle is in (their flowing cells' ways' sum, by their speeds), turned onto the
   screen at the patch's middle over 2 cells: every triangle of a patch, at any level, has the patch's.
   The core: a way a patch, baked (a byte) */
#define FLW_PATCH 4
static double nu_h(const uint8_t *ha, double px, double pz);
static long flow_dir[3]; static int flow_dbg;
static void flow_dir_print(void) { fprintf(stderr, "flow: triangles running up the screen %ld, level %ld, down %ld%c", flow_dir[0], flow_dir[1], flow_dir[2], 10); }
/* whether a river's (a lava flow's) cell runs: flow_cell's part that is the world's alone, no camera in it. A running
   triangle's material is its flowing one (flow_mat) by this, so the pack can say it once (tinpack.c) */
static int flow_runs(double cx, double cz, double ch) {
    int k = flowmap ? CELL(flowmap, (int)floor(cx), (int)floor(cz)) : 0, x0, z0, i, j, n = 0, sp = 0;
    double ux = 0, uz = 0, l, sx, sy, mx, mz;
    if (!(k >> 4)) return 0;
    x0 = (int)floor(cx / FLW_PATCH) * FLW_PATCH; z0 = (int)floor(cz / FLW_PATCH) * FLW_PATCH;
    for (j = 0; j < FLW_PATCH; j++)
        for (i = 0; i < FLW_PATCH; i++) {
            int q = CELL(flowmap, x0 + i, z0 + j);
            if (!(q >> 4)) continue;
            ux += cos((q & 15) * M_PI / 8) * (q >> 4); uz += sin((q & 15) * M_PI / 8) * (q >> 4); sp += q >> 4; n++;
        }
    l = hypot(ux, uz);
    if (l < 0.5 * sp) { ux = cos((k & 15) * M_PI / 8); uz = sin((k & 15) * M_PI / 8); sp = k >> 4; n = 1; l = 1; }   /* (a patch whose cells run apart, over a crest: the middle's own cell's) */
    ux /= l; uz /= l;
    mx = x0 + FLW_PATCH / 2.0; mz = z0 + FLW_PATCH / 2.0;
    {   /* (John, 2026-11-11: "It's still flowing wrong, some of it flows upwards": the two points were at one height. Ground
           above the camera's eye (a cone's upper slopes from its foot) then ran up the screen: a level step toward the
           camera rises on the screen there. And it turned over as the airship climbed past it. Now each point at the
           ground's own height: the step goes down the slope as the ground does) */
        static int lvl = -1;
        double ha, hb;
        if (lvl < 0) lvl = getenv("FLOWLEVEL") != NULL;
        ha = lvl ? ch : nu_h(hgt, mx - ux, mz - uz); hb = lvl ? ch : nu_h(hgt, mx + ux, mz + uz);
        if (hb > ha + 4) return 0;                       /* (its way climbs the ground 4 units in 2 cells, over a crater's rim: still, not run uphill) */
    }
    (void)sx; (void)sy; (void)n;
    return 1;
}
static int flow_cell(const camera *c, double cx, double cz, double ch) {
    int k = flowmap ? CELL(flowmap, (int)floor(cx), (int)floor(cz)) : 0, x0, z0, i, j, n = 0, sp = 0;
    double ux = 0, uz = 0, l, sx, sy, mx, mz;
    vtx a, b;
    if (!(k >> 4)) return 0;
    x0 = (int)floor(cx / FLW_PATCH) * FLW_PATCH; z0 = (int)floor(cz / FLW_PATCH) * FLW_PATCH;
    for (j = 0; j < FLW_PATCH; j++)
        for (i = 0; i < FLW_PATCH; i++) {
            int q = CELL(flowmap, x0 + i, z0 + j);
            if (!(q >> 4)) continue;
            ux += cos((q & 15) * M_PI / 8) * (q >> 4); uz += sin((q & 15) * M_PI / 8) * (q >> 4); sp += q >> 4; n++;
        }
    l = hypot(ux, uz);
    if (l < 0.5 * sp) { ux = cos((k & 15) * M_PI / 8); uz = sin((k & 15) * M_PI / 8); sp = k >> 4; n = 1; l = 1; }   /* (a patch whose cells run apart, over a crest: the middle's own cell's) */
    ux /= l; uz /= l;
    mx = x0 + FLW_PATCH / 2.0; mz = z0 + FLW_PATCH / 2.0;
    {   /* (John, 2026-11-11: "It's still flowing wrong, some of it flows upwards": the two points were at one height. Ground
           above the camera's eye (a cone's upper slopes from its foot) then ran up the screen: a level step toward the
           camera rises on the screen there. And it turned over as the airship climbed past it. Now each point at the
           ground's own height: the step goes down the slope as the ground does) */
        static int lvl = -1;
        double ha, hb;
        if (lvl < 0) lvl = getenv("FLOWLEVEL") != NULL;
        ha = lvl ? ch : nu_h(hgt, mx - ux, mz - uz); hb = lvl ? ch : nu_h(hgt, mx + ux, mz + uz);
        if (hb > ha + 4) return 0;                       /* (its way climbs the ground 4 units in 2 cells, over a crater's rim: still, not run uphill) */
        a = transform_q(c, (i64)llround((mx - ux) * 256), (i64)llround((mz - uz) * 256), (i64)llround(ha * 256));
        b = transform_q(c, (i64)llround((mx + ux) * 256), (i64)llround((mz + uz) * 256), (i64)llround(hb * 256));
    }
    if (a.cz < ZNEAR || b.cz < ZNEAR) return 0;
    project(&a); project(&b);
    sx = (double)(b.x - a.x); sy = (double)(b.y - a.y);
    if (fabs(sx) < 1e-6 && fabs(sy) < 1e-6) return 0;
    cur_fdx = fabs(sx) > 2 * fabs(sy) ? (sx > 0 ? 1 : -1) : fabs(sy) > 2 * fabs(sx) ? 0 : (sx > 0 ? 1 : -1);
    cur_fdy = fabs(sy) > 2 * fabs(sx) ? (sy > 0 ? 1 : -1) : fabs(sx) > 2 * fabs(sy) ? 0 : (sy > 0 ? 1 : -1);
    cur_fsp = (sp + n / 2) / n;
    cur_flow = 1;
    if (flow_dbg && cur_fdy < 0 && getenv("FLOWUP")) fprintf(stderr, "up: patch (%.0f, %.0f) way (%.2f, %.2f) heights %.1f -> %.1f%c", mx, mz, ux, uz, nu_h(hgt, mx - ux, mz - uz), nu_h(hgt, mx + ux, mz + uz), 10);
    if (flow_dbg) flow_dir[cur_fdy + 1]++;               /* (FLOWDBG: the triangles' ways up, level, down the screen) */
    return 1;
}
/* lava runs slower than water (John, 2026-11-11: "The lava should flow slower than water"): a third of the speed */
#define LAVA_SLOW(sp) (((sp) + 2) / 3)
static int is_lava(int m1) { return opt_volcano && (m1 == 11 || m1 == 13); }
/* a flowing material: its own and the other of its two, streaked (water: shallow and deep; lava: the glow and the crust) */
static int flow_mat(int m1) {
    /* (lava: the crust first, the glow its share: the core 12/16, the crust 4/16, by the plates) */
    return m1 == 1 ? 1 | 2 << 4 | 5 << 8 : m1 == 2 ? 2 | 1 << 4 | 5 << 8 : m1 == 11 ? 13 | 11 << 4 | 12 << 8 : m1 == 13 ? 13 | 11 << 4 | 4 << 8 : m1;
}
static int waterify(int m) { return remap(m, 0); }

/* a triangle's light: its corners' mean at level r, as ground (0), sand (1) or sea (2) */
static int tri_l(int r, int ax, int az, int bx, int bz, int qx, int qz, int kind) {
    return ((vl(r, ax, az, kind) + vl(r, bx, bz, kind) + vl(r, qx, qz, kind)) * 171) >> 9;
}
static int RING_IN[NLV] = { 0, 20, 56, 128 }, RING_OUT[NLV] = { 20, 56, 128, 256 };
/* the rings' centre (John, 2026-11-09: a one-cell sand dip popped in two cells ahead of the hero): the rings
   were on the camera, and with the walking camera 18 cells back ring 0's 20-cell edge ran just in front of the
   hero, so detail the coarse levels average away appeared beside it. ring_on: on a point the game follows
   (emu/r3d.c: the followed sprite), so the change happens 20 cells from the hero. Q8 cells */
static int ring_on = 0;
static i64 ring_x, ring_z;
static int nrings = NLV;                                /* -rings3: 3 (ring 2 the last, to 128 cells, centred on 4 cells as before) */
static int morph_k(const camera *c, int r, int x, int z);
static void morph_v(const uint8_t *ha, int r, int x, int z, int k, int kind, int *h8, int *l);
static uint8_t vm1[NLV][GN * GN], vm2[NLV][GN * GN], vw[NLV][GN * GN];

/* ---- -nudge: vertices on the material borders, every level ----
 * John, 2026-11-10: "nudge the vertices of the mesh triangles so we could create clean contours around things".
 * A border on the grid is a staircase: a triangle's edges run along the grid, so a border between two
 * materials steps from vertex to vertex (and the blend smears the steps). Instead, the vertices next to a
 * border move onto it (an offset baked a vertex a level, x and z in 16ths of the level's step, within half a
 * step), so triangle edges lie along it; a triangle that still has corners of two materials lies on one side,
 * and is drawn solid in the material there. No blend at a border, no dither: a line.
 *   The border, at each level: each vertex votes for its class (its own 6, its 4 neighbours a step away 1
 * each: a lone vertex keeps a small diamond); between vertices the votes are bilinear; the border between two
 * classes is where their votes tie. Classes: the level's materials as drawn (the grass's shades one, a forest's
 * floor grass with -grassbake, water above the sea sand and land below it water, as -mbfam).
 *   The snap (nudge_bake): every mesh edge whose ends are two classes crosses their border where the votes tie
 * (linear between its ends); the end nearer the crossing goes onto it (at half way, the lower class's end), and
 * a vertex taking more than one crossing goes to their mean. So every edge across a border has an end on it
 * (snap marching squares, on the grid's own topology). A quad's diagonal (nu_ad): one whose ends are one class,
 * where there is one; a rule on the classes, no bit to store.
 *   A border triangle's material (nu_label): the class with the most votes at its centroid, the same field.
 *   The slide (geomorphing): a vertex goes from its own level's moved point to where the coarse level puts it
 * (a coarse vertex's moved point, a coarse side's two ends' mean, a coarse quad's diagonal's), its height the
 * ground's at both ends, as the heights slide now; and a border triangle's votes go from its level's to the
 * coarse level's by the same k, so nothing switches as the rings move. The vertices' blend is their own
 * material at every level (the borders are lines; the grass keeps its baked shade).
 *   The hardware: per vertex a byte a level (the offsets), and in the slide the coarse ends' offsets as the
 * heights now; two adds before the transform. The heights at the moved points baked (here: bilinear at use). */
static int opt_nudge = 0;
static int8_t nox[NLV][GN * GN], noz[NLV][GN * GN];     /* 16ths of the level's step */
static uint8_t ncl[NLV][GN * GN], nmv[NLV][GN * GN];    /* the class; moved onto a border */
static long nudge_moved;
static int nu_cls0(int r, int x, int z) {
    int m = CELL(matL[r], x, z);
    if (m == 5 || m == 6) m = 4;
    if (m == 8 && CELL(fmask, x, z)) m = 7;              /* (the forest's floor: its two shades one (8 is dark rock too, outside a forest); not grass, as -grassbake's
                                                            blend has it near: John, 2026-11-10, "the forest floor does not nudge") */
    if (opt_water) { if (CELL(hraw, x, z) >= SEA) { if (m <= 2 && !iw_at(x, z)) m = 3; } else if (m > 2) m = 2; }
    return m;
}
static int nu_vote(int r, int x, int z, int A) {
    int s = 1 << r;
    const uint8_t *c = ncl[r];
    return 6 * (CELL(c, x, z) == A) + (CELL(c, x - s, z) == A) + (CELL(c, x + s, z) == A)
         + (CELL(c, x, z - s) == A) + (CELL(c, x, z + s) == A);
}
static double nu_v(int r, double px, double pz, int A) { /* A's vote at a point (cells), bilinear on level r */
    int s = 1 << r, X = (int)floor(px / s) * s, Z = (int)floor(pz / s) * s;
    double fx = (px - X) / s, fz = (pz - Z) / s;
    return (nu_vote(r, X, Z, A) * (1 - fx) + nu_vote(r, X + s, Z, A) * fx) * (1 - fz)
         + (nu_vote(r, X, Z + s, A) * (1 - fx) + nu_vote(r, X + s, Z + s, A) * fx) * fz;
}
/* a level-r quad's diagonal (x, z its low corner): a-d (1) or b-c (0). One that doesn't cross a border where
   there is one; else gather's rule on the materials */
static int nu_ad(int r, int x, int z) {
    int s = 1 << r, na = CELL(ncl[r], x, z) == CELL(ncl[r], x + s, z + s), nb = CELL(ncl[r], x + s, z) == CELL(ncl[r], x, z + s);
    if (na != nb) return na;
    return opt_tri && CELL(matL[r], x, z) == CELL(matL[r], x + s, z + s) && CELL(matL[r], x + s, z) != CELL(matL[r], x, z + s);
}
/* the classes (after lod_maps, before mix_maps: its quad halves take nu_ad's diagonals) */
static void nudge_classes(void) {
    int r, x, z;
    for (r = 0; r < NLV; r++) {
        int s = 1 << r;
        for (z = (rg_z0 & ~(s - 1)) - 3 * s; z < rg_z1 + 3 * s; z += s)
            for (x = (rg_x0 & ~(s - 1)) - 3 * s; x < rg_x1 + 3 * s; x += s) CELL(ncl[r], x, z) = (uint8_t)nu_cls0(r, x, z);
    }
}
static void nudge_bake(void) {
    int r, x, z, i;
    nudge_moved = 0;
    for (r = 0; r < NLV; r++) {
        int s = 1 << r;
        for (z = rg_z0 & ~(s - 1); z < rg_z1; z += s)
            for (x = rg_x0 & ~(s - 1); x < rg_x1; x += s) {
                int A = CELL(ncl[r], x, z), ux[8], uz[8], nu = 0, n = 0;
                double sx = 0, sz = 0, ox, oz;
                CELL(nox[r], x, z) = 0; CELL(noz[r], x, z) = 0; CELL(nmv[r], x, z) = 0;
                if (!opt_nudge) continue;
                ux[nu] = x - s; uz[nu++] = z; ux[nu] = x + s; uz[nu++] = z; ux[nu] = x; uz[nu++] = z - s; ux[nu] = x; uz[nu++] = z + s;
                if (nu_ad(r, x, z)) { ux[nu] = x + s; uz[nu++] = z + s; }             /* (v the quad's a) */
                if (!nu_ad(r, x - s, z)) { ux[nu] = x - s; uz[nu++] = z + s; }        /* (b) */
                if (!nu_ad(r, x, z - s)) { ux[nu] = x + s; uz[nu++] = z - s; }        /* (c) */
                if (nu_ad(r, x - s, z - s)) { ux[nu] = x - s; uz[nu++] = z - s; }     /* (d) */
                for (i = 0; i < nu; i++) {
                    int B = CELL(ncl[r], ux[i], uz[i]), ga, gb;
                    double t;
                    if (B == A) continue;
                    ga = nu_vote(r, x, z, A) - nu_vote(r, x, z, B);
                    gb = nu_vote(r, ux[i], uz[i], A) - nu_vote(r, ux[i], uz[i], B);
                    t = ga > 0 && gb < 0 ? (double)ga / (ga - gb) : 0.5;
                    if (t > 0.5 || (t == 0.5 && A > B)) continue;   /* the other end's */
                    sx += t * (ux[i] - x); sz += t * (uz[i] - z); n++;
                }
                if (!n) continue;
                ox = sx / n / s; oz = sz / n / s;
                {
                    int qx = (int)lrint(ox * 16), qz = (int)lrint(oz * 16);
                    CELL(nox[r], x, z) = (int8_t)(qx < -8 ? -8 : qx > 8 ? 8 : qx);
                    CELL(noz[r], x, z) = (int8_t)(qz < -8 ? -8 : qz > 8 ? 8 : qz);
                }
                CELL(nmv[r], x, z) = 1;
                nudge_moved++;
            }
    }
}
/* a point of the ground: cells, and its heights (true ground and drawn ground, height units) */
typedef struct { double x, z, hr, hg; } npos;
static double nu_h(const uint8_t *ha, double px, double pz) {
    int X = (int)floor(px), Z = (int)floor(pz);
    double fx = px - X, fz = pz - Z;
    return (CELL(ha, X, Z) * (1 - fx) + CELL(ha, X + 1, Z) * fx) * (1 - fz) + (CELL(ha, X, Z + 1) * (1 - fx) + CELL(ha, X + 1, Z + 1) * fx) * fz;
}
static npos nu_at(int r, int x, int z) {                 /* a level-r vertex at its moved point */
    npos p;
    int s = 1 << r, ox = CELL(nox[r], x, z), oz = CELL(noz[r], x, z);
    p.x = x + ox * s / 16.0; p.z = z + oz * s / 16.0;
    if (ox || oz) {
        p.hg = nu_h(hgt, p.x, p.z);
        /* one ground a vertex: over the sea its true ground is the drawn one (the bilinear of the true ground
           dips under the sea by a cell that does, and its land triangles, drawn at hg, and its coast's, at hr,
           met apart: one-pixel holes at the shore, the sky through them) */
        p.hr = CELL(hraw, x, z) >= SEA ? p.hg : nu_h(hraw, p.x, p.z);
    }
    else { p.hr = CELL(hraw, x, z); p.hg = CELL(hgt, x, z); }
    return p;
}
static npos nu_slid(int r, int x, int z, int k) {        /* ... slid k/256 of the way to where level r + 1 has it */
    npos f = nu_at(r, x, z), c, e1, e2;
    int s = 1 << r, S = 2 * s, ox, oz;
    double t = k / 256.0;
    if (!k || r >= NLV - 1) return f;
    ox = (x & (S - 1)) != 0; oz = (z & (S - 1)) != 0;
    if (!ox && !oz) c = nu_at(r + 1, x, z);
    else {
        if (ox && !oz) { e1 = nu_at(r + 1, x - s, z); e2 = nu_at(r + 1, x + s, z); }
        else if (!ox && oz) { e1 = nu_at(r + 1, x, z - s); e2 = nu_at(r + 1, x, z + s); }
        else {
            int X = x - s, Z = z - s;
            if (nu_ad(r + 1, X, Z)) { e1 = nu_at(r + 1, X, Z); e2 = nu_at(r + 1, X + S, Z + S); }
            else { e1 = nu_at(r + 1, X + S, Z); e2 = nu_at(r + 1, X, Z + S); }
        }
        c.x = (e1.x + e2.x) / 2; c.z = (e1.z + e2.z) / 2; c.hr = (e1.hr + e2.hr) / 2; c.hg = (e1.hg + e2.hg) / 2;
    }
    f.x += (c.x - f.x) * t; f.z += (c.z - f.z) * t; f.hr += (c.hr - f.hr) * t; f.hg += (c.hg - f.hg) * t;
    return f;
}
static vtx nu_tf(const camera *c, const npos *p, double h) {
    return transform_q(c, (i64)llround(p->x * 256), (i64)llround(p->z * 256), (i64)llround(h * 256));
}
static void coarse_tri(int r, int mx, int mz, int *cx, int *cz);
/* a border triangle's material: the class with the most votes at its centroid (its corners where they are
   now), the votes slid from level r's to level r + 1's by its mean k; candidates its corners' classes and,
   in the slide, the coarse triangle's under it. 0: not a border (all one class) */
static int nu_label(int r, const int *cx, const int *cz, const int *kk, int mx, int mz, const npos *P, int *m) {
    int cand[6], nc = 0, k, j, best = -1, n4 = 0, n5 = 0, ccx[3], ccz[3], slide = r < NLV - 1 && (kk[0] | kk[1] | kk[2]);
    double px = (P[0].x + P[1].x + P[2].x) / 3, pz = (P[0].z + P[1].z + P[2].z) / 3, t = (kk[0] + kk[1] + kk[2]) / 768.0, bv = -1;
    for (k = 0; k < 3; k++) cand[nc++] = CELL(ncl[r], cx[k], cz[k]);
    if (slide) { coarse_tri(r, mx, mz, ccx, ccz); for (k = 0; k < 3; k++) cand[nc++] = CELL(ncl[r + 1], ccx[k], ccz[k]); }
    for (k = 1; k < nc && cand[k] == cand[0]; k++) ;
    if (k == nc) return 0;
    for (k = 0; k < nc; k++) {
        double v;
        for (j = 0; j < k; j++) if (cand[j] == cand[k]) break;
        if (j < k) continue;
        v = nu_v(r, px, pz, cand[k]);
        if (slide) v += (nu_v(r + 1, px, pz, cand[k]) - v) * t;
        if (v > bv) { bv = v; best = cand[k]; }
    }
    if (best == 4) {                                     /* the grass: the shade most of its corners have */
        for (k = 0; k < 3; k++) {
            int g = slide && t >= 0.5 ? CELL(vm1[r + 1], ccx[k], ccz[k]) : CELL(vm1[r], cx[k], cz[k]);
            n4 += g == 4; n5 += g == 5;
        }
        if (n5 > n4) best = 5;
    }
    if (best == 7) {                                     /* the forest's floor: its shade most of its corners have */
        for (k = 0; k < 3; k++) {
            int g = slide && t >= 0.5 ? CELL(matL[r + 1], ccx[k], ccz[k]) : CELL(matL[r], cx[k], cz[k]);
            n4 += g == 7; n5 += g == 8;
        }
        if (n5 > n4) best = 8;
    }
    *m = best;
    return 1;
}
static void grid_tri0(const camera *c, int ax, int az, int bx, int bz, int qx, int qz, int s, stats *st);
static void grid_tri(const camera *c, int ax, int az, int bx, int bz, int qx, int qz, int s, stats *st) {
    cur_src.r = s == 1 ? 0 : s == 2 ? 1 : s == 4 ? 2 : 3;   /* (the editor's pick) */
    cur_src.x[0] = ax; cur_src.z[0] = az; cur_src.x[1] = bx; cur_src.z[1] = bz; cur_src.x[2] = qx; cur_src.z[2] = qz;
    cur_iw = iwat && (iw_at(ax, az) || iw_at(bx, bz) || iw_at(qx, qz));
    cur_land = 1; grid_tri0(c, ax, az, bx, bz, qx, qz, s, st); cur_land = 0;
    cur_iw = 0;
    cur_src.r = -1;
}
static void grid_tri0(const camera *c, int ax, int az, int bx, int bz, int qx, int qz, int s, stats *st) {
    int t, mx, mz, x0, z0, m, l, r = s == 1 ? 0 : s == 2 ? 1 : s == 4 ? 2 : 3, mbw[3] = { 0, 0, 0 }, mbon = 0, lkind, below3 = 0;
    int nud = opt_nudge, nub = 0, nub_m = 0, nk[3] = { 0, 0, 0 };   /* -nudge: the vertices moved; a border triangle */
    npos P[3];
    i64 cr = (i64)(bx - ax) * (qz - az) - (i64)(bz - az) * (qx - ax);
#define MBSET() do { if (mbon) { va.mw = mbw[0]; vb.mw = mbw[1]; vq.mw = mbw[2]; } } while (0)
#define LTSET(A, B, Q) do { if (opt_gouraud) { va.lt = (A) * 256; vb.lt = (B) * 256; vq.lt = (Q) * 256; } } while (0)
#define LTK(K) LTSET(vl(r, ax, az, K), vl(r, bx, bz, K), vl(r, qx, qz, K))
    vtx va, vb, vq;
    if (cr > 0) { t = bx; bx = qx; qx = t; t = bz; bz = qz; qz = t; }
    mx = ax + bx + qx; mz = az + bz + qz;                 /* 3 x the centroid */
    x0 = (mx >= 0 ? mx / 3 : -((-mx + 2) / 3)) & ~(s - 1);   /* floor, then to the s grid */
    z0 = (mz >= 0 ? mz / 3 : -((-mz + 2) / 3)) & ~(s - 1);
    /* One rule for the colours at every level and in the slide, so a coast
     * looks the same whichever level draws it: LM, the level's material (the
     * vertices' at the finest, the quad's two-material mix coarser, the next
     * level's past halfway in the slide); ground above the sea takes LM with
     * water turned to sand, the sea takes LM with land turned to shallow
     * water. The ground's light is the sand's (flat) when LM is mostly water,
     * else the slope's. */
    tri_ml(r, ax, az, bx, bz, qx, qz, x0, z0, &m, &l);
    lkind = (m & 15) <= 2 ? 2 : 0;                       /* (tri_ml's: the open sea flat) */
    if (opt_mix && r) m = quad_mix(r, x0, z0, mx, mz);
    if (opt_matblend) {                                  /* the pair and each corner's share of B, at this level */
        int cx[3] = { ax, bx, qx }, cz[3] = { az, bz, qz }, A, B, k;
        mb_pair(r, cx, cz, &A, &B);
        for (k = 0; k < 3; k++) mbw[k] = mb_share(r, cx[k], cz[k], B) * 256;
        m = A == B ? A : A | B << 4 | 8 << 8;            /* (f: any non-zero, so the coast's remap keeps both) */
        mbon = 1;
    }
    if (nud) {   /* -nudge: the corners where they are (slid, in the slide); a border triangle solid */
        int cx[3] = { ax, bx, qx }, cz[3] = { az, bz, qz }, k;
        if (opt_morph && r < nrings - 1) for (k = 0; k < 3; k++) nk[k] = morph_k(c, r, cx[k], cz[k]);
        for (k = 0; k < 3; k++) P[k] = nu_slid(r, cx[k], cz[k], nk[k]);
        if (nu_label(r, cx, cz, nk, mx, mz, P, &nub_m)) { m = nub_m; mbon = 0; nub = 1; }
    }
    if (!r) {   /* the editor's: a triangle's own material, solid (as a border triangle) */
        int om = tri_override(ax, az, bx, bz, qx, qz);
        if (om) { m = nub_m = om; mbon = 0; nub = 1; }
    }
    if (opt_morph && r < nrings - 1) {
        int ka = morph_k(c, r, ax, az), kb = morph_k(c, r, bx, bz), kq = morph_k(c, r, qx, qz);
        if (ka | kb | kq) {
            /* in the slide: the true ground (below the sea too) slides, and the
             * flat sea goes over wherever it dips under, as the coarse level
             * draws its coasts; so the shoreline slides with the rest */
            int ha, hb, hq, la, lb, lq, sea8 = SEA * 256, lo, hi, kind;
            /* past halfway the triangle takes the coarse level's colours (its quad's
             * mix there): a triangle at a time, as the camera moves, not a strip at once */
            if (opt_mix && ka + kb + kq >= 3 * 128) m = quad_mix(r + 1, x0 & ~(2 * s - 1), z0 & ~(2 * s - 1), mx, mz);
            if (opt_matblend && (opt_mbswitch ? ka + kb + kq >= 3 * 128 : 1) && !nub) {   /* (-nudge: a border triangle stays solid) */
                /* in the slide: the coarse triangle's pair, and each vertex's share of B slid
                 * from its own level's to the coarse level's by the vertex's own k, as its
                 * height is, so the border softens with distance instead of switching a
                 * triangle at a time (-mbswitch: the switch at halfway, the old way) */
                int ccx[3], ccz[3], fx[3] = { ax, bx, qx }, fz[3] = { az, bz, qz }, kk[3] = { ka, kb, kq }, A, B, k;
                coarse_tri(r, mx, mz, ccx, ccz);
                mb_pair(r + 1, ccx, ccz, &A, &B);
                for (k = 0; k < 3; k++) {
                    int wc = mb_share_coarse(r, fx[k], fz[k], B) * 128, wf = mb_share(r, fx[k], fz[k], B) * 256;
                    mbw[k] = opt_mbswitch ? wc : wf + (((wc - wf) * kk[k]) >> 8);
                }
                m = A == B ? A : A | B << 4 | 8 << 8;
            }
            if (nub) { m = nub_m; mbon = 0; }
            kind = (m & 15) <= 2 ? (cur_iw ? 2 : 1) : 0;
            morph_v(hraw, r, ax, az, ka, kind, &ha, &la);
            morph_v(hraw, r, bx, bz, kb, kind, &hb, &lb);
            morph_v(hraw, r, qx, qz, kq, kind, &hq, &lq);
            if (nud) { ha = (int)lrint(P[0].hr * 256); hb = (int)lrint(P[1].hr * 256); hq = (int)lrint(P[2].hr * 256); }
            lo = ha < hb ? ha : hb; lo = lo < hq ? lo : hq;
            hi = ha > hb ? ha : hb; hi = hi > hq ? hi : hq;
            if (!opt_water || hi >= sea8) {
                if (nud) { va = nu_tf(c, &P[0], P[0].hr); vb = nu_tf(c, &P[1], P[1].hr); vq = nu_tf(c, &P[2], P[2].hr); }
                else { va = transform8(c, ax, az, ha); vb = transform8(c, bx, bz, hb); vq = transform8(c, qx, qz, hq); }
                MBSET(); LTSET(la, lb, lq);
                triangle(&va, &vb, &vq, sandify(m), ((la + lb + lq) * 171) >> 9, st);
            }
            if (opt_water && lo < sea8) {
                if (nud) { va = nu_tf(c, &P[0], SEA); vb = nu_tf(c, &P[1], SEA); vq = nu_tf(c, &P[2], SEA); }
                else { va = transform(c, ax, az, SEA); vb = transform(c, bx, bz, SEA); vq = transform(c, qx, qz, SEA); }
                MBSET(); LTK(2);
                cur_sea = 1; triangle(&va, &vb, &vq, waterify(m), tri_l(r, ax, az, bx, bz, qx, qz, 2), st); cur_sea = 0;
            }
            return;
        }
    }
    {   /* the coast: a triangle with corners both sides of the sea is drawn
         * twice, the ground at its true heights (as land) and the sea flat
         * over it; the Z test cuts the shoreline where the ground crosses
         * the sea, along the triangle, not along the grid */
        int below = (CELL(hraw, ax, az) < SEA) + (CELL(hraw, bx, bz) < SEA) + (CELL(hraw, qx, qz) < SEA);
        if (nud) below = (P[0].hr < SEA) + (P[1].hr < SEA) + (P[2].hr < SEA);   /* (-nudge: by the moved ground: a moved vertex can cross the sea's level) */
        if (opt_water && below && below < 3) {
            va = transform(c, ax, az, CELL(hraw, ax, az));
            vb = transform(c, bx, bz, CELL(hraw, bx, bz));
            vq = transform(c, qx, qz, CELL(hraw, qx, qz));
            if (nud) { va = nu_tf(c, &P[0], P[0].hr); vb = nu_tf(c, &P[1], P[1].hr); vq = nu_tf(c, &P[2], P[2].hr); }
            MBSET(); LTK((m & 15) <= 2 ? 1 : 0);
            triangle(&va, &vb, &vq, sandify(m), tri_l(r, ax, az, bx, bz, qx, qz, (m & 15) <= 2 ? 1 : 0), st);
            va = transform(c, ax, az, SEA);
            vb = transform(c, bx, bz, SEA);
            vq = transform(c, qx, qz, SEA);
            if (nud) { va = nu_tf(c, &P[0], SEA); vb = nu_tf(c, &P[1], SEA); vq = nu_tf(c, &P[2], SEA); }
            MBSET(); LTK(2);
            cur_sea = 1; triangle(&va, &vb, &vq, waterify(m), tri_l(r, ax, az, bx, bz, qx, qz, 2), st); cur_sea = 0;
            return;
        }
        if (opt_water && below == 3) m = waterify(m), l = tri_l(r, ax, az, bx, bz, qx, qz, 2), lkind = 2, below3 = 1;
        else if (opt_water) { lkind = (m & 15) <= 2 ? (cur_iw ? 2 : 1) : 0; l = tri_l(r, ax, az, bx, bz, qx, qz, lkind); m = sandify(m); }
    }
    if (opt_qlight && opt_mix && r) l = CELL(qshd[r], x0, z0);
    va = transform(c, ax, az, CELL(hgt, ax, az));
    vb = transform(c, bx, bz, CELL(hgt, bx, bz));
    vq = transform(c, qx, qz, CELL(hgt, qx, qz));
    if (nud && below3) { va = nu_tf(c, &P[0], SEA); vb = nu_tf(c, &P[1], SEA); vq = nu_tf(c, &P[2], SEA); }   /* (the open sea flat, as the coast's: hg by a shore isn't) */
    else if (nud) { va = nu_tf(c, &P[0], P[0].hr); vb = nu_tf(c, &P[1], P[1].hr); vq = nu_tf(c, &P[2], P[2].hr); }   /* (one ground a vertex, as the coast's) */
    MBSET();
    if (!(opt_qlight && opt_mix && r)) LTK(lkind);
    cur_sea = opt_water && below3;                       /* the open sea */
    if (!below3 && ((cur_iw && (m & 15) <= 2 && (m & 15)) || (opt_volcano && ((m & 15) == 11 || (m & 15) == 13)))) {   /* a river, a lava flow: it runs downhill */
        double fx[3] = { ax, bx, qx }, fz[3] = { az, bz, qz }, fh[3] = { CELL(hgt, ax, az), CELL(hgt, bx, bz), CELL(hgt, qx, qz) };
        if (flow_cell(c, (fx[0] + fx[1] + fx[2]) / 3, (fz[0] + fz[1] + fz[2]) / 3, (fh[0] + fh[1] + fh[2]) / 3)) {   /* (its cell's flow: a pool's still) */
            if (is_lava(m & 15)) { cur_fsp = LAVA_SLOW(cur_fsp); cur_flow = 3; }
            m = flow_mat(m & 15); va.mw = vb.mw = vq.mw = (m >> 8) * 256;
        }
    }
    triangle(&va, &vb, &vq, m, l, st);
    cur_sea = 0; cur_flow = 0;
#undef MBSET
#undef LTSET
#undef LTK
}

/* ---- geomorphing ----
 * A ring's quads change to the next ring's when the rings step: shape,
 * light and colour all at once, a strip at a time. Instead, toward a ring's
 * outer edge each vertex slides (by its distance from the camera itself,
 * not the snapped ring centre, so it moves smoothly) to where the coarser
 * level puts it: a vertex on the coarse grid stays; one on a coarse side
 * goes to the mean of that side's two ends; one at a coarse quad's centre
 * to the mean of the ends of the diagonal that quad is split along. Full
 * before the edge's last 4 + 2s cells (the 4 the ring jumps, the 2s of its
 * band), so when it steps, nothing on the screen moves. Per vertex: a
 * distance, two extra heights, a multiply. */
static int opt_morph = 1;
static int MORPH_W[3] = { 10, 24, 40 };                  /* the slide's width, cells (rings 0, 1, 2) */

static int diag_ad(int r, int x, int z, int s) {         /* the quad at (x, z), step s, split a-d? (gather's rule) */
    if (opt_nudge) return nu_ad(r, x, z);                /* (-nudge's: a diagonal that doesn't cross a border) */
    return opt_tri && CELL(matL[r], x, z) == CELL(matL[r], x + s, z + s) && CELL(matL[r], x + s, z) != CELL(matL[r], x, z + s);
}

/* ---- keeping a material border's shape in the coarse rings (two ways, to compare) ----
 * The quad mix (qmix) spreads a quad's two materials evenly over the whole quad, so a
 * clean snow/rock border becomes one evenly dithered square far off and two solid
 * triangles close up.
 *
 * -halfmix: the mix baked per triangle half (the half each side of the diagonal the quad
 *   is drawn with; a cell on the diagonal counts half to each). A triangle takes its
 *   half's; in the slide, the coarse half its centroid lies in. No new hardware: the
 *   table doubles.
 *
 * -matblend: per vertex, at each level, the commonest material of the s x s cells round
 *   it, the next, and the next's share (16ths). A triangle takes one pair (A: the
 *   material two corners share, else the first's; B: the commonest other one among its
 *   corners' two), and each corner's share of B; the share is interpolated across the
 *   triangle as a plane (as the opacity is) and a pixel is B where it beats the pattern.
 *   The border keeps its line, dithered only along it. In the slide past halfway, the
 *   coarse triangle's pair, and at each fine vertex the coarse corners' shares the way
 *   its height is taken (its coarse side's ends, or its quad's diagonal's). Hardware:
 *   one more plane a triangle and a compare a pixel, on the opacity's datapath; per
 *   vertex 2 more bytes a level. */
static int opt_halfmix = 0, opt_matblend = 1;   /* the material blend is the default (-nomatblend: the quad mix) */
static uint16_t qmixh[NLV][GN * GN][2];

/* -mbsoft W (John, 2026-11-09: "popping around the coast to grass ... a sawtooth border"): every vertex's pair and
   share from at least a W x W window centred on it, at every level. The finest level had each vertex all one
   material (a hard edge, the blend's ramp a cell wide: a sawtooth on a diagonal coast) and each coarser level its
   own block's counts (softer, and the border elsewhere), so the border jumped as the ground changed level. With
   W 4 the border is the same soft dithered gradient, ~4 cells wide, wherever it's drawn up to ring 2 */
static int opt_mbsoft = 0, opt_mbfam = 0;          /* (-mbfam: below, with mb_pair) */
static void mix_maps(void) {
    int r, x, z, i, j, k;
    for (r = 0; r < NLV; r++) {
        int sz = 1 << r, W = sz > opt_mbsoft ? sz : opt_mbsoft, NW = W * W;
        for (z = rg_z0; z < rg_z1; z++)                  /* per vertex: the two commonest and the second's share */
            for (x = rg_x0; x < rg_x1; x++) {
                int cnt[16] = { 0 }, m1 = CELL(matL[r], x, z), m2 = -1, sum = 0, ng = 0;
                int fgr = opt_grassbake && r <= 1 && !opt_nudge;   /* the near rings: a forest's floor is grass (below; -nudge: its own, its edge a line) */
                /* -mbfam: a vertex above the sea is drawn only as ground, where water is sand anyway (sandify), and
                   one below it as sea, where land is shallow water (waterify; its ground under the sea, sand): its
                   mix counted so, the coast's corners carry two materials, not water, sand and grass (a triangle
                   takes two, and each dropped a different one: John, 2026-11-10, a sawtooth of beach and grass) */
                int side = opt_mbfam && opt_water ? (CELL(hraw, x, z) >= SEA && !iw_at(x, z) ? 1 : 2) : 0;
                if (side) m1 = side == 1 ? (m1 <= 2 ? 3 : m1) : (m1 > 2 ? 2 : m1);
                for (j = -W / 2; j < W - W / 2; j++)      /* (the level's block; -mbsoft: at least W x W, centred) */
                    for (i = -W / 2; i < W - W / 2; i++) {
                        int cm = CELL(mat, x + i, z + j), sh = CELL(gshare, x + i, z + j);
                        if (fgr && CELL(fmask, x + i, z + j) && (cm == 7 || cm == 8)) { cm = 4; sh = 12; }
                        if (side == 1 && cm <= 2 && iw_at(x + i, z + j)) continue;   /* (inland water: not sand to the land by it) */
                        if (side) cm = side == 1 ? (cm <= 2 ? 3 : cm) : (cm > 2 ? 2 : cm);   /* -mbfam: the vertex's side of the sea */
                        if (opt_grassbake && cm == 4) { sum += sh; ng++; continue; }   /* -grassbake: the grass apart (below) */
                        cnt[cm]++;
                    }
                if (opt_grassbake && (m1 == 4 || (fgr && CELL(fmask, x, z) && (m1 == 7 || m1 == 8))))
                    m1 = ng && (sum + ng / 2) / ng >= 8 ? 5 : 4;   /* a grass vertex: the nearer of 4 and 5 to its share */
                if (ng) cnt[m1 == 4 || m1 == 5 ? m1 : (sum + ng / 2) / ng >= 8 ? 5 : 4] += ng;   /* the grass one material here */
                if ((!r && !opt_mbsoft) || opt_nudge) { memset(cnt, 0, sizeof cnt); cnt[m1] = 1; }   /* (-nudge: the borders are lines) */   /* the finest: the vertex's own cell, as matL[0] */
                for (k = 0; k < 16; k++) if (k != m1 && cnt[k] && (m2 < 0 || cnt[k] > cnt[m2])) m2 = k;
                CELL(vm1[r], x, z) = (uint8_t)m1;
                CELL(vm2[r], x, z) = (uint8_t)(m2 < 0 ? m1 : m2);
                CELL(vw[r], x, z) = (uint8_t)(m2 < 0 ? 0 : (cnt[m2] * 16 + NW / 2) / NW);
                if (opt_grassbake && ng == NW) {          /* all grass here: the pair (4, 5), the block's mean share of 5, */
                    int mean = (sum + NW / 2) / NW;      /*   the nearer one first: by a forest, whose pair is */
                    CELL(vm2[r], x, z) = (uint8_t)(m1 == 5 ? 4 : 5);   /* (forest, this one), the grass shows about its */
                    CELL(vw[r], x, z) = (uint8_t)(m1 == 5 ? 16 - mean : mean);   /* baked shade, not a light strip that came
                                                    and went with the level (John, 2026-11-09: popping at a forest edge) */
                }
            }
        if (!r) continue;
        for (z = rg_z0 & ~(sz - 1); z < rg_z1; z += sz)   /* per quad half */
            for (x = rg_x0 & ~(sz - 1); x < rg_x1; x += sz) {
                int c2[2][16] = { { 0 } }, h, ad = diag_ad(r, x, z, sz);
                for (j = 0; j < sz; j++)
                    for (i = 0; i < sz; i++) {
                        int m = CELL(mat, x + i, z + j), u = 2 * i + 1, v = 2 * j + 1, side;   /* centres x 2 */
                        side = ad ? (v > u ? 0 : v < u ? 1 : 2) : (u + v < 2 * sz ? 0 : u + v > 2 * sz ? 1 : 2);
                        if (side == 2) { c2[0][m] += 1; c2[1][m] += 1; }   /* on the diagonal: half to each (counted x 2) */
                        else c2[side][m] += 2;
                    }
                for (h = 0; h < 2; h++) {
                    int m1 = -1, m2 = -1, tot = 0, f;
                    for (k = 0; k < 16; k++) { tot += c2[h][k]; if (c2[h][k] && (m1 < 0 || c2[h][k] > c2[h][m1])) m1 = k; }
                    for (k = 0; k < 16; k++) if (k != m1 && c2[h][k] && (m2 < 0 || c2[h][k] > c2[h][m2])) m2 = k;
                    if (m2 < 0) m2 = m1;
                    f = m2 == m1 ? 0 : (c2[h][m2] * 16 + tot / 2) / tot;
                    qmixh[r][(z & (GN - 1)) * GN + (x & (GN - 1))][h] = (uint16_t)(m1 | m2 << 4 | f << 8);
                }
            }
    }
}

/* the mix a triangle at level r takes: its quad's, or with -halfmix its half's ((mx, mz) is 3 x its centroid) */
static int quad_mix(int r, int X, int Z, int mx, int mz) {
    int s = 1 << r, ad, u3, v3, h;
    if (!opt_halfmix) return CELL(qmix[r], X, Z);
    ad = diag_ad(r, X, Z, s);
    u3 = mx - 3 * X; v3 = mz - 3 * Z;
    h = ad ? (v3 > u3 ? 0 : 1) : (u3 + v3 < 3 * s ? 0 : 1);
    return qmixh[r][(Z & (GN - 1)) * GN + (X & (GN - 1))][h];
}

/* -matblend: a vertex's share of material B at level r (16ths) */
/* -mbfam (John, 2026-11-10: "two triangles in a quad area are not textured the same ... a sawtooth pattern of beach
   and grass"): -grassbake made the grass two materials (4, 5: its baked shade), so every border of grass had three
   meeting, and a triangle takes two: each dropped a different one, and a vertex could be sand in one triangle and
   grass in the next (5% of the vertices, measured; most at grass-shade-sand corners). A triangle with grass and
   something else takes the grass as one material, in the shade most of its corners' grass is, and a vertex's share
   of it is all its grass; the step left between two triangles is a grass shade, not grass against sand.
   The same for the water and the sand (1, 2, 3): the ground draws all three as sand, and the sea all as shallow
   water, but a triangle's pair told them apart, so below a steep shore one triangle of a quad took (rock, water),
   the next (rock, sand), and a rock corner's sand share showed in one and not the other: teeth of sand up the
   slope (John, 2026-11-10, coast1.png). With land in it, a triangle takes them as one, sand */
static int mb_gm;                                        /* (the last mb_pair merged: 1 the grass, 2 the water and sand) */
#define MB_G(m) (opt_mbfam && ((m) == 4 || (m) == 5))
#define MB_S(m) (opt_mbfam && opt_water && (m) >= 1 && (m) <= 3)
static int mb_share(int r, int x, int z, int B) {
    int a = CELL(vm1[r], x, z), b = CELL(vm2[r], x, z), w = CELL(vw[r], x, z);
    if ((mb_gm & 1) && MB_G(B)) return (MB_G(a) ? 16 - w : 0) + (MB_G(b) && b != a ? w : 0);
    if ((mb_gm & 2) && MB_S(B)) return (MB_S(a) ? 16 - w : 0) + (MB_S(b) && b != a ? w : 0);
    return a == B ? 16 - w : (b == B && b != a) ? w : 0;
}
/* the pair (A, B) for three corners at level r */
static void mb_pair(int r, const int *cx, const int *cz, int *A, int *B) {
    int m1[3], m2[3], w2[3], k, cnt[16] = { 0 }, best = -1, g = 0, t4 = 0, t5 = 0, sw = 0, so = 0;
    for (k = 0; k < 3; k++) { m1[k] = CELL(vm1[r], cx[k], cz[k]); m2[k] = CELL(vm2[r], cx[k], cz[k]); w2[k] = CELL(vw[r], cx[k], cz[k]); }
    mb_gm = 0;
    if (opt_mbfam) {                                     /* grass and something else: the grass one material */
        for (k = 0; k < 3; k++) {
            if (!MB_G(m1[k]) || (w2[k] && !MB_G(m2[k]))) g = 1;
            if (m1[k] == 4) t4 += 16 - w2[k]; else if (m1[k] == 5) t5 += 16 - w2[k];
            if (w2[k] && m2[k] != m1[k]) { if (m2[k] == 4) t4 += w2[k]; else if (m2[k] == 5) t5 += w2[k]; }
        }
        if (g && (t4 || t5)) {
            int tone = t5 > t4 ? 5 : 4;
            for (k = 0; k < 3; k++) { if (MB_G(m1[k])) m1[k] = tone; if (MB_G(m2[k])) m2[k] = tone; }
            mb_gm = 1;
        }
        for (k = 0; k < 3; k++) {                        /* the water and sand, with land: one material, sand */
            if (MB_S(m1[k]) || (w2[k] && MB_S(m2[k]))) sw = 1;
            if (!MB_S(m1[k]) || (w2[k] && !MB_S(m2[k]))) so = 1;
        }
        if (sw && so && !(iw_at(cx[0], cz[0]) || iw_at(cx[1], cz[1]) || iw_at(cx[2], cz[2]))) {   /* (not inland water's: no beach round it) */
            for (k = 0; k < 3; k++) { if (MB_S(m1[k])) m1[k] = 3; if (MB_S(m2[k])) m2[k] = 3; }
            mb_gm |= 2;
        }
    }
    *A = (m1[0] == m1[1] || m1[0] == m1[2]) ? m1[0] : (m1[1] == m1[2] ? m1[1] : m1[0]);
    for (k = 0; k < 3; k++) {
        if (m1[k] != *A) cnt[m1[k]] += 2;
        if (w2[k] && m2[k] != *A) cnt[m2[k]] += 1;
    }
    for (k = 0; k < 16; k++) if (cnt[k] && (best < 0 || cnt[k] > cnt[best])) best = k;
    *B = best < 0 ? *A : best;
}
/* a fine vertex's share of B as the coarse level r + 1 has it (the morph's ends) */
static int mb_share_coarse(int r, int x, int z, int B) {
    int s = 1 << r, S = 2 * s, ox = (x & (S - 1)) != 0, oz = (z & (S - 1)) != 0;
    if (!ox && !oz) return mb_share(r + 1, x, z, B) * 2;   /* (x 2: halved by the caller with the means) */
    if (ox && !oz) return mb_share(r + 1, x - s, z, B) + mb_share(r + 1, x + s, z, B);
    if (!ox && oz) return mb_share(r + 1, x, z - s, B) + mb_share(r + 1, x, z + s, B);
    {
        int X = x - s, Z = z - s;
        if (diag_ad(r + 1, X, Z, S)) return mb_share(r + 1, X, Z, B) + mb_share(r + 1, X + S, Z + S, B);
        return mb_share(r + 1, X + S, Z, B) + mb_share(r + 1, X, Z + S, B);
    }
}
/* the coarse triangle (level r + 1) under the centroid (mx, mz = 3 x it): its corners */
static void coarse_tri(int r, int mx, int mz, int *cx, int *cz) {
    int s = 2 << r, X = (mx >= 0 ? mx / 3 : -((-mx + 2) / 3)) & ~(s - 1), Z = (mz >= 0 ? mz / 3 : -((-mz + 2) / 3)) & ~(s - 1);
    int ad = diag_ad(r + 1, X, Z, s), u3 = mx - 3 * X, v3 = mz - 3 * Z;
    int ax = X, az = Z, bx = X + s, bz = Z, ccx = X, ccz = Z + s, dx = X + s, dz = Z + s;
    if (ad) {
        if (v3 > u3) { cx[0] = ax; cz[0] = az; cx[1] = ccx; cz[1] = ccz; cx[2] = dx; cz[2] = dz; }
        else         { cx[0] = ax; cz[0] = az; cx[1] = dx; cz[1] = dz; cx[2] = bx; cz[2] = bz; }
    } else {
        if (u3 + v3 < 3 * s) { cx[0] = ax; cz[0] = az; cx[1] = ccx; cz[1] = ccz; cx[2] = bx; cz[2] = bz; }
        else                 { cx[0] = bx; cz[0] = bz; cx[1] = ccx; cz[1] = ccz; cx[2] = dx; cz[2] = dz; }
    }
}

static int morph_k(const camera *c, int r, int x, int z) {   /* 0..256 */
    int s = 1 << r;
    i64 dx = (i64)x * 256 - (ring_on ? ring_x : c->x), dz = (i64)z * 256 - (ring_on ? ring_z : c->z), d;
    i64 full = (i64)(RING_OUT[r] - (r == 2 ? 8 : 4) - 2 * s) * 256, start = full - (i64)MORPH_W[r] * 256;
    if (dx < 0) dx = -dx;
    if (dz < 0) dz = -dz;
    d = (dx > dz ? dx : dz) + opt_kshift;                 /* (opt_kshift: the slide as if from a camera moved, for kpops) */
    if (d <= start) return 0;
    if (d >= full) return 256;
    return (int)((d - start) * 256 / (full - start));
}

static int vl_lit(int r, int x, int z, int kind) {
    if (opt_sun) return vlight(r, x, z, kind);
    return (kind == 1 ? 30 : kind == 2 ? 22 : CELL(shdL[r], x, z)) + PLV(x, z);   /* baked: sand and sea flat, as the bake */
}

static int vl(int r, int x, int z, int kind) {
    if (vo_lava(x, z)) return 0;                         /* lava takes no light: its colour as it is, day and night */
    if (opt_flatground && kind != 2) {
        if (kind == 0 && FG_DULL(CELL(matL[r], x, z))) return FG_DULLED(vl_lit(r, x, z, kind));
        return opt_flatlevel + PLV(x, z);
    }
    return vl_lit(r, x, z, kind);
}

/* a vertex at level r slid k/256 of the way to level r + 1: its height x 256 and light */
static void morph_v(const uint8_t *ha, int r, int x, int z, int k, int kind, int *h8, int *l) {
    int s = 1 << r, S = 2 * s, ox = (x & (S - 1)) != 0, oz = (z & (S - 1)) != 0;
    int x1 = x, z1 = z, x2 = x, z2 = z, h = CELL(ha, x, z), lf = vl(r, x, z, kind), hc8, lc;
    if (ox && !oz) { x1 = x - s; x2 = x + s; }
    else if (!ox && oz) { z1 = z - s; z2 = z + s; }
    else if (ox && oz) {
        int X = x - s, Z = z - s;
        if (diag_ad(r + 1, X, Z, S)) { x1 = X; z1 = Z; x2 = X + S; z2 = Z + S; }
        else { x1 = X + S; z1 = Z; x2 = X; z2 = Z + S; }
    }
    hc8 = (CELL(ha, x1, z1) + CELL(ha, x2, z2)) * 128;
    lc = (ox || oz) ? (vl(r + 1, x1, z1, kind) + vl(r + 1, x2, z2, kind) + 1) >> 1 : vl(r + 1, x, z, kind);
    *h8 = h * 256 + (((hc8 - h * 256) * k) >> 8);
    *l = lf + (((lc - lf) * k + 128) >> 8);
}

/* a 2s x 2s block at (x0, z0), fanned from its centre; a side whose flag
 * is set (on the coarser ring's edge) skips its middle vertex */
static void block(const camera *c, int x0, int z0, int s, int south, int east, int north, int west, stats *st) {
    int px[8], pz[8], keep[8], i, j, n = 0, cx = x0 + s, cz = z0 + s;
    int qx[8], qz[8];
    /* the perimeter, corners and mid-sides, in order */
    px[0] = x0;         pz[0] = z0;         keep[0] = 1;
    px[1] = x0 + s;     pz[1] = z0;         keep[1] = !south;
    px[2] = x0 + 2 * s; pz[2] = z0;         keep[2] = 1;
    px[3] = x0 + 2 * s; pz[3] = z0 + s;     keep[3] = !east;
    px[4] = x0 + 2 * s; pz[4] = z0 + 2 * s; keep[4] = 1;
    px[5] = x0 + s;     pz[5] = z0 + 2 * s; keep[5] = !north;
    px[6] = x0;         pz[6] = z0 + 2 * s; keep[6] = 1;
    px[7] = x0;         pz[7] = z0 + s;     keep[7] = !west;
    for (i = 0; i < 8; i++) if (keep[i]) { qx[n] = px[i]; qz[n] = pz[i]; n++; }
    for (i = 0; i < n; i++) {
        j = (i + 1) % n;
        grid_tri(c, qx[i], qz[i], qx[j], qz[j], cx, cz, s, st);
    }
}
/* (the rings: declared with the morph, above) */

/* ---- block culling ----
 * Each level's grid is cut into blocks of 8 x 8 quads (8s cells a side),
 * each with its lowest and highest vertex baked (bmin, bmax: a table, as
 * the SRAM copies are). Before a ring's quads are fetched, every block it
 * touches is tested as a box: the 8 corners through the same rotation as a
 * vertex, out if all 8 are behind the near plane or past one screen edge.
 * The world's curve isn't linear, so the box's height range is widened by
 * the least and most the curve drops anywhere over it. Conservative: a
 * culled block can't have put a pixel on the screen (`cull` checks it). */
#define CB      8                        /* quads a block side */
static uint8_t bmin[NLV][GN * GN / 64], bmax[NLV][GN * GN / 64];
static int opt_cull = 1, opt_cullbreak = 0;

static void cull_maps(void) {
    int r, bx, bz, i, j;
    for (r = 0; r < NLV; r++) {
        int w = CB << r, nb = GN / w;                 /* block side, cells; blocks a row */
        for (bz = 0; bz < nb; bz++)
            for (bx = 0; bx < nb; bx++) {
                int lo = 255, hi = 0;
                for (j = 0; j <= w; j++)              /* its vertices: both edges */
                    for (i = 0; i <= w; i++) {
                        int x = bx * w + i, z = bz * w + j;
                        if (CELL(hraw, x, z) < lo) lo = CELL(hraw, x, z);   /* the coast's ground goes below the sea */
                        if (CELL(hgt, x, z) > hi) hi = CELL(hgt, x, z);
                    }
                bmin[r][bz * nb + bx] = (uint8_t)lo;
                bmax[r][bz * nb + bx] = (uint8_t)(opt_cullbreak ? lo : hi);   /* -cullbreak: a flat box, must fail `cull` */
            }
    }
}

/* -nudge: a block's box widened to hold its vertices where they are moved (at their level and, for the slide,
   where the next level puts them): cells out from the block, and the heights there (baked, as the box) */
static uint8_t npad[NLV][GN * GN / 64], nbmin[NLV][GN * GN / 64], nbmax[NLV][GN * GN / 64];
static void nudge_bounds(void) {
    int r, bx, bz, i, j;
    for (r = 0; r < NLV; r++) {
        int w = CB << r, nb = GN / w, s = 1 << r;
        for (bz = (rg_z0 >> (3 + r)) - 1; bz <= ((rg_z1 - 1) >> (3 + r)) + 1; bz++)
            for (bx = (rg_x0 >> (3 + r)) - 1; bx <= ((rg_x1 - 1) >> (3 + r)) + 1; bx++) {
                int k = (bz & (nb - 1)) * nb + (bx & (nb - 1)), lo = 255, hi = 0;
                double d = 0;
                for (j = 0; j <= w; j += s)
                    for (i = 0; i <= w; i += s) {
                        int x = bx * w + i, z = bz * w + j, e;
                        for (e = 0; e < 2; e++) {
                            npos p = e ? nu_slid(r, x, z, 256) : nu_at(r, x, z);
                            double dd = fabs(p.x - x) > fabs(p.z - z) ? fabs(p.x - x) : fabs(p.z - z);
                            if (dd > d) d = dd;
                            if ((int)floor(p.hr) < lo) lo = (int)floor(p.hr);
                            if ((int)ceil(p.hg) > hi) hi = (int)ceil(p.hg);
                        }
                    }
                npad[r][k] = (uint8_t)ceil(d);
                nbmin[r][k] = (uint8_t)(lo < bmin[r][k] ? lo : bmin[r][k]);
                nbmax[r][k] = (uint8_t)(hi > bmax[r][k] ? hi : bmax[r][k]);
            }
    }
}

/* the box [X0, X1] x [Z0, Z1] cells, heights lo..hi: 1 if it is surely off the screen */
static int box_out(const camera *c, int X0, int X1, int Z0, int Z1, int lo, int hi) {
    i64 dx0 = (i64)X0 * 256 - c->x, dx1 = (i64)X1 * 256 - c->x;
    i64 dz0 = (i64)Z0 * 256 - c->z, dz1 = (i64)Z1 * 256 - c->z;
    i64 nx = dx0 > 0 ? dx0 : dx1 < 0 ? dx1 : 0, nz = dz0 > 0 ? dz0 : dz1 < 0 ? dz1 : 0;   /* the nearest point */
    i64 fx = -dx0 > dx1 ? dx0 : dx1, fz = -dz0 > dz1 ? dz0 : dz1;                         /* the farthest */
    i64 dy0 = (i64)lo * HS - c->y - curve_drop(fx * fx + fz * fz);
    i64 dy1 = (i64)hi * HS - c->y - curve_drop(nx * nx + nz * nz);
    i64 sy = sinq(c->yaw, cam_yf), cy = sinq(c->yaw + 256, cam_yf);
    i64 sp = sinq(c->pitch, cam_pf), cp = sinq(c->pitch + 256, cam_pf);
    i64 f = opt_focal, M = 64;                         /* a quarter cell for the transform's rounding */
    int k, out_n = 1, out_r = 1, out_l = 1, out_t = 1, out_b = 1;
    for (k = 0; k < 8; k++) {
        i64 dx = k & 1 ? dx1 : dx0, dz = k & 2 ? dz1 : dz0, dy = k & 4 ? dy1 : dy0;
        i64 x1 = (dx * cy - dz * sy) >> 14, z1 = (dx * sy + dz * cy) >> 14;
        i64 vx = x1, vy = (dy * cp + z1 * sp) >> 14, vz = (z1 * cp - dy * sp) >> 14;
        out_n &= vz < ZNEAR - M;
        out_r &= vx * f - 121 * vz > M * (f + 121);    /* past x = 240 (a pixel's margin) */
        out_l &= -vx * f - 121 * vz > M * (f + 121);
        out_t &= vy * f - (97 - band_y0) * vz > M * (f + 97);      /* above y = 0 (a pass: above its first row) */
        out_b &= -vy * f - (band_y1 - 95) * vz > M * (f + 97);     /* below 192 (a pass: below its last) */
    }
    return out_n | out_r | out_l | out_t | out_b;
}

/* ---- the clouds' geometry ----
 * A puff is a lumpy ball: 3 rings of 8 and two poles (48 faces), each
 * vertex's radius jittered, the bottom flattened. Clouds sit on a 16-cell
 * grid in the cover map's own space (so they drift with the wind), one
 * where the cover beats 150, 1 to 3 puffs by how much. Each is tested as a
 * box first (the terrain blocks' test); faces are lit by the sun (n . sun,
 * brighter than the ground: they scatter), the snow material, see-through
 * by the cover and thinner edge-on (|n . view|), each cloud its own
 * pattern offset. The mist: a 16-cell grid at MIST_Y, a/16 from the
 * moderate cover, thicker where it's seen at a grazing angle (far off, so
 * toward the horizon), the sky's colour, brighter. */
static void sun_q14(i64 cam_x, double *sv) {
    if (opt_sun && !opt_fixedlight) {
        double H = cam_hour(cam_x);
        if (opt_globe) { sun_at(H, cam_zq / 256.0, sv); return; }
        double ct = cos(opt_tilt * 2 * M_PI / 1024), st = sin(opt_tilt * 2 * M_PI / 1024);
        sv[0] = -sin(H * 2 * M_PI / 1024) * ct; sv[1] = cos(H * 2 * M_PI / 1024) * ct; sv[2] = -st;
    } else {
        double sl = sqrt(0.55 * 0.55 + 0.75 * 0.75 + 0.35 * 0.35);
        sv[0] = -0.55 / sl; sv[1] = 0.75 / sl; sv[2] = -0.35 / sl;
    }
}

#define PUFF_NEAR0 4.0                                  /* a puff's vertex this near the camera (cells): clear */
#define PUFF_NEAR1 16.0                                 /* this far: as it was */
#define PUFF_SKIN  6.0                                  /* the camera this near the puff's skin: thinning; at it or inside: gone */
/* ---- a cloud's puff as one scaled stamp (-cloudstamp; John, 2026-11-11: "make the clouds stamps. If we have
 * savings, we can make them start out farther away as well", then "Could we just scale the clouds with one
 * stamp?") ----
 * A puff was a lumpy ball, 48 see-through triangles. Now, past PUFF_NEAR1 + its size, one stamp scaled to it:
 * a rectangle on the screen at its middle, each pixel the stamp's texel under it (stepped, nearest). The stamp
 * (CS_W x its height, a byte a texel) is the puff's shape seen from the side (opt_cstampe 3: also from under
 * and above), made once by casting rays through the ball's shape (flattened to 0.6, flat a quarter under its
 * middle, lumpy round its outline, as the ball's vertices were). A texel holds the surface's direction across
 * the view (2 x 4 bits; 0 clear), not a light: at the draw its third part (toward the camera) is a table's,
 * the light is the sun on it (3 multiplies, the sun turned into the puff's view once a puff) and its
 * thinness the edge-on part, drawn where that beats the pattern as before. One depth (its middle's). A puff
 * the camera is near stays 3D, so flying into one still thins it away. Each puff flipped or not (its hash).
 * The core: the stamp in BRAM, a texel a pixel */
static int opt_cloudstamp = 0, opt_cstampe = 1;
#define CS_W 64
#define CS_SPAN 1.25                                     /* the stamp's half width, puff sizes (the lumps to 1.2) */
typedef struct { int h; double vtop, vbot; uint8_t *t; } cstamp_t;   /* h texel rows from vtop down to vbot (puff sizes) */
static cstamp_t cstamps[3];
static long cstamp_bytes;
static const double CS_E[3] = { -35, 0, 35 };            /* the views down (opt_cstampe 3; 1: the side's) */
typedef struct {
    double sx, sy, ppc, R;                       /* its middle on the screen (pixels), pixels a cell, its size (cells) */
    double sR, sU, sW;                           /* the sun in its view: along the screen's right, up, toward the camera */
    int x0, x1, y0, y1, iz, a0, pat, haze, flip, e, yclip;   /* yclip: past the land's edge, its rows under it hidden (the horizon in front) */
    double gain;
} cpuff_t;
static cpuff_t *cpuf; static int ncpuf, ccpuf;
static int *cpbin[RTX * RTY], ncpbin[RTX * RTY], ccpbin[RTX * RTY];
/* the stamp seen from e degrees down: rays through a puff of size 1, its lumps a fixed set */
static void cstamp_make(cstamp_t *S, double e) {
    double pe = e * M_PI / 180, D[3] = { 0, -sin(pe), cos(pe) }, Rv[3] = { 1, 0, 0 }, U[3], k[8], ppc = CS_W / (2 * CS_SPAN);
    int i, X, Y;
    U[0] = Rv[1] * D[2] - Rv[2] * D[1]; U[1] = Rv[2] * D[0] - Rv[0] * D[2]; U[2] = Rv[0] * D[1] - Rv[1] * D[0];
    if (U[1] < 0) for (i = 0; i < 3; i++) U[i] = -U[i];
    for (i = 0; i < 8; i++) k[i] = 0.8 + 0.4 * ((hash2(7 * 31 + 9 + i, 7) & 255) / 255.0);
    S->vtop = 1.2 * sqrt(0.36 * U[1] * U[1] + (1 - U[1] * U[1])) + 0.05;
    S->vbot = -S->vtop;
    S->h = (int)ceil((S->vtop - S->vbot) * ppc);
    S->t = calloc((size_t)CS_W * S->h, 1);
    cstamp_bytes += (long)CS_W * S->h;
    for (Y = 0; Y < S->h; Y++)
        for (X = 0; X < CS_W; X++) {
            double ox = (X + 0.5) / ppc - CS_SPAN, oy = S->vtop - (Y + 0.5) / ppc, q[3], th, fi, R, a, b, cc, disc, t, H[3], n[3], nl, nu, nv;
            int i0, iu, iv;
            for (i = 0; i < 3; i++) q[i] = ox * Rv[i] + oy * U[i];
            th = atan2(oy, ox); if (th < 0) th += 2 * M_PI;
            fi = th / (2 * M_PI) * 8; i0 = (int)fi; fi -= i0;
            R = k[i0 & 7] * (1 - fi) + k[(i0 + 1) & 7] * fi;
            a = D[0] * D[0] + D[1] * D[1] / 0.36 + D[2] * D[2];
            b = 2 * (q[0] * D[0] + q[1] * D[1] / 0.36 + q[2] * D[2]);
            cc = q[0] * q[0] + q[1] * q[1] / 0.36 + q[2] * q[2] - R * R;
            disc = b * b - 4 * a * cc;
            if (disc < 0) continue;
            t = (-b - sqrt(disc)) / (2 * a);
            for (i = 0; i < 3; i++) H[i] = q[i] + t * D[i];
            if (H[1] < -0.25) {                          /* under its flat bottom */
                double tp, Px, Pz;
                if (D[1] <= 1e-6) continue;
                tp = (-0.25 - q[1]) / D[1];
                Px = q[0] + tp * D[0]; Pz = q[2] + tp * D[2];
                if (Px * Px + 0.0625 / 0.36 + Pz * Pz > R * R) continue;
                n[0] = 0; n[1] = -1; n[2] = 0;
            } else { n[0] = H[0]; n[1] = H[1] / 0.36; n[2] = H[2]; }
            nl = sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]) + 1e-9;
            nu = (n[0] * Rv[0] + n[1] * Rv[1] + n[2] * Rv[2]) / nl;   /* across the view: right, up */
            nv = (n[0] * U[0] + n[1] * U[1] + n[2] * U[2]) / nl;
            iu = (int)lrint((nu + 1) * 7.5); iv = (int)lrint((nv + 1) * 7.5);
            iu = iu < 0 ? 0 : iu > 15 ? 15 : iu; iv = iv < 0 ? 0 : iv > 15 ? 15 : iv;
            {   /* (0 clear: a texel is its direction + 1, the last one folded onto its neighbour) */
                int w = iu << 4 | iv;
                S->t[Y * CS_W + X] = (uint8_t)((w == 255 ? 254 : w) + 1);
            }
        }
}
static void cpuffs_begin(void) {
    int i;
    if (!cstamps[0].t) {
        for (i = 0; i < opt_cstampe; i++) cstamp_make(&cstamps[i], opt_cstampe == 1 ? 0 : CS_E[i]);
        fprintf(stderr, "cloud stamps: %d, %ld bytes (%d texels wide, a byte a texel)\n", opt_cstampe, cstamp_bytes, CS_W);
    }
    ncpuf = 0;
    for (i = 0; i < RTX * RTY; i++) ncpbin[i] = 0;
}
/* the puff (px, pz Q8 cells, py height units, R cells): 1 drawn as a stamp, 0 can't (near: 3D) */
static int cpuff_add(const camera *c, double px, double pz, double py, double R, int seed, int a0, int pat, const double *sun, stats *st) {
    double dx = px / 256.0 - c->x / 256.0, dz = pz / 256.0 - c->z / 256.0, dy = py * HS / 256.0 - c->y / 256.0, dl, ul, D[3], Rv[3], U[3], e;
    vtx v = transform_q(c, (i64)px, (i64)pz, (i64)(py * 256));
    cpuff_t *P;
    const cstamp_t *S;
    int i, tx, ty;
    if (sqrt(dx * dx + dy * dy + dz * dz) < PUFF_NEAR1 + 2.5 * R || v.cz < ZNEAR) return 0;
    project(&v);
    if (ncpuf == ccpuf) { ccpuf = ccpuf ? ccpuf * 2 : 1024; cpuf = realloc(cpuf, sizeof *cpuf * ccpuf); }
    P = &cpuf[ncpuf];
    P->sx = v.x / 16.0; P->sy = v.y / 16.0;
    P->ppc = 256.0 * opt_focal / v.cz;
    P->R = R;
    dl = sqrt(dx * dx + dy * dy + dz * dz);
    D[0] = dx / dl; D[1] = dy / dl; D[2] = dz / dl;
    Rv[0] = sinq(c->yaw + 256, cam_yf) / 16384.0; Rv[1] = 0; Rv[2] = -sinq(c->yaw, cam_yf) / 16384.0;
    U[0] = Rv[1] * D[2] - Rv[2] * D[1]; U[1] = Rv[2] * D[0] - Rv[0] * D[2]; U[2] = Rv[0] * D[1] - Rv[1] * D[0];
    ul = sqrt(U[0] * U[0] + U[1] * U[1] + U[2] * U[2]);
    if (U[1] < 0) ul = -ul;
    for (i = 0; i < 3; i++) U[i] /= ul;
    P->sR = sun[0] * Rv[0] + sun[1] * Rv[1] + sun[2] * Rv[2];
    P->sU = sun[0] * U[0] + sun[1] * U[1] + sun[2] * U[2];
    P->sW = -(sun[0] * D[0] + sun[1] * D[1] + sun[2] * D[2]);
    e = asin(-D[1]) * 180 / M_PI;                       /* how far down it's seen (under it: less than 0) */
    P->e = opt_cstampe == 1 ? 0 : e < -17.5 ? 0 : e < 17.5 ? 1 : 2;
    S = &cstamps[P->e];
    P->flip = (int)((hash2(seed, 77) >> 3) & 1);
    P->x0 = (int)floor(P->sx - CS_SPAN * R * P->ppc); P->x1 = (int)ceil(P->sx + CS_SPAN * R * P->ppc);
    P->y0 = (int)floor(P->sy - S->vtop * R * P->ppc); P->y1 = (int)ceil(P->sy - S->vbot * R * P->ppc);
    if (P->x1 < 0 || P->x0 > SW - 1 || P->y1 < 0 || P->y0 > SH - 1) return 1;
    P->iz = v.iz;
    P->yclip = SH;
    if (dl > FALL_R0) {                                  /* past the land's edge: behind the horizon, where the land would hide it */
        double hd = sqrt(dx * dx + dz * dz) + 1e-9;
        vtx hv;
        sky_nofall = 0;
        hv = transform_q(c, c->x + (i64)(dx / hd * FALL_R0 * 256), c->z + (i64)(dz / hd * FALL_R0 * 256), (i64)(SEA + 2) * 256);
        sky_nofall = 1;
        if (hv.cz >= ZNEAR) { project(&hv); P->yclip = (int)floor(hv.y / 16.0); }
        if (P->yclip <= P->y0) return 1;                  /* (all of it under the horizon) */
    }
    P->a0 = a0; P->pat = pat;
    P->haze = (int)(((((i64)(3 * v.cz)) >> 8) * haze_k) >> 8);
    P->gain = sun_gain / 256.0;
    st->stamps++;
    for (ty = (P->y0 < 0 ? 0 : P->y0) / RT; ty <= (P->y1 > SH - 1 ? SH - 1 : P->y1) / RT; ty++)
        for (tx = (P->x0 < 0 ? 0 : P->x0) / RT; tx <= (P->x1 > SW - 1 ? SW - 1 : P->x1) / RT; tx++) {
            int b = ty * RTX + tx;
            if (band_rows && !((band_rows >> ty) & 1)) continue;
            if (ncpbin[b] == ccpbin[b]) { ccpbin[b] = ccpbin[b] ? ccpbin[b] * 2 : 256; cpbin[b] = realloc(cpbin[b], sizeof(int) * ccpbin[b]); }
            cpbin[b][ncpbin[b]++] = ncpuf;
            st->sbins++;
        }
    ncpuf++;
    return 1;
}
/* a pixel of a puff: its texel (scaled, nearest); 1 drawn, its light in *l; 0 clear */
static int cpuff_pixel(const cpuff_t *P, int x, int y, int *l) {
    const cstamp_t *S = &cstamps[P->e];
    double ppc = CS_W / (2 * CS_SPAN), u = (x + 0.5 - P->sx) / (P->R * P->ppc), v = (P->sy - (y + 0.5)) / (P->R * P->ppc);
    int X = (int)floor((u + CS_SPAN) * ppc), Y = (int)floor((S->vtop - v) * ppc), t, iu, iv;
    double nu, nv, nw, al, bb;
    if (y >= P->yclip) return 0;
    if (P->flip) X = CS_W - 1 - X;
    if (X < 0 || X >= CS_W || Y < 0 || Y >= S->h || !(t = S->t[Y * CS_W + X])) return 0;
    t -= 1;
    iu = t >> 4; iv = t & 15;
    nu = iu / 7.5 - 1; nv = iv / 7.5 - 1;
    if (P->flip) nu = -nu;
    nw = 1 - nu * nu - nv * nv; nw = nw > 0 ? sqrt(nw) : 0;   /* (the core: a table) */
    al = P->a0 * 256 * (0.15 + 0.85 * nw);
    if (al > 4095) al = 4095;
    if (al <= (opt_solid ? 7 : DTH(x + (P->pat >> 2), y + 3 * P->pat + 1)) * 256 + 128) return 0;
    bb = nu * P->sR + nv * P->sU + nw * P->sW;
    if (bb < 0) bb = 0;
    *l = (int)(14 + 30 * bb * P->gain);
    if (*l > 48) *l = 48;
    *l += P->haze;
    if (*l > 48) *l = 48;
    return 1;
}
static void puff(const camera *c, double px, double pz, double py, double R, int seed, int a0, int pat, const double *sun, stats *st) {
    /* px, pz Q8 cells; py height units; R cells */
    double vx[26], vy[26], vz[26];
    int i, j, n = 0, f[48][3], nf = 0;
    static const double LAT[3] = { -0.6, 0.0, 0.7 };
    double near_k;
    {   /* John, 2026-11-07: a puff thins away as the camera nears it, gone with the camera inside or at its
           skin (the on-foot camera, 16 cells over high ground, can be at the puffs' height): each vertex by
           its own distance (PUFF_NEAR0..PUFF_NEAR1 cells), the whole puff by the camera's depth into it */
        double dx = px / 256.0 - c->x / 256.0, dz = pz / 256.0 - c->z / 256.0, dy = py * HS / 256.0 - c->y / 256.0;
        double skin = sqrt(dx * dx + dy * dy / 0.36 + dz * dz) - R;   /* (the ball's flattened: y at 0.6) */
        near_k = skin <= 0 ? 0 : skin >= PUFF_SKIN ? 1 : skin / PUFF_SKIN;
        if (near_k <= 0) return;
    }
    if (opt_cloudstamp && cpuff_add(c, px, pz, py, R, seed, a0, pat, sun, st)) return;   /* -cloudstamp: far, a computed stamp */
    vx[n] = 0; vy[n] = -1; vz[n] = 0; n++;
    for (j = 0; j < 3; j++)
        for (i = 0; i < 8; i++) {
            double th = (i + (j & 1) * 0.5) * 2 * M_PI / 8;
            vx[n] = cos(LAT[j]) * cos(th); vy[n] = sin(LAT[j]); vz[n] = cos(LAT[j]) * sin(th); n++;
        }
    vx[n] = 0; vy[n] = 1; vz[n] = 0; n++;
    for (i = 0; i < n; i++) {                            /* lumpy, flat-bottomed */
        double k = 0.8 + 0.4 * ((hash2(seed * 31 + i, seed) & 255) / 255.0);
        vx[i] *= k; vz[i] *= k; vy[i] = vy[i] * k * 0.6;
        if (vy[i] < -0.25) vy[i] = -0.25;
    }
    for (i = 0; i < 8; i++) {                            /* faces, outward (checked by the normal below) */
        int a = 1 + i, b = 1 + (i + 1) % 8;
        f[nf][0] = 0; f[nf][1] = a; f[nf][2] = b; nf++;
        for (j = 0; j < 2; j++) {
            int r0 = 1 + 8 * j, r1 = 1 + 8 * (j + 1);
            int a0i = r0 + i, a1i = r0 + (i + 1) % 8, b0i = r1 + i, b1i = r1 + (i + 1) % 8;
            if (j == 0) { f[nf][0] = a0i; f[nf][1] = b0i; f[nf][2] = a1i; nf++; f[nf][0] = a1i; f[nf][1] = b0i; f[nf][2] = b1i; nf++; }
            else        { f[nf][0] = a0i; f[nf][1] = b0i; f[nf][2] = a1i; nf++; f[nf][0] = a1i; f[nf][1] = b0i; f[nf][2] = b1i; nf++; }
        }
        f[nf][0] = 17 + i; f[nf][1] = 25; f[nf][2] = 17 + (i + 1) % 8; nf++;
    }
    for (i = 0; i < nf; i++) {
        double ax = vx[f[i][0]], ay = vy[f[i][0]], az = vz[f[i][0]];
        double e1[3] = { vx[f[i][1]] - ax, vy[f[i][1]] - ay, vz[f[i][1]] - az };
        double e2[3] = { vx[f[i][2]] - ax, vy[f[i][2]] - ay, vz[f[i][2]] - az };
        double nx = e1[1] * e2[2] - e1[2] * e2[1], ny = e1[2] * e2[0] - e1[0] * e2[2], nz = e1[0] * e2[1] - e1[1] * e2[0];
        double nl = sqrt(nx * nx + ny * ny + nz * nz), cx3, cy3, cz3, vxv, vyv, vzv, vl2, cv, b;
        int k, a, l, ord[3];
        vtx v[3];
        if (nl < 1e-9) continue;
        nx /= nl; ny /= nl; nz /= nl;
        cx3 = (ax + vx[f[i][1]] + vx[f[i][2]]) / 3; cy3 = (ay + vy[f[i][1]] + vy[f[i][2]]) / 3; cz3 = (az + vz[f[i][1]] + vz[f[i][2]]) / 3;
        if (nx * cx3 + ny * cy3 + nz * cz3 < 0) { nx = -nx; ny = -ny; nz = -nz; ord[0] = 0; ord[1] = 2; ord[2] = 1; }
        else { ord[0] = 0; ord[1] = 1; ord[2] = 2; }
        /* view: from the camera to the face (cells) */
        vxv = px / 256.0 + cx3 * R - c->x / 256.0; vzv = pz / 256.0 + cz3 * R - c->z / 256.0;
        vyv = (py + cy3 * R * 256.0 / HS) * HS / 256.0 - c->y / 256.0;
        vl2 = sqrt(vxv * vxv + vyv * vyv + vzv * vzv) + 1e-9;
        cv = fabs(nx * vxv + ny * vyv + nz * vzv) / vl2;
        b = nx * sun[0] + ny * sun[1] + nz * sun[2];
        if (b < 0) b = 0;
        l = (int)(14 + 30 * b * (sun_gain / 256.0));
        if (l > 48) l = 48;
        (void)cv; (void)a; (void)vl2;
        cur_a = 16;
        cur_pat = pat;
        for (k = 0; k < 3; k++) {   /* opacity per vertex: thinner where its (ball) normal is edge-on */
            int vi = f[i][ord[k]];
            double wx = px / 256.0 + vx[vi] * R, wz = pz / 256.0 + vz[vi] * R, wy = (py * HS + vy[vi] * R * 256.0) / 256.0;
            double ex = wx - c->x / 256.0, ey = wy - c->y / 256.0, ez = wz - c->z / 256.0, el = sqrt(ex * ex + ey * ey + ez * ez) + 1e-9;
            double nn = sqrt(vx[vi] * vx[vi] + vy[vi] * vy[vi] / 0.36 + vz[vi] * vz[vi]) + 1e-9;
            double cvv = fabs((vx[vi] * ex + vy[vi] / 0.36 * ey + vz[vi] * ez) / nn / el);
            v[k] = transform_q(c, (i64)(wx * 256), (i64)(wz * 256), (i64)((py + vy[vi] * R * 256.0 / HS) * 256));
            v[k].al = (int)(a0 * 256 * (0.15 + 0.85 * cvv) * near_k * (el <= PUFF_NEAR0 ? 0 : el >= PUFF_NEAR1 ? 1 : (el - PUFF_NEAR0) / (PUFF_NEAR1 - PUFF_NEAR0)));
            if (v[k].al > 4095) v[k].al = 4095;
        }
        /* the face as wound, outward (ord): the one toward the camera survives the area test. It was
           passed (0, 2, 1) until 2026-11-07, as the models were, keeping the far faces (inside out: over
           a flight, the kept faces were the camera-facing ones 34% of the time, 65% wound this way, the
           rest off the screen) */
        triangle(&v[0], &v[1], &v[2], 12, l, st);
    }
}

static void sky_objects(const camera *c, stats *st) {
    double sun[3];
    i64 mx = c->x - wind_x, mz = c->z - wind_z;          /* the camera in the map's space, Q8 */
    int reach = (int)opt_cloudr + 16, gx0 = (int)((mx >> 8) - reach) >> 4, gz0 = (int)((mz >> 8) - reach) >> 4, gx, gz, gn = 2 * reach / 16 + 1;
    sun_q14(c->x, sun);
    cur_terr = 0;
    if (opt_cloudstamp) cpuffs_begin();
    sky_nofall = opt_cloudstamp;                         /* (the puffs past the fall: only stamps get there) */
    for (gz = gz0; gz <= gz0 + gn; gz++)
        for (gx = gx0; gx <= gx0 + gn; gx++) {
            uint32_t h = hash2(gx * 7 + 1000, gz * 13 + 2000);
            int cxm = gx * 16 + (int)(h & 15), czm = gz * 16 + (int)((h >> 4) & 15);   /* map space, cells */
            int cv = CELL(cov, cxm, czm), np, k;
            double R, dist, fade;
            i64 wx = (i64)cxm * 256 + wind_x, wz = (i64)czm * 256 + wind_z;   /* world, Q8 */
            i64 ddx = wx - c->x, ddz = wz - c->z;

            if (cv <= 110) continue;
            R = 4.0 + (cv - 110) / 20.0;
            dist = sqrt((double)ddx * ddx + (double)ddz * ddz) / 256.0;
            if (dist > opt_cloudr - 2 * R) continue;         /* the whole cloud clear of the fall (at 192; -cloudstamp: the reach) */
            fade = dist < opt_cloudr - opt_cloudfade - 2 * R ? 1.0 : (opt_cloudr - 2 * R - dist) / opt_cloudfade;   /* and thinning toward it, over opt_cloudfade cells */
            np = 1 + (cv - 110) / 30;
            if (np > 4) np = 4;
            if (opt_cull && box_out(c, (int)(wx >> 8) - (int)(2 * R) - 1, (int)(wx >> 8) + (int)(2 * R) + 2,
                                    (int)(wz >> 8) - (int)(2 * R) - 1, (int)(wz >> 8) + (int)(2 * R) + 2,
                                    CLOUD_Y - (int)(R * 256 / HS), CLOUD_Y + (int)(R * 256 / HS))) continue;
            for (k = 0; k < np; k++) {
                uint32_t q = hash2(gx * 5 + k * 97, gz * 3 + k * 61);
                double ox = k ? ((int)(q & 255) - 128) / 128.0 * R : 0, oz = k ? ((int)((q >> 8) & 255) - 128) / 128.0 * R : 0;
                double rr = k ? R * (0.6 + 0.3 * ((q >> 16) & 255) / 255.0) : R;
                int a0 = (int)((9 + (cv - 110) * 7 / 145) * fade + 0.5);
                puff(c, (double)wx + ox * 256, (double)wz + oz * 256, CLOUD_Y + (k ? rr * 3 : 0), rr, (int)(h ^ q), a0, (int)((h >> 8) & 15), sun, st);
            }
        }
    sky_nofall = 0;
    if (opt_mist) {   /* the mist sheet (its reach the clouds' up to 186: past it the fall) */
        double mist_r = opt_cloudr < 186 ? opt_cloudr : 186;
        int S = opt_mists, x0 = (int)(c->x >> 8) & ~(S - 1), z0 = (int)(c->z >> 8) & ~(S - 1), i, j, mr = (int)ceil(mist_r / S);
        double hd = fabs((double)MIST_Y * HS - (double)c->y) / 256.0 + 1;   /* cells between the eye and the sheet */

        for (j = -mr; j < mr; j++)
            for (i = -mr; i < mr; i++) {
                int qx = x0 + i * S, qz = z0 + j * S, t;
                for (t = 0; t < 2; t++) {
                    int px3[3], pz3[3], k, any = 0;
                    vtx v[3];
                    if (!t) { px3[0] = qx; pz3[0] = qz; px3[1] = qx + S; pz3[1] = qz; px3[2] = qx; pz3[2] = qz + S; }
                    else    { px3[0] = qx + S; pz3[0] = qz; px3[1] = qx + S; pz3[1] = qz + S; px3[2] = qx; pz3[2] = qz + S; }
                    cur_a = 16; cur_pat = 5;
                    for (k = 0; k < 3; k++) {   /* opacity per vertex: the moderate cover, more at a grazing look, none at the sheet's edge */
                        int cv = cover_at((i64)px3[k] * 256, (i64)pz3[k] * 256);
                        double m = (cv < 40 ? 0 : cv > 160 ? 120 : cv - 40) / 120.0;
                        double ddx = px3[k] - c->x / 256.0, ddz = pz3[k] - c->z / 256.0;
                        double d = sqrt(ddx * ddx + ddz * ddz), edge = d > mist_r - 1 ? 0 : d > mist_r - 66 ? (mist_r - 1 - d) / 65 : 1;   /* gone before the fall, thinning toward it */
                        double a = m * 5.0 * (0.4 + d / hd / 4.0) * edge;   /* up to 5/16 overhead */
                        if (a > 7) a = 7;
                        v[k] = transform_q(c, (i64)px3[k] * 256, (i64)pz3[k] * 256, (i64)MIST_Y * 256);
                        v[k].al = (int)(a * 256);
                        any |= v[k].al > opt_mistmin;   /* (-mistmin A: a triangle kept with a corner over it; 128 the dither's first step) */
                    }
                    if (!any) continue;
                    triangle(&v[0], &v[2], &v[1], 15, 34, st);   /* both sides: the back one is dropped by setup */
                    triangle(&v[0], &v[1], &v[2], 15, 34, st);
                }
            }
    }
    cur_a = 16; cur_pat = 0; cur_terr = 1;
}

/* ---- mesh sprites: an OAM for 3D models ----
 * A mesh: up to 64 vertices in 1/16 cells (int8, so +/-8 cells before the
 * scale), up to 96 faces, each 3 vertex numbers, a material and a baked
 * normal (Q6), wound outward. A sprite (16-20 bytes an entry, 64 of them):
 * the mesh, flags (shown, casts a shadow, sits on the ground), position
 * (x, z Q8 cells; y height x 256, or above the ground when it sits),
 * yaw/pitch/roll (1024ths), scale (Q4), and a velocity and turn rate the
 * core adds every frame, as the 2D actor engine moves sprites: walkers,
 * drifting things, circling things with no CPU. Per sprite a rotation
 * from the sine table (a few multiplies), then per vertex the rotation,
 * scale and offset and the terrain's transform; per face the normal
 * turned, n . sun lit with the exposure, and the terrain's shadow and the
 * clouds' where the sprite stands. A sprite is box-tested as the blocks.
 * Its shadow: each face turned toward the sun, laid along the sun onto the
 * ground (each corner draped at the ground's height where it lands), as
 * shadow triangles for the raster's second pass. */
#define MAXMV 64
#define MAXMF 96
typedef struct { int nv, nf, rad; int8_t v[MAXMV][3]; uint8_t f[MAXMF][3], fm[MAXMF]; int8_t fn[MAXMF][3]; } mesh;
typedef struct {
    uint8_t mesh, flags;                 /* MS_* */
    int32_t x, z, y;                     /* Q8 cells; height x 256 (above the ground with MS_GROUND) */
    uint16_t yaw, pitch, roll;           /* 1024ths */
    uint8_t scale;                       /* Q4, 16 = 1x */
    int16_t vx, vz, vy;                  /* a frame: Q8 cells, height x 256 */
    int8_t vyaw;                         /* a frame, 1024ths */
    int16_t fwd;                         /* a frame along its heading (its +x), Q8 cells: walk, sail */
    uint8_t opal;                        /* -objmock: its SNES sprite palette (4-7), 0 BG1 */
} msprite;
#define MS_SHOW   1
#define MS_SHADOW 2
#define MS_GROUND 4
static mesh meshes[16];
static int nmesh;
static msprite moam[64];
static int nmoam, opt_sprites = 0, opt_sshadow = 1, opt_sshadowbreak = 0, opt_sshadowfix = 2;   /* 2: march, 1: refine, 0: once */
static int opt_swf = 4, opt_swb = 3;                      /* the shadow pass's depth window: in front by iz >> F, behind by iz >> B */
static double swtri[8192][3][3];                          /* for the checks: this frame's sprite faces in the world, cells (x, height, z) */
static int nswtri;

static int mesh_vert(mesh *m, double x, double y, double z) {   /* cells, y up */
    int i;
    int8_t v[3] = { (int8_t)lrint(x * 16), (int8_t)lrint(y * 16), (int8_t)lrint(z * 16) };
    for (i = 0; i < m->nv; i++) if (!memcmp(m->v[i], v, 3)) return i;
    memcpy(m->v[m->nv], v, 3);
    return m->nv++;
}
/* a face, turned outward from (ox, oy, oz) (its part's centre), its normal baked */
static void mesh_face(mesh *m, int a, int b, int c, int mat, double ox, double oy, double oz) {
    double e1[3], e2[3], n[3], nl, cx, cy, cz;
    int k;
    for (k = 0; k < 3; k++) { e1[k] = (m->v[b][k] - m->v[a][k]) / 16.0; e2[k] = (m->v[c][k] - m->v[a][k]) / 16.0; }
    n[0] = e1[1] * e2[2] - e1[2] * e2[1]; n[1] = e1[2] * e2[0] - e1[0] * e2[2]; n[2] = e1[0] * e2[1] - e1[1] * e2[0];
    nl = sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
    if (nl < 1e-9) return;
    cx = (m->v[a][0] + m->v[b][0] + m->v[c][0]) / 48.0 - ox;
    cy = (m->v[a][1] + m->v[b][1] + m->v[c][1]) / 48.0 - oy;
    cz = (m->v[a][2] + m->v[b][2] + m->v[c][2]) / 48.0 - oz;
    if (n[0] * cx + n[1] * cy + n[2] * cz < 0) { int t = b; b = c; c = t; for (k = 0; k < 3; k++) n[k] = -n[k]; }
    m->f[m->nf][0] = (uint8_t)a; m->f[m->nf][1] = (uint8_t)b; m->f[m->nf][2] = (uint8_t)c;
    m->fm[m->nf] = (uint8_t)mat;
    for (k = 0; k < 3; k++) m->fn[m->nf][k] = (int8_t)lrint(n[k] / nl * 63);
    m->nf++;
}
/* a box (x0..x1, y0..y1, z0..z1 cells), and optionally a pyramid roof of height rh */
static void mesh_box(mesh *m, double x0, double x1, double y0, double y1, double z0, double z1, int mat, double rh, int rmat) {
    int v[8], i;
    double ox = (x0 + x1) / 2, oy = (y0 + y1) / 2, oz = (z0 + z1) / 2;
    if (mat == 11) mat = DROCK;                          /* dark rock: merged into dark forest */
    if (rmat == 11) rmat = DROCK;
    for (i = 0; i < 8; i++) v[i] = mesh_vert(m, i & 1 ? x1 : x0, i & 2 ? y1 : y0, i & 4 ? z1 : z0);
    mesh_face(m, v[0], v[1], v[5], mat, ox, oy, oz); mesh_face(m, v[0], v[5], v[4], mat, ox, oy, oz);   /* bottom */
    mesh_face(m, v[0], v[2], v[3], mat, ox, oy, oz); mesh_face(m, v[0], v[3], v[1], mat, ox, oy, oz);   /* z0 side */
    mesh_face(m, v[4], v[5], v[7], mat, ox, oy, oz); mesh_face(m, v[4], v[7], v[6], mat, ox, oy, oz);   /* z1 side */
    mesh_face(m, v[0], v[4], v[6], mat, ox, oy, oz); mesh_face(m, v[0], v[6], v[2], mat, ox, oy, oz);   /* x0 side */
    mesh_face(m, v[1], v[3], v[7], mat, ox, oy, oz); mesh_face(m, v[1], v[7], v[5], mat, ox, oy, oz);   /* x1 side */
    if (rh <= 0) { mesh_face(m, v[2], v[6], v[7], mat, ox, oy, oz); mesh_face(m, v[2], v[7], v[3], mat, ox, oy, oz); return; }
    {
        int t = mesh_vert(m, ox, y1 + rh, oz);
        double cy = y1 + rh / 3;
        mesh_face(m, v[2], v[3], t, rmat, ox, cy, oz); mesh_face(m, v[3], v[7], t, rmat, ox, cy, oz);
        mesh_face(m, v[7], v[6], t, rmat, ox, cy, oz); mesh_face(m, v[6], v[2], t, rmat, ox, cy, oz);
    }
}
static void mesh_radius(mesh *m) {
    int i, r = 0;
    for (i = 0; i < m->nv; i++) {
        int d = (int)ceil(sqrt((double)m->v[i][0] * m->v[i][0] + (double)m->v[i][1] * m->v[i][1] + (double)m->v[i][2] * m->v[i][2]));
        if (d > r) r = d;
    }
    m->rad = r;                          /* 1/16 cells */
}
/* the walker, stride -1, 0 or 1: the left leg that far forward (2/16 cell), the right back, the arms
   the other way; standing (0) the legs together under it. Built on the 1/16 grid the mesh stores. */
static void walker_mesh(mesh *m, int stride) {
    double L = stride * 2 / 16.0;
    mesh_box(m, -5 / 16.0, 5 / 16.0, 12 / 16.0, 22 / 16.0, -5 / 16.0, 5 / 16.0, 3, 0, 0);    /* the head */
    mesh_box(m, -3 / 16.0, 3 / 16.0, 5 / 16.0, 12 / 16.0, -4 / 16.0, 4 / 16.0, 14, 0, 0);    /* the body */
    mesh_box(m, L - 1 / 16.0, L + 1 / 16.0, 0, 5 / 16.0, -3 / 16.0, -1 / 16.0, 9, 0, 0);    /* the legs */
    mesh_box(m, -L - 1 / 16.0, -L + 1 / 16.0, 0, 5 / 16.0, 1 / 16.0, 3 / 16.0, 9, 0, 0);
    if (stride) {                                        /* the arms, swinging against the legs */
        mesh_box(m, -L - 1 / 16.0, -L + 1 / 16.0, 6 / 16.0, 11 / 16.0, -6 / 16.0, -4 / 16.0, 14, 0, 0);
        mesh_box(m, L - 1 / 16.0, L + 1 / 16.0, 6 / 16.0, 11 / 16.0, 4 / 16.0, 6 / 16.0, 14, 0, 0);
    } else {
        mesh_box(m, -1 / 16.0, 1 / 16.0, 6 / 16.0, 11 / 16.0, -6 / 16.0, -4 / 16.0, 14, 0, 0);
        mesh_box(m, -1 / 16.0, 1 / 16.0, 6 / 16.0, 11 / 16.0, 4 / 16.0, 6 / 16.0, 14, 0, 0);
    }
}
/* the hero (-objmock), the walker's shape in its own palette (4): skin, hair over the crown and back,
   the tunic, its trim on the arms, boots */
static void hero_mesh(mesh *m, int stride) {
    double L = stride * 2 / 16.0;
    mesh_box(m, -5 / 16.0, 5 / 16.0, 12 / 16.0, 21 / 16.0, -5 / 16.0, 5 / 16.0, 1, 0, 0);    /* the face */
    mesh_box(m, -6 / 16.0, 3 / 16.0, 19 / 16.0, 23 / 16.0, -6 / 16.0, 6 / 16.0, 2, 0, 0);    /* the hair */
    mesh_box(m, -3 / 16.0, 3 / 16.0, 5 / 16.0, 12 / 16.0, -4 / 16.0, 4 / 16.0, 3, 0, 0);     /* the tunic */
    mesh_box(m, L - 1 / 16.0, L + 1 / 16.0, 0, 5 / 16.0, -3 / 16.0, -1 / 16.0, 5, 0, 0);    /* the boots */
    mesh_box(m, -L - 1 / 16.0, -L + 1 / 16.0, 0, 5 / 16.0, 1 / 16.0, 3 / 16.0, 5, 0, 0);
    mesh_box(m, -L - 1 / 16.0, -L + 1 / 16.0, 6 / 16.0, 11 / 16.0, -6 / 16.0, -4 / 16.0, 4, 0, 0);   /* the arms */
    mesh_box(m, L - 1 / 16.0, L + 1 / 16.0, 6 / 16.0, 11 / 16.0, 4 / 16.0, 6 / 16.0, 4, 0, 0);
}
static void build_meshes(void) {
    mesh *m;
    /* 0: a town, super-deformed: houses with red roofs round a tower, ~5 cells across */
    m = &meshes[nmesh++]; memset(m, 0, sizeof *m);
    mesh_box(m, -0.5, 0.5, 0, 2.2, -0.5, 0.5, opt_sky || opt_merge ? 3 : 13, 1.0, 14);   /* the tower (walls: 13, the road's; sand with -sky -nomerge, 13 the sun's then) */
    mesh_box(m, 1.0, 2.2, 0, 0.9, -0.6, 0.6, opt_sky || opt_merge ? 3 : 13, 0.7, 14);
    mesh_box(m, -2.3, -1.0, 0, 0.9, -0.4, 0.7, opt_sky || opt_merge ? 3 : 13, 0.7, 14);
    mesh_box(m, -0.6, 0.6, 0, 0.8, 1.1, 2.2, opt_sky || opt_merge ? 3 : 13, 0.6, 14);
    mesh_box(m, -0.5, 0.7, 0, 0.8, -2.3, -1.1, opt_sky || opt_merge ? 3 : 13, 0.6, 14);
    mesh_radius(m);
    /* 1: a walker, super-deformed: big head, body, legs (~1.4 cells tall), facing its heading (+x):
       the legs side by side across it (it was built turned a quarter, walking sideways) */
    m = &meshes[nmesh++]; memset(m, 0, sizeof *m);
    walker_mesh(m, 0);
    mesh_radius(m);
    /* 2: an airship: a hull and an envelope over it (~6 cells long) */
    m = &meshes[nmesh++]; memset(m, 0, sizeof *m);
    mesh_box(m, -1.6, 1.6, 0, 0.6, -0.6, 0.6, 9, 0, 0);                  /* the hull */
    mesh_box(m, -2.8, 2.8, 1.3, 2.7, -1.0, 1.0, 12, 0.5, 12);            /* the envelope */
    mesh_box(m, 2.0, 3.2, 1.6, 2.4, -0.25, 0.25, 11, 0, 0);              /* the nose */
    mesh_box(m, -3.6, -2.6, 1.5, 3.0, -0.08, 0.08, 14, 0, 0);            /* the fin */
    mesh_radius(m);
    /* 3-6: the walker's stride (the walk animation: the walker's mesh + 2): legs apart, passing,
       apart the other way, passing (the leg coming through lifted), the arms swinging against them */
    {
        int k;
        for (k = 0; k < 4; k++) {
            m = &meshes[nmesh++]; memset(m, 0, sizeof *m);
            walker_mesh(m, k == 0 ? 1 : k == 2 ? -1 : 0);
            mesh_radius(m);
        }
    }
    /* -objmock's, in SNES sprite palettes (a face's material is the colour in its sprite's palette):
       7 the hero standing, 8-11 its stride (the hero's walk: its mesh + 1), 12 the airship, 13 a
       castle, 14 a windmill, 15 the windmill's sails (a child, spun by its roll) */
    {
        int k;
        m = &meshes[nmesh++]; memset(m, 0, sizeof *m); hero_mesh(m, 0); mesh_radius(m);
        for (k = 0; k < 4; k++) { m = &meshes[nmesh++]; memset(m, 0, sizeof *m); hero_mesh(m, k == 0 ? 1 : k == 2 ? -1 : 0); mesh_radius(m); }
    }
    m = &meshes[nmesh++]; memset(m, 0, sizeof *m);       /* 12: the airship */
    mesh_box(m, -1.6, 1.6, 0.2, 0.7, -0.6, 0.6, 1, 0, 0);                 /* the hull */
    mesh_box(m, -1.1, 1.1, 0, 0.2, -0.3, 0.3, 2, 0, 0);                   /* the keel */
    mesh_box(m, -2.8, 2.8, 1.3, 2.5, -1.0, 1.0, 3, 0.5, 4);               /* the envelope, its red crown */
    mesh_box(m, 2.6, 3.3, 1.6, 2.2, -0.25, 0.25, 6, 0, 0);                /* the brass nose */
    mesh_box(m, -3.6, -2.6, 1.5, 3.0, -0.08, 0.08, 5, 0, 0);              /* the fin */
    mesh_box(m, -2.1, -1.8, 0.1, 0.9, -0.5, 0.5, 7, 0, 0);                /* the propeller */
    mesh_radius(m);
    m = &meshes[nmesh++]; memset(m, 0, sizeof *m);       /* 13: a castle, ~4 cells across */
    mesh_box(m, -0.9, 0.9, 0, 2.0, -0.9, 0.9, 1, 1.0, 3);                 /* the keep */
    mesh_box(m, 1.2, 1.8, 0, 2.6, 1.2, 1.8, 2, 0.8, 3);                   /* the towers */
    mesh_box(m, -1.8, -1.2, 0, 2.6, 1.2, 1.8, 2, 0.8, 3);
    mesh_box(m, 1.2, 1.8, 0, 2.6, -1.8, -1.2, 2, 0.8, 3);
    mesh_box(m, -1.8, -1.2, 0, 2.6, -1.8, -1.2, 2, 0.8, 3);
    mesh_box(m, 0.9, 1.0, 0, 0.7, -0.3, 0.3, 5, 0, 0);                    /* the door */
    mesh_box(m, -0.05, 0.05, 3.0, 3.6, 0, 0.5, 4, 0, 0);                  /* the flag */
    mesh_radius(m);
    m = &meshes[nmesh++]; memset(m, 0, sizeof *m);       /* 14: a windmill (its sails turn on +z's side) */
    mesh_box(m, -0.6, 0.6, 0, 2.4, -0.6, 0.6, 1, 0.8, 3);                 /* the tower, its roof */
    mesh_box(m, -0.25, 0.25, 0, 0.7, 0.6, 0.7, 2, 0, 0);                  /* the door */
    mesh_box(m, -0.8, 0.8, 0, 0.15, -0.8, 0.8, 2, 0, 0);                  /* the footing */
    mesh_radius(m);
    m = &meshes[nmesh++]; memset(m, 0, sizeof *m);       /* 15: the sails, about their own centre */
    mesh_box(m, -1.7, 1.7, -0.18, 0.18, -0.06, 0.06, 4, 0, 0);
    mesh_box(m, -0.18, 0.18, -1.7, 1.7, -0.06, 0.06, 4, 0, 0);
    mesh_box(m, -0.2, 0.2, -0.2, 0.2, -0.12, 0.12, 5, 0, 0);
    mesh_radius(m);
}

/* ground height (x 256) under a point (Q8 cells), between the four vertices */
static i64 ground8(i64 xq, i64 zq) {
    int x = (int)(xq >> 8), z = (int)(zq >> 8);
    i64 fx = xq & 255, fz = zq & 255;
    i64 h0 = CELL(hgtg, x, z) * (256 - fx) + CELL(hgtg, x + 1, z) * fx;   /* the ground: under a forest's canopy */
    i64 h1 = CELL(hgtg, x, z + 1) * (256 - fx) + CELL(hgtg, x + 1, z + 1) * fx;
    return (h0 * (256 - fz) + h1 * fz) >> 8;
}
static double fvat(double x, double z);
static int fnear(int x, int z);
static i64 rground8(i64 xq, i64 zq) {                    /* the drawn surface: a forest's top over the ground */
    int f = opt_canopy && fvat(xq / 256.0, zq / 256.0) >= 0.5 ? fnear((int)(xq >> 8), (int)(zq >> 8)) : 0;
    if (f && FPINE(f) && !opt_cellforest) f = 0;         /* a pine forest has no body: its ground */
    return ground8(xq, zq) + (f ? (i64)ffloor[f] * 256 : 0);
}

/* the core's per-frame step: velocities, turns, sitting on the ground */
static void moam_step(void) {
    int i;
    for (i = 0; i < nmoam; i++) {
        msprite *s = &moam[i];
        s->x += s->vx + ((s->fwd * SIN[(s->yaw + 256) & 1023]) >> 14);
        s->z += s->vz - ((s->fwd * SIN[s->yaw & 1023]) >> 14);
        s->y += s->vy;
        s->yaw = (uint16_t)((s->yaw + s->vyaw) & 1023);
    }
}

/* a model's shadow, cast face by face */
typedef struct { const camera *c; stats *st; i64 gb; double sx, sy, sz; } shadow_ctx;
#define SHADOW_SPLIT 2.0                                 /* cells: a cast face's longest side before it is split */
static int opt_ssplit = 3;                               /* splits, at most (-ssplit N; 0: none) */

/* a point of a face (x, z Q8 cells; height x 256) cast along the sun onto
 * the ground: from the ground under the sprite, then refined 4 times (the
 * ground where it landed, again) */
static void shadow_cast(const shadow_ctx *sc, const double *P, i64 *gx, i64 *gz, i64 *g) {
    int it;
    *g = sc->gb; *gx = (i64)P[0]; *gz = (i64)P[2];
    if (opt_sshadowfix == 2) {
        /* march down the sun's ray (half a cell a step, across or down) to the first
         * ground it meets, then halve the last step 5 times: the shadow ends on a
         * rise in front instead of jumping it. At most 128 steps (64 cells or so) */
        double px = P[0] / 256.0, py = P[1] * HS / 65536.0, pz = P[2] / 256.0;
        double hxz = sqrt(sc->sx * sc->sx + sc->sz * sc->sz), dt = 0.5 / (hxz > sc->sy ? hxz : sc->sy), t0 = 0, t1 = 0;
        int hit = 0;
        for (it = 0; it < 128 && !hit; it++) {
            double qx, qy, qz;
            t1 = t0 + dt;
            qx = px - t1 * sc->sx; qy = py - t1 * sc->sy; qz = pz - t1 * sc->sz;
            if (qy <= rground8((i64)(qx * 256), (i64)(qz * 256)) * HS / 65536.0) hit = 1; else t0 = t1;   /* (onto the canopy) */
        }
        for (it = 0; it < 5 && hit; it++) {
            double tm = (t0 + t1) / 2, qx = px - tm * sc->sx, qy = py - tm * sc->sy, qz = pz - tm * sc->sz;
            if (qy <= rground8((i64)(qx * 256), (i64)(qz * 256)) * HS / 65536.0) t1 = tm; else t0 = tm;
        }
        *gx = (i64)((px - t1 * sc->sx) * 256); *gz = (i64)((pz - t1 * sc->sz) * 256);
        *g = rground8(*gx, *gz);
        return;
    }
    for (it = 0; it < (opt_sshadowfix ? 4 : 1); it++) {
        double up = (P[1] - (double)*g) * HS / 65536.0;  /* cells above that ground */
        if (up < 0) up = 0;
        *gx = (i64)(P[0] - up * sc->sx / sc->sy * 256); *gz = (i64)(P[2] - up * sc->sz / sc->sy * 256);
        *g = rground8(*gx, *gz);
    }
}

static void shadow_face(const shadow_ctx *sc, const double *A, const double *B, const double *C, int depth) {
    i64 x[3], z[3], g[3];
    const double *P[3] = { A, B, C };
    double lmax = 0;
    int k;
    for (k = 0; k < 3; k++) shadow_cast(sc, P[k], &x[k], &z[k], &g[k]);
    for (k = 0; k < 3; k++) {
        double dx = (double)(x[(k + 1) % 3] - x[k]) / 256.0, dz = (double)(z[(k + 1) % 3] - z[k]) / 256.0;
        double l = sqrt(dx * dx + dz * dz);
        if (l > lmax) lmax = l;
    }
    if (depth < opt_ssplit && lmax > SHADOW_SPLIT) {     /* split at the face's own midpoints */
        double ab[3], bc[3], ca[3];
        for (k = 0; k < 3; k++) { ab[k] = (A[k] + B[k]) / 2; bc[k] = (B[k] + C[k]) / 2; ca[k] = (C[k] + A[k]) / 2; }
        shadow_face(sc, A, ab, ca, depth + 1); shadow_face(sc, ab, B, bc, depth + 1);
        shadow_face(sc, ca, bc, C, depth + 1); shadow_face(sc, ab, bc, ca, depth + 1);
        return;
    }
    {
        vtx v[3];
        for (k = 0; k < 3; k++) v[k] = transform_q(sc->c, x[k], z[k], g[k] + 16);
        triangle(&v[0], &v[2], &v[1], 1, 0, sc->st);
        triangle(&v[0], &v[1], &v[2], 1, 0, sc->st);    /* either winding: one survives */
    }
}

static void sprite_draw(const camera *c, const msprite *s, const double *sun, stats *st) {
    const mesh *m = &meshes[s->mesh];
    i64 sy = SIN[s->yaw & 1023], cy = SIN[(s->yaw + 256) & 1023];
    i64 sp = SIN[s->pitch & 1023], cp = SIN[(s->pitch + 256) & 1023];
    i64 sr = SIN[s->roll & 1023], cr = SIN[(s->roll + 256) & 1023];
    i64 R[3][3], gb = ground8(s->x, s->z);
    i64 wy0 = (s->flags & MS_GROUND ? gb : 0) + s->y;   /* height x 256 */
    i64 wx[MAXMV], wz[MAXMV], wh[MAXMV];
    int i, k, rad = (m->rad * s->scale) >> 4, light_base, show = 1, cast = 0;   /* rad: 1/16 cells */
    vtx v[MAXMV];
    {   /* box tests, apart: the model (its ball as a box), and its shadow's reach along the
         * sun (a model just off the screen can still throw its shadow onto it) */
        int r = rad / 16 + 1, X = (int)(s->x >> 8), Z = (int)(s->z >> 8), H = (int)(wy0 >> 8), rh = rad * 256 / 16 / HS + 1;
        if (opt_cull) show = !box_out(c, X - r, X + r + 1, Z - r, Z + r + 1, H - rh, H + rh);
        static const double UP[3] = { 0, 1, 0 };
        const double *sh = opt_fixedlight ? UP : sun;   /* (-fixedlight: shadows straight down) */
        if ((s->flags & MS_SHADOW) && opt_sshadow && sh[1] > 0.14) {   /* below ~8 degrees the light is diffuse: no model shadows */
            /* as far as the shadow can land: the top's height above the lowest ground
             * (0), along the sun, but no further than the march goes (64 cells) */
            double up = (double)wy0 * HS / 65536.0 + rad / 16.0 + 1;
            double sxx = opt_sshadowbreak ? -sh[0] : sh[0];
            int ox = (int)floor(-up * sxx / sh[1]) + (sxx > 0 ? -1 : 1), oz = (int)floor(-up * sh[2] / sh[1]) + (sh[2] > 0 ? -1 : 1);
            ox = ox < -65 ? -65 : ox > 65 ? 65 : ox; oz = oz < -65 ? -65 : oz > 65 ? 65 : oz;
            cast = !opt_cull || !box_out(c, X - r - 1 + (ox < 0 ? ox : 0), X + r + 2 + (ox > 0 ? ox : 0),
                                            Z - r - 1 + (oz < 0 ? oz : 0), Z + r + 2 + (oz > 0 ? oz : 0), 0, 255);
        }
    }
    /* the rotation, Q14: yaw about y, then pitch about x, then roll about z (model space) */
    {
        i64 Ry[3][3] = { { cy, 0, sy }, { 0, 16384, 0 }, { -sy, 0, cy } };
        i64 Rp[3][3] = { { 16384, 0, 0 }, { 0, cp, -sp }, { 0, sp, cp } };
        i64 Rr[3][3] = { { cr, -sr, 0 }, { sr, cr, 0 }, { 0, 0, 16384 } };
        i64 T[3][3];
        int a, b2, j;
        for (a = 0; a < 3; a++) for (b2 = 0; b2 < 3; b2++) { T[a][b2] = 0; for (j = 0; j < 3; j++) T[a][b2] += Rp[a][j] * Rr[j][b2]; T[a][b2] >>= 14; }
        for (a = 0; a < 3; a++) for (b2 = 0; b2 < 3; b2++) { R[a][b2] = 0; for (j = 0; j < 3; j++) R[a][b2] += Ry[a][j] * T[j][b2]; R[a][b2] >>= 14; }
    }
    for (i = 0; i < m->nv; i++) {
        i64 lx = m->v[i][0] * s->scale, ly = m->v[i][1] * s->scale, lz = m->v[i][2] * s->scale;   /* 1/256 cells */
        i64 rx = (R[0][0] * lx + R[0][1] * ly + R[0][2] * lz) >> 14;
        i64 ry = (R[1][0] * lx + R[1][1] * ly + R[1][2] * lz) >> 14;
        i64 rz = (R[2][0] * lx + R[2][1] * ly + R[2][2] * lz) >> 14;
        wx[i] = s->x + rx; wz[i] = s->z + rz;
        wh[i] = wy0 + ry * 256 / HS;                     /* cells x 256 -> height x 256 */
        v[i] = transform_q(c, wx[i], wz[i], wh[i]);
    }
    /* the light where it stands: the terrain's shadow and the clouds' take the sun */
    light_base = 16 - (opt_sun && opt_shadow ? CELL(shL[0], (int)(s->x >> 8), (int)(s->z >> 8)) : 0);
    for (i = 0; i < m->nf; i++) {
        double n[3], b;
        int l;
        for (k = 0; k < 3; k++) n[k] = (R[k][0] * m->fn[i][0] + R[k][1] * m->fn[i][1] + R[k][2] * m->fn[i][2]) / 16384.0 / 63.0;
        b = n[0] * sun[0] + n[1] * sun[1] + n[2] * sun[2];
        if (b < 0) b = 0;
        l = AMB + (int)(b * 40 * (opt_sun ? sun_gain / 256.0 : 1.0) * light_base / 16.0);
        if (nlsnap) {                                    /* the point lights, at the face's centre */
            int a0 = m->f[i][0], a1 = m->f[i][1], a2 = m->f[i][2];
            l += plight((wx[a0] + wx[a1] + wx[a2]) / 3, (wz[a0] + wz[a1] + wz[a2]) / 3, (wh[a0] + wh[a1] + wh[a2]) / 3);
        }
        if (l > 48) l = 48;
        /* (a, b, c) as mesh_face wound it, outward: the face toward the camera survives the back-face
           test. It was passed (a, c, b) until 2026-11-07, which kept the far faces: every model drawn
           inside out (John saw it in r3d_live; the town showed its walls from inside, not its roofs) */
        if (show) triangle(&v[m->f[i][0]], &v[m->f[i][1]], &v[m->f[i][2]], s->opal >= 4 ? (1 << 16) | (s->opal - 4) << 17 | (m->fm[i] & 15) : m->fm[i], l, st);
        if (nswtri < 8192 && (s->flags & MS_SHADOW)) {  /* (kept for the shadow check: the casters) */
            for (k = 0; k < 3; k++) {
                int vi = m->f[i][k];
                swtri[nswtri][k][0] = wx[vi] / 256.0; swtri[nswtri][k][1] = wh[vi] * HS / 256.0 / 256.0; swtri[nswtri][k][2] = wz[vi] / 256.0;
            }
            nswtri++;
        }
    }
    /* the shadow: the faces toward the sun, laid along it onto the ground */
    if (cast) {
        /* the shadow, face by face (the faces toward the sun make its outline): each
         * corner cast along the sun onto the ground; a face whose cast is longer than
         * SHADOW_SPLIT cells a side is split in four at its edges' midpoints (real
         * points of the face, cast again), up to 3 times, so a long shadow follows
         * the ground's bumps instead of cutting through them */
        static const double UP[3] = { 0, 1, 0 };
        const double *sh = opt_fixedlight ? UP : sun;   /* (-fixedlight: straight down) */
        shadow_ctx sc;
        sc.c = c; sc.st = st; sc.gb = gb;
        sc.sx = opt_sshadowbreak ? -sh[0] : sh[0];        /* -sshadowbreak: a mirrored sun, must fail `sshadows` */
        sc.sy = sh[1]; sc.sz = sh[2];
        cur_shadow = 1;
        for (i = 0; i < m->nf; i++) {
            double n[3], b, P[3][3];
            for (k = 0; k < 3; k++) n[k] = (R[k][0] * m->fn[i][0] + R[k][1] * m->fn[i][1] + R[k][2] * m->fn[i][2]) / 16384.0 / 63.0;
            b = n[0] * sh[0] + n[1] * sh[1] + n[2] * sh[2];
            if (b <= 0) continue;
            for (k = 0; k < 3; k++) {
                int vi = m->f[i][k];
                P[k][0] = (double)wx[vi]; P[k][1] = (double)wh[vi]; P[k][2] = (double)wz[vi];
            }
            shadow_face(&sc, P[0], P[1], P[2], 0);
        }
        cur_shadow = 0;
    }
}

/* a camera at least a cell over what's drawn under it: the ground, a forest's lid, its trees' tips */
static void cam_clear(camera *c) {
    int x = (int)(c->x >> 8), z = (int)(c->z >> 8), i, j;
    i64 top = 0;
    for (j = -1; j <= 1; j++)
        for (i = -1; i <= 1; i++) {
            int f = opt_canopy ? CELL(fid, x + i, z + j) : 0;
            i64 h = CELL(hgtg, x + i, z + j);
            if (f) h += opt_trees ? (fheight[f] <= 13 ? 15 : fheight[f] * 3 / 2) : ffloor[f];
            if (h > top) top = h;
        }
    if (c->y < top * HS + 256) c->y = top * HS + 256;
}

/* -forestpath (fly): a closed loop low over the forests, for looking at them: through the deepest
   cells of the low wood, the biggest middling forest and the biggest pine forest (each approached
   from outside), a Catmull-Rom spline at an even pace, the camera ~4.5 cells over the treetops
   round it (rising at once, sinking slowly), looking ahead and ~25 degrees down */
static int opt_forestpath = 0;
static void forest_route(camera *c, int f, int n) {
    static double wx[8], wz[8], hcur = -1;
    static int nw = 0;
    int k, i0, i, j;
    double u, t, px, pz, dx, dz, tgt = 0;
    if (!nw) {
        int lo = 0, mid = 0, hi = 0, pick[3];
        for (k = 1; k <= nforest; k++) {
            if (fheight[k] <= 13 && (!lo || fsize[k] > fsize[lo])) lo = k;
            if (fheight[k] == 17 && (!mid || fsize[k] > fsize[mid])) mid = k;
            if (fheight[k] >= 26 && (!hi || fsize[k] > fsize[hi])) hi = k;
        }
        pick[0] = lo; pick[1] = mid; pick[2] = hi;
        for (k = 0; k < 3; k++) {                        /* each: from 14 cells outside to its deepest, and on */
            int fo = pick[k];
            double cx, cz, ox, oz, d;
            if (!fo) continue;
            cx = fcx[fo] + 0.5; cz = fcz[fo] + 0.5;
            if (nw) {                                    /* unwrapped next to the last point */
                cx = wx[nw - 1] + remainder(cx - wx[nw - 1], GN);
                cz = wz[nw - 1] + remainder(cz - wz[nw - 1], GN);
            }
            ox = nw ? cx - wx[nw - 1] : 1; oz = nw ? cz - wz[nw - 1] : 0;
            d = hypot(ox, oz); if (d < 1e-6) { ox = 1; oz = 0; d = 1; }
            wx[nw] = cx - ox / d * 14; wz[nw] = cz - oz / d * 14; nw++;
            wx[nw] = cx; wz[nw] = cz; nw++;
        }
        if (nw < 2) { wx[0] = 128; wz[0] = 128; wx[1] = 160; wz[1] = 128; nw = 2; }
    }
    u = (double)f / n * nw;                              /* closed: the last point leads back to the first */
    i0 = (int)floor(u); t = u - i0;
    {
        double P[4][2];
        for (k = 0; k < 4; k++) {
            int ii = ((i0 - 1 + k) % nw + nw) % nw;
            P[k][0] = wx[ii]; P[k][1] = wz[ii];
            if (k) { P[k][0] = P[k - 1][0] + remainder(P[k][0] - P[k - 1][0], GN); P[k][1] = P[k - 1][1] + remainder(P[k][1] - P[k - 1][1], GN); }
        }
#define CR(a, b, cc, d, t) (0.5 * ((2 * (b)) + (-(a) + (cc)) * (t) + (2 * (a) - 5 * (b) + 4 * (cc) - (d)) * (t) * (t) + (-(a) + 3 * (b) - 3 * (cc) + (d)) * (t) * (t) * (t)))
        px = CR(P[0][0], P[1][0], P[2][0], P[3][0], t); pz = CR(P[0][1], P[1][1], P[2][1], P[3][1], t);
        dx = CR(P[0][0], P[1][0], P[2][0], P[3][0], t + 0.02) - px; dz = CR(P[0][1], P[1][1], P[2][1], P[3][1], t + 0.02) - pz;
#undef CR
    }
    px = fmod(px + GN * 4, GN); pz = fmod(pz + GN * 4, GN);
    c->x = (i64)(px * 256); c->z = (i64)(pz * 256);
    for (j = -4; j <= 4; j++)                            /* the highest drawn thing near: ground, top, trees */
        for (i = -4; i <= 4; i++) {
            int fo = opt_canopy ? CELL(fid, (int)px + i, (int)pz + j) : 0;
            double h = CELL(hgtg, (int)px + i, (int)pz + j) + (fo ? (opt_trees ? (fheight[fo] <= 13 ? 15 : fheight[fo] * 3 / 2) : ffloor[fo]) : 0);
            if (h > tgt) tgt = h;
        }
    tgt = tgt * HS / 256.0 + 4.5;                        /* cells */
    if (hcur < 0 || tgt > hcur) hcur = tgt; else hcur += (tgt - hcur) * 0.04;
    c->y = (i64)(hcur * 256);
    c->yaw = (int)lrint(atan2(dx, dz) * 512 / M_PI) & 1023;
    c->pitch = 72;                                       /* ~25 degrees down */
}

/* The forests' mesh (-nocanopy: none), in BG1 and the terrain's palette, terrain to the checks:
 *   lid    the forest's floor over each of its quads, the ground's shape raised by ffloor (colour 7);
 *   walls  straight down to the ground on every side where the next quad isn't the forest (colour 8,
 *          the dark moss), so it ends at a crisp edge;
 *   trees  (-notrees: none) within TREE_R cells, one a quad: a 4-sided pyramid out of the lid,
 *          jittered in place, height and width, each face lit by its own slope to the sun; shrinking
 *          into the lid over the last 6 cells. A tall forest's tips at 1.2-1.5 x its height, a low
 *          wood's just under the hero's hair (13-14.5 units);
 * out to FOREST_R1 cells, rising out of the ground over the last FOREST_RISE (no popping); past
 * that a forest is its green on the ground (colour 7, bluer than the grass). -flod1/-flod2: lids
 * further out, 4 x 4-quad blocks to FOREST_R2, 8 x 8 to FOREST_R3 (a forest's where half or more of
 * it is); dropped as the default: built on the fine ground, they stick up past the coarse rings'
 * skyline in notches (the flight's holes: 23, 9, none without). The ground under a lid isn't seen. A face's
 * corners go clockwise on the screen seen from outside (setup() culls the rest). */
#define TREE_R    24
#define FOREST_R1 40                                     /* the lids rise out of the ground over the last FOREST_RISE */
#define FOREST_LOOP opt_piner                             /* the mesh's loop: the pines reach PINE_R */
#define FOREST_RISE 10
/* -forestr R[,RISE]: the low woods' bodies' reach. 96, rising over the last 20, since 2026-11-08 (John: at
   40 they rose out of the ground and sank back in plain view, the 16-cell camera seeing well past 40; the
   pines already reach 104). The forest route: no holes either way, its worst frame 16.88 -> 16.98 ms.
   -forestr 40,10: as before */
static double opt_forest_r = 96, opt_forest_rise = 20;
#define FOREST_R2 96
#define FOREST_R3 104                                    /* inside FALL_R0 (112): past it the world's fall drops the ground away under far blocks */
static double fsun[3];
static int opt_flod = 0, opt_nobulge = 0;
static int opt_piner = 104;                               /* -piner R: the pines' reach (John: as far as it goes; the ground fell away past 112) */
#define PINE_R    opt_piner
#define PINE_TRUNK_R 32                                   /* trunks only within (the crowns hide them further) */
#define PINE_FADE 12
static double opt_pinedense = 40, opt_pineedge = 80;   /* -pinedense R, -pineedge R */
/* -tinalt: fewer pines from higher up (John, 2026-11-12: "keep as is and continue": the forests as they are, the
   pines thinned by the camera's height): every pine to -pinedense's reach on foot (16 cells up), to half of it by 60
   up, between by the height. What a streamed window holds of pines goes with its square */
static int opt_tinalt;
static double pine_dense_at(double alt) {
    double t = (alt - 16) / 44;
    return !opt_tinalt ? opt_pinedense : opt_pinedense * (1 - 0.5 * (t < 0 ? 0 : t > 1 ? 1 : t));
}
static double pine_dense_now = -1;                       /* (this frame's, set at the gather) */
#define PINE_DENSE (pine_dense_now > 0 ? pine_dense_now : opt_pinedense)                                     /* every cell a pine within; past it fewer, wider, (40 / r)^2 of them */
#define PINE_TRUNK 10                                     /* the trunk under a pine's crown, height units (~0.9 cells) */
/* a forest's edge keeps its trunks further out (John, 2026-11-09: "the trees rise up slightly when getting closer ...
   the perimeter of trees in a swath having their trunks visible farther out"): pines within PINE_EDGE_W cells of the
   edge (fdist) keep them to PINE_EDGE_R, the ones a forest shows from outside; inside, the crowns hide them past
   PINE_TRUNK_R. The change spread over PINE_TRUNK_BAND cells (it was 8) */
#define PINE_EDGE_W 3
#define PINE_EDGE_R opt_pineedge
#define PINE_TRUNK_BAND 16
#define FBULGE 0.35                                       /* a low wood's side: how far its middle bulges, cells */                                 /* -flod1/2: far blocks too (they stick up from the coarse rings' skyline: notches, holes) */
static void fquad(const camera *c, const i64 *qx, const i64 *qz, const int *qh, int m, stats *st) {   /* corners counter-clockwise seen from outside */
    vtx v[4];
    double ax = (qx[1] - qx[0]) / 256.0, ay = (qh[1] - qh[0]) * HS / 256.0, az = (qz[1] - qz[0]) / 256.0;
    double bx = (qx[3] - qx[0]) / 256.0, by = (qh[3] - qh[0]) * HS / 256.0, bz = (qz[3] - qz[0]) / 256.0;
    double nx = az * by - ay * bz, ny = ax * bz - az * bx, nz = ay * bx - ax * by, nl = sqrt(nx * nx + ny * ny + nz * nz), b;
    int k, l;
    if (nl < 1e-9) return;
    /* (a, b) counter-clockwise from outside: the normal (b x a) points out; the y-up world: flip */
    nx = -nx; ny = -ny; nz = -nz;
    b = (nx * fsun[0] + ny * fsun[1] + nz * fsun[2]) / nl;
    if (b < 0) b = 0;
    l = AMB + (int)(b * 40 * (opt_sun ? sun_gain / 256.0 : 1.0));
    if (l > 48) l = 48;
    for (k = 0; k < 4; k++) v[k] = transform_q(c, qx[k], qz[k], (i64)qh[k] * 256);
    triangle(&v[0], &v[2], &v[1], m, l, st);
    triangle(&v[0], &v[3], &v[2], m, l, st);
}
/* a triangle (x, z in Q8 cells, h in height units), turned to face out (a direction, x y z) whatever
   order its corners come in, lit by its slope */
/* -flatground's low wood tops: light WOOD_L0 + WOOD_LR x the sun's cosine (16ths), and two smooth
   noises fixed in the world, value noise on a lattice `period` cells apart, smoothstepped */
#define WOOD_L0 24
#define WOOD_LR 12
static double wood_noise(double x, double z, int seed, double period) {
    double u = x / period, v = z / period, fu, fv;
    int iu = (int)floor(u), iv = (int)floor(v), k;
    double c[4];
    for (k = 0; k < 4; k++) c[k] = (hash2((iu + (k & 1)) * 131 + seed * 7919, (iv + (k >> 1)) * 173 + seed) & 1023) / 1023.0;
    fu = u - iu; fv = v - iv;
    fu = fu * fu * (3 - 2 * fu); fv = fv * fv * (3 - 2 * fv);
    return (c[0] * (1 - fu) + c[1] * fu) * (1 - fv) + (c[2] * (1 - fu) + c[3] * fu) * fv;
}
static int wood_share(double x, double z) {              /* the dark green's share, 0-4096 (the blend's): 0 to 60% in patches */
    double n = (wood_noise(x, z, 3, 3.0) - 0.35) / 0.4;
    n = n < 0 ? 0 : n > 1 ? 1 : n;
    return (int)lrint(n * 0.6 * 4096);
}

static void ftri(const camera *c, i64 ax, i64 az, int ah, i64 bx, i64 bz, int bh, i64 cx, i64 cz, int ch,
                 const double *out, int m, stats *st) {
    double ux = (bx - ax) / 256.0, uy = (bh - ah) * HS / 256.0, uz = (bz - az) / 256.0;
    double wx = (cx - ax) / 256.0, wy = (ch - ah) * HS / 256.0, wz = (cz - az) / 256.0;
    double nx = uy * wz - uz * wy, ny = uz * wx - ux * wz, nz = ux * wy - uy * wx, nl, b;
    vtx va, vb, vc;
    int l;
    /* (a, b, c) counter-clockwise from outside has its cross product pointing in (this world's
       axes: a lid counter-clockwise from above gives -y) */
    if (nx * out[0] + ny * out[1] + nz * out[2] > 0) {
        i64 tx = bx, tz = bz; int th = bh;
        bx = cx; bz = cz; bh = ch; cx = tx; cz = tz; ch = th;
        nx = -nx; ny = -ny; nz = -nz;
    }
    nl = sqrt(nx * nx + ny * ny + nz * nz);
    if (nl < 1e-9) return;
    b = -(nx * fsun[0] + ny * fsun[1] + nz * fsun[2]) / nl;   /* the outward normal's */
    if (b < 0) b = 0;
    l = AMB + (int)(b * 40 * (opt_sun ? sun_gain / 256.0 : 1.0));
    if (l > 48) l = 48;
    va = transform_q(c, ax, az, (i64)ah * 256);
    vb = transform_q(c, bx, bz, (i64)bh * 256);
    vc = transform_q(c, cx, cz, (i64)ch * 256);
    if (opt_flatground && cur_terr == 3 && m == 7) {     /* -flatground: a low wood's top, matte and mottled (John, 2026-11-08) */
        /* lit, but dull: a quarter of the usual range over a floor, so its slopes shade it a little and
           never step a whole level (the fine dither: a gradient); a world-fixed light noise on top */
        double gx = (ax + bx + cx) / 768.0, gz = (az + bz + cz) / 768.0;
        l = WOOD_L0 + (int)(b * WOOD_LR) + (int)lrint((wood_noise(gx, gz, 11, 2.0) - 0.5) * 8);
        if (l < 0) l = 0;
        if (l > 48) l = 48;
        /* the canopy's own green with the dark forest green blended in, in patches a few cells across:
           the material blend's per-vertex share, from a noise fixed in the world (it never crawls) */
        va.mw = wood_share(ax / 256.0, az / 256.0);
        vb.mw = wood_share(bx / 256.0, bz / 256.0);
        vc.mw = wood_share(cx / 256.0, cz / 256.0);
        m = 7 | 8 << 4;
    }
    triangle(&va, &vc, &vb, m, l, st);                   /* clockwise on the screen from outside */
}

/* a lid and its walls over the box [x0, x0 + B] x [z0, z0 + B] (quads), the forest f's; nb(dx, dz):
   the neighbour block's forest. A low wood's walls bulge (John: its middle wider than its top and
   bottom): two faces out to a ring at half its height, FBULGE cells outside the edge, the lower one
   facing down and out, the upper up and out, so the light rounds it; an outside corner's gap between
   two bulges is filled by a wedge */
static void fblock(const camera *c, int x0, int z0, int B, int f, const int *nbr, double lift, stats *st) {
    int fl = (int)lrint(ffloor[f] * lift), k;
    int g00 = CELL(hgtg, x0, z0), g10 = CELL(hgtg, x0 + B, z0), g11 = CELL(hgtg, x0 + B, z0 + B), g01 = CELL(hgtg, x0, z0 + B);
    int lo = g00, hi = g00;
    i64 X0 = (i64)x0 * 256, X1 = (i64)(x0 + B) * 256, Z0 = (i64)z0 * 256, Z1 = (i64)(z0 + B) * 256;
    lo = g10 < lo ? g10 : lo;
    lo = g11 < lo ? g11 : lo;
    lo = g01 < lo ? g01 : lo;
    hi = g10 > hi ? g10 : hi;
    hi = g11 > hi ? g11 : hi;
    hi = g01 > hi ? g01 : hi;
    if (opt_cull && box_out(c, x0, x0 + B, z0, z0 + B, lo - 1, hi + fl)) return;
    {   /* the lid, up */
        i64 qx[4] = { X0, X1, X1, X0 }, qz[4] = { Z0, Z0, Z1, Z1 };
        int qh[4] = { g00 + fl, g10 + fl, g11 + fl, g01 + fl };
        cur_terr = 1;                                    /* the lid takes the models' shadows: ground to the checks */
        fquad(c, qx, qz, qh, 7, st);
    }
    cur_terr = 2;                                        /* the walls: scenery (solid to fog and holes, not a shadow's ground) */
    /* the walls reach below the ground: far off the terrain is the coarse rings', lower than the fine
       ground in places, and a wall stopping at the fine ground would float there, sky under it */
    {
        int sink = B == 1 ? 1 : 3 * B;
        g00 -= sink - 1; g10 -= sink - 1; g11 -= sink - 1; g01 -= sink - 1;
        fl += sink - 1;                                   /* (the lid's height stays: walls only) */
    }
    if (B == 1 && fheight[f] <= 13 && !opt_nobulge) {     /* a low wood's bulging side */
        static const int CX[4] = { 0, 1, 1, 0 }, CZ[4] = { 0, 0, 1, 1 };   /* the corners SW, SE, NE, NW */
        static const double OX[4] = { 0, 1, 0, -1 }, OZ[4] = { -1, 0, 1, 0 };   /* the sides' outward: S, E, N, W */
        int gc[4] = { g00, g10, g11, g01 };
        for (k = 0; k < 4; k++) {
            int a = k, b2 = (k + 1) & 3, mid[2];
            i64 ax = X0 + CX[a] * 256, az = Z0 + CZ[a] * 256, bx = X0 + CX[b2] * 256, bz = Z0 + CZ[b2] * 256;
            i64 ox = (i64)lrint(OX[k] * FBULGE * 256), oz = (i64)lrint(OZ[k] * FBULGE * 256);
            double out[3] = { OX[k], 0, OZ[k] }, dn[3] = { OX[k], -0.6, OZ[k] }, up[3] = { OX[k], 0.6, OZ[k] };
            if (nbr[k]) continue;
            mid[0] = gc[a] + fl / 2; mid[1] = gc[b2] + fl / 2;
            /* lower: the ground's edge to the ring */
            ftri(c, ax, az, gc[a] - 1, bx, bz, gc[b2] - 1, bx + ox, bz + oz, mid[1], dn, 8, st);
            ftri(c, ax, az, gc[a] - 1, bx + ox, bz + oz, mid[1], ax + ox, az + oz, mid[0], dn, 8, st);
            /* upper: the ring to the lid's edge */
            ftri(c, ax + ox, az + oz, mid[0], bx + ox, bz + oz, mid[1], bx, bz, gc[b2] + fl, up, 8, st);
            ftri(c, ax + ox, az + oz, mid[0], bx, bz, gc[b2] + fl, ax, az, gc[a] + fl, up, 8, st);
            (void)out;
        }
        for (k = 0; k < 4; k++) {                         /* the outside corners: corner k between sides k - 1 and k */
            int sa = (k + 3) & 3, sb = k, m = gc[k] + fl / 2;
            i64 px = X0 + CX[k] * 256, pz = Z0 + CZ[k] * 256;
            i64 ax = px + (i64)lrint(OX[sa] * FBULGE * 256), az = pz + (i64)lrint(OZ[sa] * FBULGE * 256);
            i64 bx = px + (i64)lrint(OX[sb] * FBULGE * 256), bz = pz + (i64)lrint(OZ[sb] * FBULGE * 256);
            double dn[3] = { OX[sa] + OX[sb], -0.8, OZ[sa] + OZ[sb] }, up[3] = { OX[sa] + OX[sb], 0.8, OZ[sa] + OZ[sb] };
            if (nbr[sa] || nbr[sb]) continue;
            ftri(c, px, pz, gc[k] - 1, ax, az, m, bx, bz, m, dn, 8, st);
            ftri(c, px, pz, gc[k] + fl, ax, az, m, bx, bz, m, up, 8, st);
        }
        return;
    }
    for (k = 0; k < 4; k++) {                             /* the walls: south, east, north, west */
        if (nbr[k]) continue;
        if (k == 0) { i64 qx[4] = { X0, X1, X1, X0 }, qz[4] = { Z0, Z0, Z0, Z0 }; int qh[4] = { g00 - 1, g10 - 1, g10 + fl, g00 + fl }; fquad(c, qx, qz, qh, 8, st); }
        if (k == 1) { i64 qx[4] = { X1, X1, X1, X1 }, qz[4] = { Z0, Z1, Z1, Z0 }; int qh[4] = { g10 - 1, g11 - 1, g11 + fl, g10 + fl }; fquad(c, qx, qz, qh, 8, st); }
        if (k == 2) { i64 qx[4] = { X1, X0, X0, X1 }, qz[4] = { Z1, Z1, Z1, Z1 }; int qh[4] = { g11 - 1, g01 - 1, g01 + fl, g11 + fl }; fquad(c, qx, qz, qh, 8, st); }
        if (k == 3) { i64 qx[4] = { X0, X0, X0, X0 }, qz[4] = { Z1, Z0, Z0, Z1 }; int qh[4] = { g01 - 1, g00 - 1, g00 + fl, g01 + fl }; fquad(c, qx, qz, qh, 8, st); }
    }
}
static int opt_pinesquare = 0;                           /* -pinesquare: every tree square to the world (before 2026-11-08) */
static void forest_tree_(const camera *c, int x, int z, int f, double r, stats *st);
/* ---- far pines as stamps (-treestamp D; John, 2026-11-11: "In the distance rather than a 3d model, could we use
 * some small cached scaled stamps ... store a series of already scaled stamps in a small amount bram memory. 2d
 * would be fine for the distance") ----
 * Past D cells (each pine at its own distance within opt_stampband of it, by its hash, so no ring flips at once)
 * a pine is a stamp: a rectangle of pixels from a fixed set made once (at the start; the core's in BRAM), drawn
 * into the tile at one depth (the tree's, its vertices' mean) tested at each pixel, so the ground in front still
 * hides it. A stamp's pixel holds which face it shows, not a light: clear, one of the crown's 4 faces, or the
 * trunk (4 bits); the light is the pine's own, its faces' (as the 3D tree's, the sun's, its own offset), put on
 * at the draw. So one set serves every sun and every turn of the camera.
 * The set: the crown alone, each height in pixels 1..ST_H, ST_NA widths (its half width over its height; the
 * wide ones only small: far, thinned pines), -stamprot views round the tree (over a quarter turn: the pyramid's
 * the same each quarter, its faces relabelled), -stampelev views down (under 8 degrees, 8-20, over). 1 and 2:
 * 106 stamps, 3,564 bytes (2 round: 8,058). The trunk is a column under it, drawn (the trunk's light, where the
 * crown's clear). A stamp is drawn at the crown's height on the screen, centred on its tip, its foot on its foot;
 * its lights take the haze as a triangle's would (at the tree's depth).
 * Measured (2026-11-11, -tin, 32): frames 0.8 ms less walking, 2.2 flying low and high; 40: 0.4, 1.3, 1.4. The
 * switch (a still camera, the hero walking): the changed pixels 3,578 (3D) -> 4,609 at 32, 4,091 at 40.
 * The core: one vertex a pine (its foot; the height from its depth), a set-up, a bin entry a tile; the pixels as
 * a triangle's. -piner R: the pines further (160: +3 ms, nearly all the forests' scan, not the stamps) */
#define ST_TRUNKH 5
static double opt_treestamp = 0, opt_stampband = 8;
static int opt_stamprot = 1, opt_stampelev = 2;
#ifndef ST_H
#define ST_H 16
#endif
/*                                           the tallest crown, pixels (a taller pine stays 3D) */
#define ST_NA 4
#define ST_NT 1                                           /* (the trunk isn't in the stamp: a column under it, drawn) */
#define ST_NR 8
#define ST_NE 3
static double ST_A[ST_NA] = { 0.22, 0.30, 0.42, 0.62 };   /* the crown's half width over its height (cells) */
static const int ST_AH[ST_NA] = { ST_H, ST_H, 12, 9 };   /* the tallest of each width (the wide ones: far, thinned pines, small) */
static double ST_E[ST_NE] = { 4, 14, 32 };          /* the views down, degrees (the bins' middles: < 8, 8-20, > 20) */
typedef struct { int w, ac, used, rows, tiprow, kh, kw, acq, trq, sm; uint8_t *px; } stamp_t;   /* (sm: a small picture, -treesmall) */   /* (kh, kw, acq, trq: a master's constants, stamp_rec) */   /* rows: its own (h, or with stamp_tc a few more: the crown's foot's near side) */
/* -treescale D (a prototype; John, 2026-11-12: "cache and resize 3d rendered trees for stamping"): a pine past D
   cells is one master stamp scaled to it: SM_NR turns in a quarter x SM_NE views down, each a crown of height 1
   and half width SM_A0 at SM_SC pixels a cell (24: 6,174 B; 32 was 10,548 and no nearer the triangles); a tree's stamp stretched across and down by its own width and
   height at its depth, each pixel the texel under it (nearest). A pixel is a face, as the stamps': the lights
   the tree's own */
#define SM_NR 4
#define SM_NE 5
#define SM_SC 24
#define SM_A0 0.375
static double opt_treescale = 0;
static const char *opt_masterdump;
static const double SM_E[SM_NE] = { 4, 14, 32, 55, 80 };
static stamp_t smaster[SM_NR][SM_NE];
/* -treesmall N (a prototype, with -treescale; John, 2026-11-13: "Cheaper far trees are fine"): a pine whose
   picture would stand N rows or under on the screen is no master scaled but a small picture made beforehand,
   drawn a texel a pixel (pine_small has the rule). The set: for each view down, one turn's master (SMALL_TURN:
   the second, 22.5 degrees, a middle width; the four turns in a quarter can't be told apart so small), each
   size rows x columns up to SMALL_W[rows] columns: the master brought down to it. A pixel is the texel a
   scaled stamp of that size reads there (stamp_rec's steps: the picture is that stamp's own pixels, and sits
   where it would). R3D_SMALLCOV c (a trial): the texels about it, half a pixel each way, say whether it is
   clear: under c of them showing a face, clear; else that texel's face, or where it is clear the face most of
   them show */
#define SMALL_TURN 1
#define SMALL_H 8
static int opt_treesmall = 0, small_made;
static int opt_treetip = 1;   /* a scaled stamp's second and third points from its tip (pine_scaled: the rule since 2026-11-13); -treethree: each transformed, as before */
static const int SMALL_W[SMALL_H + 1] = { 0, 6, 6, 6, 7, 8, 9, 11, 13 };   /* the widest kept, by its rows (a wider one stays a scaled stamp) */
static stamp_t small_set[SM_NE][SMALL_H + 1][16];
static long small_texels, small_n, small_trees, small_hist[SMALL_H + 1];
static double small_cov = 0;
static void small_make(void) {
    int e, h, w, X, Y, u, v, k;
    if (getenv("R3D_SMALLCOV")) small_cov = atof(getenv("R3D_SMALLCOV"));
    for (e = 0; e < SM_NE; e++) {
        const stamp_t *M = &smaster[SMALL_TURN][e];
        for (h = 1; h <= SMALL_H; h++)
            for (w = 1; w <= SMALL_W[h]; w++) {
                stamp_t *S = &small_set[e][h][w];
                S->w = w; S->rows = h; S->sm = 1; S->px = calloc((size_t)w * h, 1);
                for (Y = 0; Y < h; Y++)
                    for (X = 0; X < w; X++) {
                        i64 su = (M->w * recip30(w)) >> 14, sv = (M->rows * recip30(h)) >> 14;
                        int tu = (int)((X * su) >> 16), tv = (int)((Y * sv) >> 16);      /* a scaled stamp's texel here */
                        double u0 = (X - 0.5) * M->w / w, u1 = (X + 0.5) * M->w / w, v0 = (Y - 0.5) * M->rows / h, v1 = (Y + 0.5) * M->rows / h;
                        double f[6] = { 0, 0, 0, 0, 0, 0 }, cov = 0, best = 0;
                        if (tu > M->w - 1) tu = M->w - 1;
                        if (tv > M->rows - 1) tv = M->rows - 1;
                        k = M->px[tv * M->w + tu];
                        if (small_cov <= 0) { S->px[Y * w + X] = (uint8_t)k; continue; }
                        for (v = (int)floor(v0 < 0 ? 0 : v0); v < M->rows && v < v1; v++)   /* the texels about it, each by its share */
                            for (u = (int)floor(u0 < 0 ? 0 : u0); u < M->w && u < u1; u++) {
                                double a = ((u + 1 < u1 ? u + 1 : u1) - (u > u0 ? u : u0)) * ((v + 1 < v1 ? v + 1 : v1) - (v > v0 ? v : v0));
                                f[M->px[v * M->w + u]] += a;
                            }
                        S->px[Y * w + X] = (uint8_t)k;
                        for (k = 1; k < 5; k++) { cov += f[k]; if (f[k] > best) { best = f[k]; if (!M->px[tv * M->w + tu]) S->px[Y * w + X] = (uint8_t)k; } }
                        if (cov < small_cov * (u1 - u0) * (v1 - v0)) S->px[Y * w + X] = 0;
                    }
                small_n++; small_texels += w * h;
            }
    }
    small_made = 1;
    fprintf(stderr, "treesmall: %ld pictures (%d views down x rows 1-%d x their columns), %ld texels; in use: rows %d and under\n", small_n, SM_NE, SMALL_H, small_texels, opt_treesmall);
}
static int sm_made, stamp_fix, sm_sc = SM_SC;                            /* (stamp_fix: stamp_make at SM_SC pixels a cell, whatever its rows) */
static long sm_bytes;
static int stamp_tc;                                      /* the set scaled by the tip to the crown's foot's middle (the whole-number pines': pine_stamp) */       /* w x h; ac the tip's column; px 0 clear, 1-4 a crown face (+1), 5 the trunk */
static stamp_t stamps_set[ST_H + 1][ST_NA][ST_NT][ST_NR][ST_NE];
static long stamps_bytes, stamps_used, stamps_ubytes, stamps_hist[ST_H + 1][ST_NA][ST_NT][ST_NE];
static int stamps_made;
/* the tree being caught (forest_tree_ sets these while stamp_cap) */
static double fc_w, fc_th, fc_ox, fc_oz;
static int fc_tip, fc_base, fc_foot, fc_trunk;
typedef struct { const stamp_t *S; int h, px0, py0, iz, q, tx0, tx1, ty1, dw, seq; i64 su, sv; uint8_t l[6]; } sinst_t;   /* dw: a scaled one's width on the screen (h its height); 0 as made */   /* tx0..tx1, to ty1: its trunk's columns and foot (tx1 < tx0: none) */
static sinst_t *sinst; static int nsinst, csinst;
static int *sbin[RTX * RTY], nsbin[RTX * RTY], csbin[RTX * RTY];
static double st_tf = 0.25;                               /* (the trunk's share of the height, a stamp with one: ST_NT 2) */
static FILE *stamp_dump;                                  /* (R3D_STAMPDUMP: each stamp's height, width ratio, distance, view down) */
static int stamp_tr[3], stamp_qs = 1;                     /* (R3D_STAMPQS -1: the faces relabelled the other way, for checking) */
/* a stamp made: a pine of crown half width a (its height 1), its trunk to tf of it (or none), seen from psi
   (degrees round it from its face 1's normal) and e down, h pixels tall */
static void stamp_make(stamp_t *S, int h, double a, int trunk, double psi, double e) {
    double ph = psi * M_PI / 180, pe = e * M_PI / 180;
    double Fx = -cos(ph), Fz = -sin(ph), Rx = Fz, Rz = -Fx, ce = cos(pe), se = sin(pe);
    double V[3] = { cos(ph) * ce, se, sin(ph) * ce };      /* toward the camera */
    static const double SX[4] = { -1, 1, 1, -1 }, SZ[4] = { -1, -1, 1, 1 };
    double base = trunk ? st_tf : 0.0, P[5][2], top, bot, sc, mx = 0, tw = 0.15;
    int k, X, Y, W, ac;
    double tr[4][2];
    /* the points on the screen (x right, y up), cells */
    for (k = 0; k < 4; k++) {
        double px = SX[k] * a, pz = SZ[k] * a;
        P[k][0] = px * Rx + pz * Rz;
        P[k][1] = base * ce + (px * Fx + pz * Fz) * se;
    }
    P[4][0] = 0; P[4][1] = 1.0 * ce;                       /* the tip */
    top = P[4][1]; bot = 1e9;
    for (k = 0; k < 4; k++) { if (P[k][1] < bot) bot = P[k][1]; if (P[k][1] > top) top = P[k][1]; }
    if (trunk) {                                           /* the trunk: its foot's front and back */
        double ff = 0 + (tw * fabs(Fx) + tw * fabs(Fz)) * se;
        if (-ff < bot) bot = -ff;
        for (k = 0; k < 4; k++) { tr[k][0] = (k == 0 || k == 3 ? -1 : 1) * tw * (fabs(Rx) + fabs(Rz)); tr[k][1] = (k < 2 ? -ff : base * ce); }
    }
    sc = h / (top - bot);                                  /* pixels a cell */
    if (stamp_tc && !trunk) { sc = h / ce; top = ce; h = (int)ceil((top - bot) * sc - 1e-9); }
    if (stamp_fix) { sc = sm_sc; h = (int)ceil((top - bot) * sc - 1e-9); S->tiprow = (int)floor((top - P[4][1]) * sc); }   /* h pixels the tip to the foot's middle; its rows to the foot's near side */
    for (k = 0; k < 5; k++) if (fabs(P[k][0]) > mx) mx = fabs(P[k][0]);
    ac = (int)ceil(mx * sc + 0.5); W = 2 * ac + 1;
    S->w = W; S->ac = ac; S->rows = h; S->px = calloc((size_t)W * h, 1);
    stamps_bytes += ((long)W * h + 1) / 2;                 /* (4 bits a pixel) */
    stamps_made++;
    for (Y = 0; Y < h; Y++)
        for (X = 0; X < W; X++) {
            double x = (X - ac) / sc, y = top - (Y + 0.5) / sc;
            if (trunk && x >= tr[0][0] && x <= tr[1][0] && y >= tr[0][1] && y <= tr[2][1]) S->px[Y * W + X] = 5;
            for (k = 0; k < 4; k++) {                      /* the crown's faces seen (a convex one: they don't overlap) */
                int k2 = (k + 1) & 3, e2, in = 1;
                double n[3], d, T[3][2] = { { P[k][0], P[k][1] }, { P[k2][0], P[k2][1] }, { P[4][0], P[4][1] } }, s0 = 0;
                double ex = (SX[k] + SX[k2]) * 0.5 * a, ez = (SZ[k] + SZ[k2]) * 0.5 * a, hh = 1.0 - base;
                n[0] = ex * hh; n[1] = a * a; n[2] = ez * hh;
                d = n[0] * V[0] + n[1] * V[1] + n[2] * V[2];
                if (d <= 0) continue;
                for (e2 = 0; e2 < 3; e2++) {
                    int b2 = (e2 + 1) % 3;
                    double E = (T[b2][0] - T[e2][0]) * (y - T[e2][1]) - (T[b2][1] - T[e2][1]) * (x - T[e2][0]);
                    if (e2 == 0) s0 = E;
                    else if ((E < 0) != (s0 < 0) && E != 0 && s0 != 0) in = 0;
                }
                if (in) S->px[Y * W + X] = (uint8_t)(k + 1);
            }
        }
}
static void stamps_init(void) {
    int h, a, t, r, e;
    if (getenv("R3D_STAMPDUMP") && !stamp_dump) stamp_dump = fopen(getenv("R3D_STAMPDUMP"), "w");
    if (getenv("R3D_STAMPQS")) stamp_qs = atoi(getenv("R3D_STAMPQS"));
    if (getenv("R3D_STAMPE")) sscanf(getenv("R3D_STAMPE"), "%lf,%lf,%lf", &ST_E[0], &ST_E[1], &ST_E[2]);
    if (stamps_made) return;
    for (h = 1; h <= ST_H; h++)
        for (a = 0; a < ST_NA; a++)
            for (t = 0; t < ST_NT; t++)
                for (r = 0; r < opt_stamprot; r++)
                    for (e = 0; e < opt_stampelev; e++)
                        if (h <= ST_AH[a]) stamp_make(&stamps_set[h][a][t][r][e], h, ST_A[a], t, r * 90.0 / opt_stamprot, opt_stampelev == 1 ? 8 : ST_E[e]);
    fprintf(stderr, "stamps: %d made, %ld bytes at 4 bits a pixel (crowns 1-%d pixels, %d widths, %d views round, %d down)\n",
            stamps_made, stamps_bytes, ST_H, ST_NA, opt_stamprot, opt_stampelev);
}
static int stamp_whole(void);
static void stamps_begin(void) {
    int i;
    stamp_tc = stamp_whole();
    stamps_init();
    if (opt_treescale > 0 && !sm_made) {
        int r, e;
        if (getenv("R3D_SMSC")) sm_sc = atoi(getenv("R3D_SMSC"));
        stamp_fix = 1;
        for (r = 0; r < SM_NR; r++)
            for (e = 0; e < SM_NE; e++) {
                stamp_t *M = &smaster[r][e];
                stamp_make(M, 1, SM_A0, 0, r * 90.0 / SM_NR, SM_E[e]); sm_bytes += ((long)M->w * M->rows + 1) / 2;
                M->kh = (int)lrint(M->rows * 16777216.0 / (4096.0 * sm_sc)); M->kw = (int)lrint(M->w * 16777216.0 / (4096.0 * sm_sc * SM_A0));
                M->acq = (int)lrint(M->ac * 65536.0 / M->w); M->trq = M->tiprow * 65536 / M->rows;
            }
        stamp_fix = 0; sm_made = 1;
        if (opt_masterdump) {                             /* the masters as the specification's table (emu/r3d_masters.h) */
            FILE *f = fopen(opt_masterdump, "w");
            int k, off = 0;
            if (!f) { fprintf(stderr, "can't write %s\n", opt_masterdump); exit(1); }
            fprintf(f, "/* r3d_masters.h -- the scaled stamps' masters (r3d_ref -treescale D -masterdump: made, not written by hand):\n"
                       "   %d turns in a quarter x %d views down, a crown of height 1 and half width %.3f at %d pixels a cell. A master m\n"
                       "   (turn x %d + view): R3M_W x R3M_ROWS pixels at R3M_OFF, a pixel 0 clear or 1-4 a crown's face; its constants\n"
                       "   (r3d_ref.c: stamp_rec). %ld bytes at 4 bits a pixel. Public domain (CC0). */\n#ifndef R3D_MASTERS_H\n#define R3D_MASTERS_H\n#define R3M_N %d\n",
                    SM_NR, SM_NE, SM_A0, sm_sc, SM_NE, sm_bytes, SM_NR * SM_NE);
#define MROW(name, type, field) fprintf(f, "static const " type " " name "[R3M_N] = {"); for (k = 0; k < SM_NR * SM_NE; k++) fprintf(f, "%s %d", k ? "," : "", smaster[k / SM_NE][k % SM_NE].field); fprintf(f, " };\n");
            MROW("R3M_W", "uint8_t", w) MROW("R3M_ROWS", "uint8_t", rows) MROW("R3M_KH", "int32_t", kh) MROW("R3M_KW", "int32_t", kw) MROW("R3M_ACQ", "int32_t", acq) MROW("R3M_TRQ", "int32_t", trq)
            fprintf(f, "static const uint16_t R3M_OFF[R3M_N] = {");
            for (k = 0; k < SM_NR * SM_NE; k++) { fprintf(f, "%s %d", k ? "," : "", off); off += smaster[k / SM_NE][k % SM_NE].w * smaster[k / SM_NE][k % SM_NE].rows; }
            fprintf(f, " };\nstatic const uint8_t R3M_PX[%d] = {", off);
            for (k = 0; k < SM_NR * SM_NE; k++) {
                const stamp_t *M = &smaster[k / SM_NE][k % SM_NE];
                int q;
                for (q = 0; q < M->w * M->rows; q++) fprintf(f, "%s%d,", q % M->w ? "" : "\n", M->px[q]);
            }
            fprintf(f, "\n};\n#endif\n");
            fclose(f);
        }
        fprintf(stderr, "treescale: %d masters (%d turns x %d views down), %ld bytes at 4 bits a pixel\n", SM_NR * SM_NE, SM_NR, SM_NE, sm_bytes);
    }
    if (opt_treescale > 0 && opt_treesmall > 0 && !small_made) small_make();
    nsinst = 0;
    for (i = 0; i < RTX * RTY; i++) nsbin[i] = 0;
}
/* the pine at (x, z) caught: its triangles projected (0: it can't be a stamp, drawn as 3D) */
static int stamp_catch(const camera *c, int x, int z, int f, double r, stats *st) {
    int k, i;
    stamp_cap = 1; cap_n = 0; fc_trunk = 0;
    forest_tree_(c, x, z, f, r, st);
    stamp_cap = 0;
    for (k = 0; k < cap_n; k++)
        for (i = 0; i < 3; i++) { if (cap_v[k][i].cz < ZNEAR) return 0; project(&cap_v[k][i]); }
    return 1;
}
static int cap_front(int k) {
    const vtx *v = cap_v[k];
    return (v[1].x - v[0].x) * (v[2].y - v[0].y) - (v[2].x - v[0].x) * (v[1].y - v[0].y) >= 16;
}
/* a far pine: 1 a stamp (or nothing to draw), 0 drawn as 3D */
static int stamp_add(const camera *c, int x, int z, int f, double r, stats *st) {
    int k, i, nf = 0, h, ai, ti, ri, ei, q, nv = 0, nc = 0, py1, tipx;
    i64 mny = (i64)1 << 40, mxy = -mny;
    double izs = 0, ccx = 0, ccy = 0, ccz = 0, Ht, a, e, psi, best = 1e9;
    sinst_t *in;
    if (!stamp_catch(c, x, z, f, r, st)) return 0;
    if (!cap_n) return 1;
    {
        i64 tmnx = (i64)1 << 40, tmxx = -tmnx, tmxy = -tmnx;
        for (k = 0; k < cap_n; k++) {
            for (i = 0; i < 3; i++) { izs += cap_v[k][i].iz; ccx += cap_v[k][i].cx; ccy += cap_v[k][i].cy; ccz += cap_v[k][i].cz; nv++; }
            if (!cap_front(k)) continue;
            nf++;
            for (i = 0; i < 3; i++) {
                const vtx *v = &cap_v[k][i];
                if (cap_m[k] == 9) { if (v->x < tmnx) tmnx = v->x; if (v->x > tmxx) tmxx = v->x; if (v->y > tmxy) tmxy = v->y; }
                else { if (v->y < mny) mny = v->y; if (v->y > mxy) mxy = v->y; }
            }
        }
        if (!nf || mxy < mny) return 1;
        py1 = (int)((mxy - 8) >> 4);
        h = (int)lrint((mxy - mny) / 16.0);
        if (h < 1) return 1;
        if (h > ST_H) return 0;
        for (k = 0; k < cap_n && cap_m[k] != 7; k++) ;   /* the tip: the crown triangles' third vertex */
        if (k == cap_n) return 1;
        tipx = (int)(cap_v[k][2].x >> 4);
        Ht = (fc_tip - fc_base) * HS / 256.0;
        a = fc_w / (Ht > 1e-6 ? Ht : 1e-6);
        for (ai = -1, i = 0; i < ST_NA; i++) if (h <= ST_AH[i] && fabs(ST_A[i] - a) < best) { best = fabs(ST_A[i] - a); ai = i; }
        if (ai < 0) return 0;
        ti = 0;
        e = c->pitch * 360.0 / 1024 - atan2(ccy / nv, ccz / nv) * 180 / M_PI;
        ei = opt_stampelev <= 1 ? 0 : e < 8 ? 0 : e < 20 ? 1 : 2;
        if (ei >= opt_stampelev) ei = opt_stampelev - 1;
        psi = atan2(c->z / 256.0 - fc_oz, c->x / 256.0 - fc_ox) - fc_th;
        psi = fmod(psi * 180 / M_PI + 720, 360);
        q = (int)floor(psi / 90); psi -= q * 90;
        ri = (int)lrint(psi / (90.0 / opt_stamprot));
        if (ri == opt_stamprot) { ri = 0; q++; }
        q &= 3;
        if (stamp_dump) fprintf(stamp_dump, "%d %.3f %.1f %.1f\n", h, a, r, e);
        if (tmxx >= tmnx && h >= ST_TRUNKH) {             /* the trunk: its columns (one at least, on the tip's), to its foot; (a crown under ST_TRUNKH pixels has none: John, 2026-11-11, "the trunks can draw in the distance with no trees": a far crown is a pixel or two, some of them clear, its trunk a whole brown column) */
            int c0 = (int)((tmnx + 8) >> 4), c1 = (int)((tmxx - 8) >> 4);
            if (c1 < c0) c0 = c1 = tipx;
            stamp_tr[0] = c0; stamp_tr[1] = c1; stamp_tr[2] = (int)((tmxy - 8) >> 4);
        } else stamp_tr[0] = 1, stamp_tr[1] = 0, stamp_tr[2] = 0;
    }
    if (nsinst == csinst) { csinst = csinst ? csinst * 2 : 4096; sinst = realloc(sinst, sizeof *sinst * csinst); }
    in = &sinst[nsinst++];
    in->S = &stamps_set[h][ai][ti][ri][ei];
    if (!stamps_set[h][ai][ti][ri][ei].used) { stamps_set[h][ai][ti][ri][ei].used = 1; stamps_used++; stamps_ubytes += ((long)in->S->w * h + 1) / 2; }
    stamps_hist[h][ai][ti][ei]++;
    in->h = h; in->dw = 0;
    in->px0 = tipx - in->S->ac; in->py0 = py1 - h + 1;
    in->iz = (int)lrint(izs / nv);
    in->q = q;
    in->tx0 = stamp_tr[0]; in->tx1 = stamp_tr[1]; in->ty1 = stamp_tr[2];
    for (k = 0; k < 6; k++) in->l[k] = 0;
    for (k = 0; k < cap_n; k++) {                          /* its lights: the crown's 4 faces (in their order), the trunk's seen */
        if (cap_m[k] == 7 && nc < 4) in->l[1 + nc++] = cap_s[k];
        else if (cap_m[k] == 9 && cap_front(k) && cap_s[k] > in->l[5]) in->l[5] = cap_s[k];
    }
    if (nc < 4) { nsinst--; return 0; }
    {   /* the haze, as a triangle's set-up puts on (its depth: the tree's mean; 3 x it, as a triangle's 3 vertices) */
        int hz = (int)(((((i64)(3 * ccz / nv)) >> 8) * haze_k) >> 8);
        for (k = 1; k < 6; k++) in->l[k] = (uint8_t)(in->l[k] + hz > 48 ? 48 : in->l[k] + hz);
    }
    (void)nf;
    return 1;
}
static void stamps_finish(const camera *c, stats *st) {
    int i;
    (void)c;
    for (i = 0; i < nsinst; i++) {                         /* the pines to the tiles */
        const sinst_t *I = &sinst[i];
        int w = I->dw ? I->dw : I->S->w, h = I->h + (I->tx1 >= I->tx0 && I->ty1 > I->py0 + I->h - 1 ? I->ty1 - (I->py0 + I->h - 1) : 0), tx, ty;
        if (I->px0 + w - 1 < 0 || I->px0 > SW - 1 || I->py0 + h - 1 < 0 || I->py0 > SH - 1) continue;
        st->stamps++;
        for (ty = (I->py0 < 0 ? 0 : I->py0) / RT; ty <= (I->py0 + h - 1 > SH - 1 ? SH - 1 : I->py0 + h - 1) / RT; ty++)
            for (tx = (I->px0 < 0 ? 0 : I->px0) / RT; tx <= (I->px0 + w - 1 > SW - 1 ? SW - 1 : I->px0 + w - 1) / RT; tx++) {
                int b = ty * RTX + tx;
                if (band_rows && !((band_rows >> ty) & 1)) continue;
                if (nsbin[b] == csbin[b]) { csbin[b] = csbin[b] ? csbin[b] * 2 : 256; sbin[b] = realloc(sbin[b], sizeof(int) * csbin[b]); }
                sbin[b][nsbin[b]++] = i;
                st->sbins++;
            }
    }
    if (stamps_bytes > st->sbytes) st->sbytes = stamps_bytes;
    if (stamps_made > st->smade) st->smade = stamps_made;
}
/* ---- a pine's trunk as a column (-trunkcol; John, 2026-11-11: "Would it make sense to also stamp for the near
 * trunks. The stamps could have two color columns") ----
 * The trunk was a square post, 8 triangles (4 drawn, ~2 faces seen): 13% of the triangles drawn walking, 38%
 * flying low, for a few pixels each; the cost a triangle's set-up and transform, not its pixels. As a column it
 * is two points (its top and its foot), a width from the depth, and a split: the post seen from where the camera
 * is shows one face or two, each a part of the width (|ux| and |uz| of the way to the camera), each its own
 * face's light (the sun's, as the post's faces had, and the haze). Drawn into the tile at one depth, as a stamp.
 * Nothing stored: no BRAM. The lean of a near trunk seen from high up (vertical lines meet in perspective) is
 * left out: a few pixels wide */
static int opt_trunkcol = 0;
typedef struct { int x0, x1, xs, y0, y1, iz; uint8_t ll, lr; } tcol_t;   /* columns x0..xs-1 the left face's, xs..x1 the right's */
static tcol_t *tcol; static int ntcol, ctcol;
static int *tcbin[RTX * RTY], ntcbin[RTX * RTY], ctcbin[RTX * RTY];
static void tcols_begin(void) {
    int i;
    ntcol = 0;
    for (i = 0; i < RTX * RTY; i++) ntcbin[i] = 0;
}
static int tface_light(double ox, double oz, int haze) {   /* a post's face, out (ox, 0, oz): its light as ftri gives it */
    double b = ox * fsun[0] + oz * fsun[2];
    int l;
    if (b < 0) b = 0;
    l = AMB + (int)(b * 40 * (opt_sun ? sun_gain / 256.0 : 1.0));
    if (l > 48) l = 48;
    l += haze;
    return l > 48 ? 48 : l;
}
/* the trunk at (ox, oz) from foot to top (height units), half its width tw cells: 0 can't (near the camera) */
static int tcol_add(const camera *c, double ox, double oz, int foot, int top, double tw, stats *st) {
    vtx vf = transform_q(c, (i64)(ox * 256), (i64)(oz * 256), (i64)foot * 256);
    vtx vt = transform_q(c, (i64)(ox * 256), (i64)(oz * 256), (i64)top * 256);
    double ux, uz, ul, czm, hw, xc, Rx, Rz, wx, wz, px_, pz_, left_w, tot;
    int haze, l1, l2, fx, fz, x0, x1, xs, y0, y1, tx, ty;
    tcol_t *T;
    if (vf.cz < ZNEAR || vt.cz < ZNEAR) return 0;
    project(&vf); project(&vt);
    ux = c->x / 256.0 - ox; uz = c->z / 256.0 - oz; ul = sqrt(ux * ux + uz * uz);
    if (ul < 1e-6) return 0;
    ux /= ul; uz /= ul;
    czm = (vf.cz + vt.cz) / 2.0;
    hw = tw * (fabs(ux) + fabs(uz)) * 256.0 * opt_focal / czm;   /* half the post's width on the screen, pixels */
    xc = (vf.x + vt.x) / 32.0;                                   /* its centre, pixels */
    /* the faces seen: the x one (out sign(ux), width |ux|), the z one (out sign(uz), width |uz|); which is left:
       the one whose middle lies further along the screen's left (the camera's right is (cos yaw, -sin yaw)) */
    fx = ux >= 0 ? 1 : -1; fz = uz >= 0 ? 1 : -1;
    Rx = sinq(c->yaw + 256, cam_yf) / 16384.0; Rz = -sinq(c->yaw, cam_yf) / 16384.0;
    px_ = fx * Rx; pz_ = fz * Rz;                                 /* the faces' middles along the right */
    wx = fabs(ux); wz = fabs(uz); tot = wx + wz;              /* (a face toward the camera: all of it) */
    haze = (int)(((((i64)(3 * czm)) >> 8) * haze_k) >> 8);
    if (px_ < pz_) { left_w = wx / tot; l1 = tface_light(fx, 0, haze); l2 = tface_light(0, fz, haze); }
    else { left_w = wz / tot; l1 = tface_light(0, fz, haze); l2 = tface_light(fx, 0, haze); }
    x0 = (int)ceil(xc - hw - 0.5); x1 = (int)floor(xc + hw - 0.5);   /* the pixels whose centres are inside */
    y0 = (int)ceil(vt.y / 16.0 - 0.5); y1 = (int)floor(vf.y / 16.0 - 0.5);
    if (x1 < x0 || y1 < y0) return 1;                             /* (no pixel centre inside: nothing) */
    xs = (int)lrint(xc - hw - 0.5 + 2 * hw * left_w) + 1;
    if (xs < x0) xs = x0;
    if (xs > x1 + 1) xs = x1 + 1;
    if (x1 < 0 || x0 > SW - 1 || y1 < 0 || y0 > SH - 1) return 1;
    if (ntcol == ctcol) { ctcol = ctcol ? ctcol * 2 : 4096; tcol = realloc(tcol, sizeof *tcol * ctcol); }
    T = &tcol[ntcol];
    T->x0 = x0; T->x1 = x1; T->xs = xs; T->y0 = y0; T->y1 = y1;
    T->iz = (vf.iz + vt.iz) / 2;
    T->ll = (uint8_t)l1; T->lr = (uint8_t)l2;
    st->tcols++;
    for (ty = (y0 < 0 ? 0 : y0) / RT; ty <= (y1 > SH - 1 ? SH - 1 : y1) / RT; ty++)
        for (tx = (x0 < 0 ? 0 : x0) / RT; tx <= (x1 > SW - 1 ? SW - 1 : x1) / RT; tx++) {
            int b = ty * RTX + tx;
            if (band_rows && !((band_rows >> ty) & 1)) continue;
            if (ntcbin[b] == ctcbin[b]) { ctcbin[b] = ctcbin[b] ? ctcbin[b] * 2 : 256; tcbin[b] = realloc(tcbin[b], sizeof(int) * ctcbin[b]); }
            tcbin[b][ntcbin[b]++] = ntcol;
            st->tcbins++;
        }
    ntcol++;
    return 1;
}
static void forest_tree(const camera *c, int x, int z, int f, double r, stats *st) {   /* (its kind, for measuring) */
    int was = cur_kind;
    cur_kind = FPINE(f) && !opt_cellforest ? K_PINE : K_BROAD;
    if (opt_treestamp > 0 && FPINE(f) && !opt_cellforest
        && r > opt_treestamp + ((hash2(x * 89 + 5, z * 97 + 3) & 1023) / 1023.0 - 0.5) * opt_stampband
        && stamp_add(c, x, z, f, r, st)) { cur_kind = was; return; }
    forest_tree_(c, x, z, f, r, st);
    cur_kind = was;
}
static int tree_ground(int x, int z, int g, double r);
static int tree_mesh(void);
static void forest_tree_(const camera *c, int x, int z, int f, double r, stats *st) {
    int pine = FPINE(f) && !opt_cellforest, R = pine ? PINE_R : TREE_R;
    int H = fheight[f], g = tree_ground(x, z, CELL(hgtg, x, z), r), lid = pine ? g : g + ffloor[f], base, tip, k, foot = g - 1;
    double FD = pine ? PINE_FADE : 6, fade = r < R - FD ? 1.0 : (R - r) / FD, jx, jz, jh, w, ox, oz, thin = 1;
    vtx vb[4], vt;
    jx = ((hash2(x * 17 + 3, z * 29 + 7) & 255) / 255.0 - 0.5) * 0.5;
    jz = ((hash2(x * 23 + 5, z * 13 + 1) & 255) / 255.0 - 0.5) * 0.5;
    jh = (hash2(x * 37 + 11, z * 41 + 9) & 255) / 255.0;
    tip = H <= 13 ? g + 13 + (int)lrint(1.5 * jh) : g + (int)lrint(H * (1.2 + 0.3 * jh));
    if (pine && r > PINE_DENSE) {
        /* thinned past PINE_DENSE: a pine stays while its rank (its own hash) is under the density, the
           few that are left growing wider to fill the gaps; one going shrinks away over a short
           stretch as the density passes its rank, so none pops */
        double dens = (PINE_DENSE / r) * (PINE_DENSE / r), rank = (hash2(x * 59 + 7, z * 83 + 29) & 1023) / 1024.0, keep;
        if (rank >= dens) return;
        keep = (dens - rank) / (0.08 * dens);
        if (keep < 1) fade *= keep;                       /* (shrinks it, below) */
        thin = 1 / sqrt(dens);                            /* how much wider, to cover */
    }
    if (pine) {                                           /* the crown raised on its trunk */
        /* the trunk's height: full within 28 cells, none past 36 (the crown down to the ground there:
           a crown on no trunk would float, sky under it on a skyline) */
        /* (tried 2026-11-09: no trunks on the inner pines at all: 12% fewer triangles beside a forest, nothing
           further out, where the inner ones had none anyway; John: not worth it) */
        double TR = CELL(fdist, x, z) <= PINE_EDGE_W ? PINE_EDGE_R : PINE_TRUNK_R, HB = PINE_TRUNK_BAND / 2.0;
        double kt = r < TR - HB ? 1.0 : r > TR + HB ? 0.0 : (TR + HB - r) / (2 * HB);
        /* far off the ground is drawn from the coarse rings, up to several units under the fine ground:
           sunk deeper with the distance (2 units at 36 cells, 10 at 104) so no crown hangs over sky; a trunk
           kept out there reaches as far down instead, so it stands on that ground, not over a gap */
        double sinkp = 2 + (!tree_mesh() && r > PINE_TRUNK_R + 4 ? (r - PINE_TRUNK_R - 4) / (104.0 - PINE_TRUNK_R - 4) * 8 : 0);   /* (the mesh: it stands on the drawn ground, tree_ground: no deeper) */
        base = g + (int)lrint((PINE_TRUNK * (0.8 + 0.4 * jh) * kt - sinkp * (1 - kt)) * fade);
        foot = g - 1 - (int)lrint((sinkp - 2) * kt);
        tip = g + (int)lrint((tip - g) * fade);
        if (CELL(fdist, x, z) <= 1) tip = base + (tip - base) * 3 / 4;   /* smaller at the edge */
        if (tip <= base + 1) return;
    } else {
        base = lid - H / 4;                               /* sunk into the low wood's top */
        if (CELL(fdist, x, z) <= 1) tip = base + (tip - base) * 2 / 3;
        tip = (int)lrint(lid + (tip - lid) * fade);
        if (tip <= lid) return;
    }
    w = (H <= 13 ? 0.6 : 0.75) * (0.85 + 0.3 * jh) * (thin > 2.2 ? 2.2 : thin) * (fade < 1 ? 0.4 + 0.6 * fade : 1);
    ox = x + 0.5 + jx; oz = z + 0.5 + jz;
    if (stamp_cap) { fc_w = w; fc_ox = ox; fc_oz = oz; fc_tip = tip; fc_base = pine ? base : lid; fc_foot = pine ? foot : base; fc_trunk = pine && base > g + 1; }
    if (opt_cull && box_out(c, (int)floor(ox - w * 1.415), (int)ceil(ox + w * 1.415), (int)floor(oz - w * 1.415), (int)ceil(oz + w * 1.415), pine ? foot : base, tip)) return;   /* (turned: its corners out to w root 2) */
    if (pine && base > g + 1 && opt_trunkcol && !stamp_cap && tcol_add(c, ox, oz, foot, base + 1, 0.15, st)) ;   /* -trunkcol: a column */
    else if (pine && base > g + 1) {                      /* the trunk: a square post, the dirt's brown (gone by 36 cells, see kt) */
        static const double SX[4] = { -1, 1, 1, -1 }, SZ[4] = { -1, -1, 1, 1 };
        double tw = 0.15;                                 /* half its width, cells: a few pixels at the walk camera */
        cur_terr = 2;
        cur_kind = K_TRUNK;
        for (k = 0; k < 4; k++) {
            int k2 = (k + 1) & 3;
            double out[3] = { (SX[k] + SX[k2]) / 2, 0, (SZ[k] + SZ[k2]) / 2 };
            i64 ax = (i64)((ox + SX[k] * tw) * 256), az = (i64)((oz + SZ[k] * tw) * 256);
            i64 bx = (i64)((ox + SX[k2] * tw) * 256), bz = (i64)((oz + SZ[k2] * tw) * 256);
            ftri(c, ax, az, foot, bx, bz, foot, bx, bz, base + 1, out, 9, st);
            ftri(c, ax, az, foot, bx, bz, base + 1, ax, az, base + 1, out, 9, st);
        }
        cur_kind = K_PINE;
    }
    /* each pine turned by one of 8 steps of a quarter turn (its cell's hash): with every pyramid square to
       the world, a face toward one way was lit alike on every tree, and along some views the whole wood
       was one flat green (John, 2026-11-08). The core: 8 corner-offset sets in a table. -pinesquare: as before */
    double PX[4], PZ[4];
    {
        static const double SX[4] = { -1, 1, 1, -1 }, SZ[4] = { -1, -1, 1, 1 };
        double th = opt_pinesquare ? 0 : (hash2(x * 53 + 7, z * 71 + 3) & 7) * (M_PI / 2) / 8, cs = cos(th), sn = sin(th);
        if (stamp_cap) fc_th = th;
        for (k = 0; k < 4; k++) { PX[k] = SX[k] * cs - SZ[k] * sn; PZ[k] = SX[k] * sn + SZ[k] * cs; }
    }
    for (k = 0; k < 4; k++)
        vb[k] = transform_q(c, (i64)((ox + PX[k] * w) * 256), (i64)((oz + PZ[k] * w) * 256), (i64)base * 256);
    vt = transform_q(c, (i64)(ox * 256), (i64)(oz * 256), (i64)tip * 256);
    cur_terr = 2;                                        /* scenery: stands out of the lid the shadows are laid on */
    for (k = 0; k < 4; k++) {
        int k2 = (k + 1) & 3, l;
        double ex = (PX[k] + PX[k2]) * 0.5 * w, ez = (PZ[k] + PZ[k2]) * 0.5 * w;
        double hh = (tip - base) * HS / 256.0, nx = ex * hh, nz = ez * hh, ny = w * w, nl = sqrt(nx * nx + ny * ny + nz * nz), b;
        b = (nx * fsun[0] + ny * fsun[1] + nz * fsun[2]) / nl;
        /* the light wrapped (John, 2026-11-08: a backlit wood was one flat green, every face seen at 0, the
           ambient alone): a face a little turned from the sun still takes some, (b + W) / (1 + W), so the
           faces in shade differ by their turn; and each tree its own small offset, +-3/16 of a level, from
           its hash. -pinesquare: neither, as before */
        if (!opt_pinesquare) b = (b + 0.35) / 1.35;
        if (b < 0) b = 0;
        l = AMB + (int)(b * 40 * (opt_sun ? sun_gain / 256.0 : 1.0));
        if (!opt_pinesquare) l += (int)((hash2(x * 29 + 11, z * 37 + 5) >> 4) % 7) - 3;
        if (l < 0) l = 0;
        if (l > 48) l = 48;
        triangle(&vb[k2], &vb[k], &vt, 7, l, st);       /* clockwise on the screen from outside */
    }
}
/* ---- the forests as rounded objects (John: large objects, not on a sprite, rounded at the corners,
 * sitting at the terrain's height): each forest's outline is the 0.5 contour of its blurred mask (fv),
 * traced by marching squares, so its corners are round, not the cells' staircase. Its top fills the
 * contour at the forest's floor over the ground; its rim hangs from every contour point in rings, out
 * to a bulge at mid-height (FBULGE past the outline) and back in to a foot sunk into the ground, each
 * point's outward from the field's slope there, so the bulge follows the outline round the corners.
 * The top is ground to the checks (it takes the model shadows), the rim scenery. -cellforest: the
 * lids and walls of before. */
static double fvat(double x, double z) {                 /* the field, bilinear, at (x, z) cells */
    int ix = (int)floor(x), iz = (int)floor(z);
    double fx = x - ix, fz = z - iz;
    return (CELL(fv, ix, iz) * (1 - fx) + CELL(fv, ix + 1, iz) * fx) * (1 - fz) + (CELL(fv, ix, iz + 1) * (1 - fx) + CELL(fv, ix + 1, iz + 1) * fx) * fz;
}
static int fnear(int x, int z) {                         /* the forest at or nearest a cell (its 5 x 5) */
    int r, i, j;
    for (r = 0; r <= 2; r++)
        for (j = -r; j <= r; j++)
            for (i = -r; i <= r; i++) if (CELL(fid, x + i, z + j)) return CELL(fid, x + i, z + j);
    return 0;
}
static void fobj_cell(const camera *c, int x, int z, double lift, stats *st) {
    static const int CX[4] = { 0, 1, 1, 0 }, CZ[4] = { 0, 0, 1, 1 };   /* counter-clockwise from above */
    double v[4], px[8], pz[8];
    int inside[4], n = 0, k, f = fnear(x, z), any = 0, ein[8], F;
    if (!f) return;
    F = (int)lrint(ffloor[f] * lift);
    for (k = 0; k < 4; k++) { v[k] = CELL(fv, x + CX[k], z + CZ[k]); inside[k] = v[k] >= 0.5; any |= inside[k]; }
    if (!any) return;
    for (k = 0; k < 4; k++) {                             /* the inside polygon, corners and crossings in order */
        int k2 = (k + 1) & 3;
        if (inside[k]) { px[n] = x + CX[k]; pz[n] = z + CZ[k]; ein[n] = -1; n++; }
        if (inside[k] != inside[k2]) {
            double t = (0.5 - v[k]) / (v[k2] - v[k]);
            px[n] = x + CX[k] + (CX[k2] - CX[k]) * t; pz[n] = z + CZ[k] + (CZ[k2] - CZ[k]) * t;
            ein[n] = inside[k] ? 1 : 0;                   /* 1: leaving the inside here, 0: coming back in */
            n++;
        }
    }
    {   /* the top: a fan, the ground's height plus the floor at each corner */
        static const double UP[3] = { 0, 1, 0 };
        int h[8];
        for (k = 0; k < n; k++) h[k] = (int)lrint(ground8((i64)(px[k] * 256), (i64)(pz[k] * 256)) / 256.0) + F;
        cur_terr = 3;                                    /* a wood's top: takes the models' shadows, not its own crease */
        for (k = 1; k + 1 < n; k++)
            ftri(c, (i64)(px[0] * 256), (i64)(pz[0] * 256), h[0], (i64)(px[k] * 256), (i64)(pz[k] * 256), h[k],
                 (i64)(px[k + 1] * 256), (i64)(pz[k + 1] * 256), h[k + 1], UP, 7, st);
    }
    cur_terr = 2;
    for (k = 0; k < n; k++) {                             /* the rim: under each stretch of contour (leave -> come back) */
        int k2 = (k + 1) % n, r;
        double a[2], b[2], na[2], nb[2], ga, gb;
        /* the rings, a hedge's (John: exaggerated, narrower at the bottom): the foot tucked in under the
           outline, out to a big bulge above the middle, a shoulder, and back to the outline at the top */
        static const double OUTF[5] = { -0.15, 0.45, 0.8, 0.6, 0.0 }, UPF[5] = { -0.08, 0.25, 0.55, 0.85, 1.0 };
        static const double OUTY[4] = { -0.9, -0.4, 0.4, 0.9 };   /* each band's facing: under, low, high, over */
        if (ein[k] != 1 || ein[k2] != 0) continue;
        a[0] = px[k]; a[1] = pz[k]; b[0] = px[k2]; b[1] = pz[k2];
        {   /* each end's outward: down the field's slope */
            int e;
            for (e = 0; e < 2; e++) {
                double *q = e ? b : a, *nn = e ? nb : na, gx, gz, gl;
                gx = fvat(q[0] + 0.25, q[1]) - fvat(q[0] - 0.25, q[1]);
                gz = fvat(q[0], q[1] + 0.25) - fvat(q[0], q[1] - 0.25);
                gl = hypot(gx, gz);
                if (gl < 1e-9) { nn[0] = b[1] - a[1]; nn[1] = a[0] - b[0]; gl = hypot(nn[0], nn[1]); nn[0] /= gl; nn[1] /= gl; }
                else { nn[0] = -gx / gl; nn[1] = -gz / gl; }
            }
        }
        ga = ground8((i64)(a[0] * 256), (i64)(a[1] * 256)) / 256.0; gb = ground8((i64)(b[0] * 256), (i64)(b[1] * 256)) / 256.0;
        {   /* the crease under the overhang: a shadow on the ground from the tucked-in foot out past the
               bulge (seen from above, the undercut faces away and is culled). A shadow, not a colour: the
               ground keeps its own and loses the sun's part of its light, as under a model; a band of
               dark moss looked like a solid brown base round the wood (John) */
            static const double UPV[3] = { 0, 1, 0 };
            double l0 = OUTF[0] * (lift > 0.99 ? 1 : lift), l1 = 0.95 * (lift > 0.99 ? 1 : lift);
            i64 a0x = (i64)((a[0] + na[0] * l0) * 256), a0z = (i64)((a[1] + na[1] * l0) * 256);
            i64 b0x = (i64)((b[0] + nb[0] * l0) * 256), b0z = (i64)((b[1] + nb[1] * l0) * 256);
            i64 a1x = (i64)((a[0] + na[0] * l1) * 256), a1z = (i64)((a[1] + na[1] * l1) * 256);
            i64 b1x = (i64)((b[0] + nb[0] * l1) * 256), b1z = (i64)((b[1] + nb[1] * l1) * 256);
            int ha0 = (int)lrint(ground8(a0x, a0z) / 256.0) + 1, hb0 = (int)lrint(ground8(b0x, b0z) / 256.0) + 1;
            int ha1 = (int)lrint(ground8(a1x, a1z) / 256.0) + 1, hb1 = (int)lrint(ground8(b1x, b1z) / 256.0) + 1;
            cur_shadow = 2;
            ftri(c, a0x, a0z, ha0, b0x, b0z, hb0, b1x, b1z, hb1, UPV, 8, st);
            ftri(c, a0x, a0z, ha0, b1x, b1z, hb1, a1x, a1z, ha1, UPV, 8, st);
            cur_shadow = 0;
        }
        for (r = 0; r < 4; r++) {                         /* the bands between rings r and r + 1 */
            double out[3] = { (na[0] + nb[0]) / 2, OUTY[r], (na[1] + nb[1]) / 2 };
            double o0 = OUTF[r] * (lift > 0.99 ? 1 : lift), o1 = OUTF[r + 1] * (lift > 0.99 ? 1 : lift);
            i64 a0x = (i64)((a[0] + na[0] * o0) * 256), a0z = (i64)((a[1] + na[1] * o0) * 256);
            i64 b0x = (i64)((b[0] + nb[0] * o0) * 256), b0z = (i64)((b[1] + nb[1] * o0) * 256);
            i64 a1x = (i64)((a[0] + na[0] * o1) * 256), a1z = (i64)((a[1] + na[1] * o1) * 256);
            i64 b1x = (i64)((b[0] + nb[0] * o1) * 256), b1z = (i64)((b[1] + nb[1] * o1) * 256);
            int ha0 = (int)lrint(ga + F * UPF[r] - (r == 0)), hb0 = (int)lrint(gb + F * UPF[r] - (r == 0));
            int ha1 = (int)lrint(ga + F * UPF[r + 1]), hb1 = (int)lrint(gb + F * UPF[r + 1]);
            int m = r == 0 ? 8 : 7;                       /* the foot dark moss (hidden under the bulge), the rest the forest's green: the light darkens the underside */
            ftri(c, a0x, a0z, ha0, b0x, b0z, hb0, b1x, b1z, hb1, out, m, st);
            ftri(c, a0x, a0z, ha0, b1x, b1z, hb1, a1x, a1z, ha1, out, m, st);
        }
    }
}
/* ---- the pines in clusters (-clusters; John, 2026-11-10/11: trees "decoupled from a specific FPGA state ... treat
 * them as 3d objects, we will also cluster them into single 3d objects (slicing on a large enough per region
 * setup)") ----
 * Step 1, the scan: each 8 x 8 block's pines baked into a cluster, a header (its box: the ground's low and the
 * tips' high, the count, 4 B) and 2 B a pine (its cell in the block, 6 bits; its ground, 8; its edge, 2), sorted
 * by the pine's thinning rank. A pass reads a visible cluster's header, then the pines that can be drawn at its
 * nearest distance: all of them within PINE_DENSE, past it the first (40 / r)^2 of them (the list's head: a
 * pine stays while its rank is under the density), and past the reach none. Before, the core read every
 * cell of a visible forest block, 4 B a cell, whatever was in it. The low woods' blocks keep that read (their
 * rounded objects are built from the cells). The pines drawn are the same: the picture doesn't change.
 * The pine's other numbers (its jitter, height, turn, light offset, rank) stay its cell's hashes, the core's
 * hash unit's.
 * Far, a second level: 32 x 32-cell clusters (4 x 4 of the first) holding only the pines that can show past
 * SUPER_R (rank under (40 / SUPER_R)^2: 39% of them), 3 B a pine (its cell in the 32 x 32, 10 bits; its ground;
 * its edge), sorted by rank: past SUPER_R a pass reads one header for 16 blocks, then the head of its list */
#define SUPER_R 64
static int opt_clusters = 0;
typedef struct { uint8_t lo, hi; uint16_t n; uint8_t *idx; uint16_t *rank; uint8_t wood; } fclus_t;
static fclus_t *fclus;
typedef struct { uint8_t lo, hi; uint16_t n; uint16_t *idx; uint16_t *rank; } fsup_t;
static fsup_t *fsup;
static long fsup_pines, fsup_bytes;
static long fclus_pines, fclus_n, fclus_bytes;
static uint16_t pine_rank(int x, int z) { return (uint16_t)(hash2(x * 59 + 7, z * 83 + 29) & 1023); }
static void clusters_bake(void) {
    int nb = GN / 8, bx, bz;
    fclus = calloc((size_t)nb * nb, sizeof *fclus);
    for (bz = 0; bz < nb; bz++)
        for (bx = 0; bx < nb; bx++) {
            fclus_t *C = &fclus[bz * nb + bx];
            int x, z, n = 0, lo = 255, hi = 0, i, j;
            uint8_t ix[64]; uint16_t rk[64];
            for (z = bz * 8; z < bz * 8 + 8; z++)
                for (x = bx * 8; x < bx * 8 + 8; x++) {
                    int f = CELL(fid, x, z), fn = f ? f : fnear(x, z), g = CELL(hgtg, x, z);
                    if (fn && !FPINE(fn)) C->wood = 1;
                    if (!f || !FPINE(f)) continue;
                    {   /* (the box: the ground under it, sunk a little, to the tallest tip) */
                        int t = g + (int)ceil(fheight[f] * 1.5) + 2;
                        if (g - 12 < lo) lo = g - 12 < 0 ? 0 : g - 12;
                        if (t > hi) hi = t > 255 ? 255 : t;
                    }
                    ix[n] = (uint8_t)((z - bz * 8) * 8 + (x - bx * 8)); rk[n] = pine_rank(x, z); n++;
                }
            if (!n) continue;
            for (i = 1; i < n; i++)                       /* by rank */
                for (j = i; j > 0 && rk[j] < rk[j - 1]; j--) { uint16_t t = rk[j]; uint8_t u = ix[j]; rk[j] = rk[j - 1]; ix[j] = ix[j - 1]; rk[j - 1] = t; ix[j - 1] = u; }
            C->n = (uint16_t)n; C->lo = (uint8_t)lo; C->hi = (uint8_t)hi;
            C->idx = malloc(n); C->rank = malloc(n * sizeof *C->rank);
            memcpy(C->idx, ix, n); memcpy(C->rank, rk, n * sizeof *rk);
            fclus_pines += n; fclus_n++; fclus_bytes += 4 + 2L * n;
        }
    {   /* the far level */
        int ns = GN / 32, sx, sz, lim = (int)ceil((PINE_DENSE / (double)SUPER_R) * (PINE_DENSE / (double)SUPER_R) * 1024);
        fsup = calloc((size_t)ns * ns, sizeof *fsup);
        for (sz = 0; sz < ns; sz++)
            for (sx = 0; sx < ns; sx++) {
                fsup_t *S = &fsup[sz * ns + sx];
                int n = 0, lo = 255, hi = 0, i, j, a, b;
                static uint16_t ix[1024], rk[1024];
                for (b = 0; b < 4; b++)
                    for (a = 0; a < 4; a++) {
                        const fclus_t *C = &fclus[(sz * 4 + b) * nb + sx * 4 + a];
                        if (!C->n) continue;
                        if (C->lo < lo) lo = C->lo;
                        if (C->hi > hi) hi = C->hi;
                        for (i = 0; i < C->n && C->rank[i] < lim; i++) {
                            int cxx = a * 8 + (C->idx[i] & 7), czz = b * 8 + (C->idx[i] >> 3);
                            ix[n] = (uint16_t)(czz * 32 + cxx); rk[n] = C->rank[i]; n++;
                        }
                    }
                if (!n) continue;
                for (i = 1; i < n; i++)
                    for (j = i; j > 0 && rk[j] < rk[j - 1]; j--) { uint16_t t = rk[j], u = ix[j]; rk[j] = rk[j - 1]; ix[j] = ix[j - 1]; rk[j - 1] = t; ix[j - 1] = u; }
                S->n = (uint16_t)n; S->lo = (uint8_t)lo; S->hi = (uint8_t)hi;
                S->idx = malloc(n * sizeof *S->idx); S->rank = malloc(n * sizeof *S->rank);
                memcpy(S->idx, ix, n * sizeof *ix); memcpy(S->rank, rk, n * sizeof *rk);
                fsup_pines += n; fsup_bytes += 4 + 3L * n;
            }
    }
    fprintf(stderr, "clusters: %ld pines in %ld clusters, %ld bytes (4 a header, 2 a pine); far, %ld pines, %ld bytes (3 a pine)\n",
            fclus_pines, fclus_n, fclus_bytes, fsup_pines, fsup_bytes);
}
/* the editor's: the heights of cells x0..x1, z0..z1 moved: the boxes of the clusters over them made again (their
   pines are the forests', which a height edit doesn't change) */
static void clusters_rebox(int x0, int z0, int x1, int z1) {
    int nb = GN / 8, ns = GN / 32, bx, bz, sx, sz;
    if (!fclus) return;
    for (bz = (z0 >> 3) - 1; bz <= (z1 >> 3) + 1; bz++)
        for (bx = (x0 >> 3) - 1; bx <= (x1 >> 3) + 1; bx++) {
            fclus_t *C = &fclus[(bz & (nb - 1)) * nb + (bx & (nb - 1))];
            int i, lo = 255, hi = 0;
            for (i = 0; i < C->n; i++) {
                int x = bx * 8 + (C->idx[i] & 7), z = bz * 8 + (C->idx[i] >> 3), g = CELL(hgtg, x, z), f = CELL(fid, x, z);
                int t = g + (int)ceil(fheight[f] * 1.5) + 2;
                if (g - 12 < lo) lo = g - 12 < 0 ? 0 : g - 12;
                if (t > hi) hi = t > 255 ? 255 : t;
            }
            if (C->n) { C->lo = (uint8_t)lo; C->hi = (uint8_t)hi; }
        }
    for (sz = (z0 >> 5) - 1; sz <= (z1 >> 5) + 1; sz++)
        for (sx = (x0 >> 5) - 1; sx <= (x1 >> 5) + 1; sx++) {
            fsup_t *S = &fsup[(sz & (ns - 1)) * ns + (sx & (ns - 1))];
            int a, b, lo = 255, hi = 0;
            for (b = 0; b < 4; b++)
                for (a = 0; a < 4; a++) {
                    const fclus_t *C = &fclus[((sz * 4 + b) & (nb - 1)) * nb + ((sx * 4 + a) & (nb - 1))];
                    if (!C->n) continue;
                    if (C->lo < lo) lo = C->lo;
                    if (C->hi > hi) hi = C->hi;
                }
            if (S->n) { S->lo = (uint8_t)lo; S->hi = (uint8_t)hi; }
        }
}
/* the forest's reads, once a frame: the band passes share one scan of the clusters and the cells. Only the frame's first
 * pass counts them (forest_reads); the later passes draw from the same visible lists, and what they would read goes to a
 * scratch record. The pictures are the same either way (the drawing is not changed). */
static int forest_reads = 1;
static stats forest_scratch;
#define FRD(st) (forest_reads ? (st) : &forest_scratch)
static double box_dist(int cx, int cz, int x0, int z0, int n) {   /* the nearest cell of an n x n box at (x0, z0) */
    double dx = cx < x0 ? x0 - cx : cx > x0 + n - 1 ? cx - (x0 + n - 1) : 0, dz = cz < z0 ? z0 - cz : cz > z0 + n - 1 ? cz - (z0 + n - 1) : 0;
    return sqrt(dx * dx + dz * dz);
}
static void clus_pines(const camera *c, int cx, int cz, int x0, int z0, int sh, const uint16_t *rk, int n, const void *ix, int wide, double rmin, stats *st) {
    double dens = rmin > PINE_DENSE ? (PINE_DENSE / rmin) * (PINE_DENSE / rmin) : 1.01;
    int lim = (int)ceil(dens * 1024), k, i;
    for (k = 0; k < n && rk[k] < lim; k++) ;           /* the head of the list */
    FRD(st)->sram += (wide ? 3 : 2) * k;
    for (i = 0; i < k; i++) {
        int id = wide ? ((const uint16_t *)ix)[i] : ((const uint8_t *)ix)[i];
        int x = x0 + (id & ((1 << sh) - 1)), z = z0 + (id >> sh), f = CELL(fid, x, z);
        double r = sqrt((double)(x - cx) * (x - cx) + (double)(z - cz) * (z - cz));
        if (r <= FOREST_LOOP && r < PINE_R && opt_trees) forest_tree(c, x, z, f, r, st);
    }
}
/* a pass: the visible clusters' pines drawn, and what's read counted */
static void clusters_draw(const camera *c, int cx, int cz, stats *st) {
    int nb = GN / 8, ns = GN / 32, sx, sz, R = FOREST_LOOP;
    if (!fclus) clusters_bake();
    for (sz = (cz - R) >> 5; sz <= (cz + R) >> 5; sz++)
        for (sx = (cx - R) >> 5; sx <= (cx + R) >> 5; sx++) {
            const fsup_t *S = &fsup[(sz & (ns - 1)) * ns + (sx & (ns - 1))];
            double rs = box_dist(cx, cz, sx * 32, sz * 32, 32);
            int a, b;
            if (rs >= PINE_R) continue;
            if (rs >= SUPER_R) {                          /* far: its own list */
                if (!S->n) continue;
                FRD(st)->blocks++; FRD(st)->sram += 4;
                if (opt_cull && box_out(c, sx * 32, sx * 32 + 32, sz * 32, sz * 32 + 32, S->lo, S->hi)) continue;
                clus_pines(c, cx, cz, sx * 32, sz * 32, 5, S->rank, S->n, S->idx, 1, rs, st);
                continue;
            }
            for (b = 0; b < 4; b++)
                for (a = 0; a < 4; a++) {
                    int bx = sx * 4 + a, bz = sz * 4 + b;
                    const fclus_t *C = &fclus[(bz & (nb - 1)) * nb + (bx & (nb - 1))];
                    double rmin;
                    if (!C->n) continue;
                    rmin = box_dist(cx, cz, bx * 8, bz * 8, 8);
                    if (rmin >= PINE_R) continue;
                    FRD(st)->blocks++; FRD(st)->sram += 4;          /* its header */
                    if (opt_cull && box_out(c, bx * 8, bx * 8 + 8, bz * 8, bz * 8 + 8, C->lo, C->hi)) continue;
                    clus_pines(c, cx, cz, bx * 8, bz * 8, 3, C->rank, C->n, C->idx, 0, rmin, st);
                }
        }
}
/* What the core reads of the forest each pass (counted, not drawn from): the 8 x 8 blocks in the
   loop's reach with any forest (a presence bit each, in block RAM), each tested as a box (its ground's
   bounds and the tallest canopy, 2 B), and a visible block's 64 cells read (id 2 B, ground, cover:
   4 B a cell). The cells' own tests then pick what's drawn, as below. */
static uint8_t fbo_lo[(GN / 8) * (GN / 8)], fbo_hi[(GN / 8) * (GN / 8)], fbo_any[(GN / 8) * (GN / 8)], fbo_made = 0;
static void forest_scan_cost(const camera *c, int cx, int cz, stats *st) {
    int bx, bz, R = FOREST_LOOP, nb = GN / 8;
    if (!fbo_made) {
        int x, z;
        for (bz = 0; bz < nb; bz++)
            for (bx = 0; bx < nb; bx++) {
                int lo = 255, hi = 0, any = 0, top = 0;
                for (z = bz * 8; z < bz * 8 + 8; z++)
                    for (x = bx * 8; x < bx * 8 + 8; x++) {
                        int g = CELL(hgtg, x, z), f = CELL(fid, x, z), t = f ? g + (FPINE(f) ? fheight[f] : ffloor[f]) : g;
                        if (g < lo) lo = g;
                        if (t > top) top = t;
                        any |= f != 0 || fnear(x, z) != 0;
                    }
                hi = top > 255 ? 255 : top;
                fbo_lo[bz * nb + bx] = (uint8_t)lo; fbo_hi[bz * nb + bx] = (uint8_t)hi; fbo_any[bz * nb + bx] = (uint8_t)any;
            }
        fbo_made = 1;
    }
    for (bz = (cz - R) >> 3; bz <= (cz + R) >> 3; bz++)
        for (bx = (cx - R) >> 3; bx <= (cx + R) >> 3; bx++) {
            int k = (bz & (nb - 1)) * nb + (bx & (nb - 1));
            double ddx = bx * 8 + 4 - cx, ddz = bz * 8 + 4 - cz;
            if (!fbo_any[k] || sqrt(ddx * ddx + ddz * ddz) > R + 6) continue;
            if (opt_clusters) { if (!fclus) clusters_bake(); if (!fclus[k].wood) continue; }   /* (-clusters: a pines-only block is its cluster's) */
            FRD(st)->blocks++; FRD(st)->sram += 2;
            if (opt_cull && box_out(c, bx * 8, bx * 8 + 8, bz * 8, bz * 8 + 8, fbo_lo[k] - 8, fbo_hi[k] + 8)) continue;
            FRD(st)->sram += 64 * 4;
        }
}
static int pk_domes_on;                                  /* (tinpack.c: the low woods' bodies drawn from the pack) */
static void domes_draw(const camera *c, stats *st);
static int pk_pines_on;                                  /* (the pines and the low woods' trees: from the pack's blobs, a tile at a time) */
static void pines_draw(const camera *c, stats *st);
static void forest_mesh(const camera *c, stats *st) {
    int cx = (int)((ring_on ? ring_x : c->x) >> 8), cz = (int)((ring_on ? ring_z : c->z) >> 8), dx, dz, lv;   /* (on the rings' centre) */
    sun_q14(c->x, fsun);
    if (opt_treestamp > 0) stamps_begin();
    if (opt_trunkcol) tcols_begin();
    if (!(pk_domes_on && pk_pines_on)) forest_scan_cost(c, cx, cz, st);   /* (the pack's blobs: what they read is counted where they are, no cells scanned) */
    if (opt_clusters) clusters_draw(c, cx, cz, st);
    cur_terr = 1;                                        /* scenery: terrain to the fog and the holes checks */
    if (pk_domes_on) { domes_draw(c, st); cur_terr = 1; }
    if (pk_pines_on && opt_trees && !opt_clusters && !opt_cellforest) { pines_draw(c, st); cur_terr = 1; }
    for (dz = -FOREST_LOOP; dz <= FOREST_LOOP; dz++)      /* near: every quad */
        for (dx = -FOREST_LOOP; dx <= FOREST_LOOP; dx++) {
            int x = cx + dx, z = cz + dz, f = CELL(fid, x, z), nbr[4];
            double r = sqrt((double)(dx * dx + dz * dz)), lift = r < opt_forest_r - opt_forest_rise ? 1.0 : (opt_forest_r - r) / opt_forest_rise;
            if (r > FOREST_LOOP) continue;
            if (r > opt_forest_r && !(f && FPINE(f) && !opt_cellforest)) continue;   /* past the low woods' reach, pines only */
            if (!opt_cellforest) {                       /* the rounded object's piece in this cell (a low wood's) */
                int fn = f ? f : fnear(x, z);
                if (fn && FPINE(fn)) {                    /* a pine forest: its pines, no body */
                    if (f && opt_trees && r < PINE_R && !opt_clusters && !pk_pines_on) forest_tree(c, x, z, f, r, st);   /* (-clusters: drawn from them, below) */
                    continue;
                }
                if (opt_cull && CELL(fv, x, z) < 0.5 && CELL(fv, x + 1, z) < 0.5 && CELL(fv, x, z + 1) < 0.5 && CELL(fv, x + 1, z + 1) < 0.5) continue;
                if (opt_cull) {
                    int g = CELL(hgtg, x, z), F = f ? ffloor[f] : 26;
                    if (box_out(c, x - 1, x + 2, z - 1, z + 2, g - 8, g + F + 8)) continue;
                }
                if (!pk_domes_on) fobj_cell(c, x, z, lift, st);   /* (-tinpack: from the pack, below, whole and at any distance) */
                if (f && opt_trees && r < TREE_R && CELL(fv, x, z) >= 0.75 && CELL(fv, x + 1, z + 1) >= 0.75 && !pk_pines_on) forest_tree(c, x, z, f, r, st);
                continue;
            }
            if (!f) continue;
            nbr[0] = CELL(fid, x, z - 1) == f; nbr[1] = CELL(fid, x + 1, z) == f;
            nbr[2] = CELL(fid, x, z + 1) == f; nbr[3] = CELL(fid, x - 1, z) == f;
            fblock(c, x, z, 1, f, nbr, lift, st);
            if (opt_trees && r < TREE_R) forest_tree(c, x, z, f, r, st);
        }
    for (lv = 0; lv < opt_flod; lv++) {                   /* far: the blocks (-flod N: the levels, 1 = 4 x 4 only) */
        int B = 4 << lv, nb = GN / B, R = lv ? FOREST_R3 : FOREST_R2, Rin = lv ? FOREST_R2 : FOREST_R1;
        const uint16_t *tb = lv ? fblk8 : fblk4;
        int bx0 = (cx - R) / B - 1, bz0 = (cz - R) / B - 1, bx, bz;
        for (bz = bz0; bz <= bz0 + 2 * R / B + 2; bz++)
            for (bx = bx0; bx <= bx0 + 2 * R / B + 2; bx++) {
                int mx = (bx % nb + nb) % nb, mz = (bz % nb + nb) % nb, f = tb[mz * nb + mx], nbr[4];
                double ddx = bx * B + B / 2.0 - cx, ddz = bz * B + B / 2.0 - cz, r = sqrt(ddx * ddx + ddz * ddz);
                if (!f || r <= Rin || r > R) continue;
                nbr[0] = tb[((mz + nb - 1) % nb) * nb + mx] == f; nbr[1] = tb[mz * nb + (mx + 1) % nb] == f;
                nbr[2] = tb[((mz + 1) % nb) * nb + mx] == f;      nbr[3] = tb[mz * nb + (mx + nb - 1) % nb] == f;
                fblock(c, bx * B, bz * B, B, f, nbr, 1.0, st);
            }
    }
    cur_terr = 1;
}

static void mesh_sprites(const camera *c, stats *st) {
    double sun[3];
    int i;
    nswtri = 0;
    sun_q14(c->x, sun);
    cur_terr = 0;
    for (i = 0; i < nmoam; i++) if (moam[i].flags & MS_SHOW) sprite_draw(c, &moam[i], sun, st);
    cur_terr = 1;
}

/* the flight's sprites (fly -sprites): towns on land near the route, two
 * walkers round each (a speed and a turn rate: the core walks them), and
 * the player's airship, which the game places ahead of the camera each frame */
static int ship_slot = -1;
static void fly_sprites_init(void) {
    int a, r, n = 0;
    nmoam = 0;
    for (r = 42; r <= 78; r += 36)
        for (a = 0; a < 1024 && n < 8; a += 128) {
            int x = 128 + (int)lrint(r * cos((a + r * 4) * 2 * M_PI / 1024)), z = 128 + (int)lrint(r * sin((a + r * 4) * 2 * M_PI / 1024));
            int h = CELL(hgtg, x, z), ok = h > SEA + 8 && h < 140, i, j, k;
            for (j = -3; j <= 3 && ok; j++)
                for (i = -3; i <= 3; i++) if (abs(CELL(hgtg, x + i, z + j) - h) > 14 || CELL(hraw, x + i, z + j) < SEA) ok = 0;
            if (!ok) continue;
            moam[nmoam] = (msprite){ 0, MS_SHOW | MS_SHADOW | MS_GROUND, x * 256, z * 256, 0, (uint16_t)(a * 3 & 1023), 0, 0, 16, 0, 0, 0, 0, 0 };
            nmoam++; n++;
            for (k = 0; k < 2; k++) {
                int ang = k * 512 + a;
                moam[nmoam] = (msprite){ 1, MS_SHOW | MS_SHADOW | MS_GROUND, (int32_t)((x + 4.5 * cos(ang * 2 * M_PI / 1024)) * 256),
                                         (int32_t)((z + 4.5 * sin(ang * 2 * M_PI / 1024)) * 256), 0, (uint16_t)((256 - ang) & 1023), 0, 0, 12,
                                         0, 0, 0, (int8_t)(k ? 4 : -4), 10 };
                nmoam++;
            }
        }
    ship_slot = nmoam;
    moam[nmoam++] = (msprite){ 2, MS_SHOW | MS_SHADOW, 0, 0, 0, 0, 0, 0, 16, 0, 0, 0, 0, 0 };
}
static void fly_ship(const camera *c, int f) {   /* the game: the airship 9 cells ahead, 3 down, banking gently */
    msprite *s = &moam[ship_slot];
    s->x = (int32_t)(c->x + ((9 * 256 * (i64)sinq(c->yaw, cam_yf)) >> 14));
    s->z = (int32_t)(c->z + ((9 * 256 * (i64)sinq(c->yaw + 256, cam_yf)) >> 14));
    s->y = (int32_t)((c->y - 3 * 256) * 256 / HS);
    s->yaw = (uint16_t)((c->yaw - 256) & 1023);
    s->roll = (uint16_t)((int)lrint(14 * sin(f * 0.05)) & 1023);
}

/* ---- ground fog zones (the snapshot's, from the world engine) ----
 * A zone: centre, radius, the fog's top (height x 256) and a density
 * (16ths). Drawn as one see-through sheet at the top over the zone, a
 * grid of max(2, radius/8)-cell quads, both sides (from above or inside).
 * A vertex's opacity: the density x how deep the ground is under the top
 * (full at FOG_DEEP cells), more at a slant (1/sin of the look down,
 * floored at 0.15) x a soft edge (the outer 35% of the radius); none
 * where the ground is over the top, so hills stand out of it. The sky's
 * colour, brighter: it takes the time of day with the palette. */
typedef struct { i64 x, z, top8; int radius, density, on; } fogzone_t;
static fogzone_t fsnap[8];
static int nfsnap, opt_fogbreak = 0;
#define FOG_DEEP 3.0

static double fog_alpha(const fogzone_t *F, const camera *c, double x, double z) {   /* cells; 0..16 */
    double d = hypot(x - F->x / 256.0, z - F->z / 256.0), edge, thick, dy, dist3, sl, a;
    if (d >= F->radius) return 0;
    edge = (F->radius - d) / (0.35 * F->radius);
    if (edge > 1) edge = 1;
    thick = (F->top8 - ground8((i64)(x * 256), (i64)(z * 256))) * HS / 65536.0;
    if (thick <= 0) return 0;
    dy = F->top8 * HS / 65536.0 - c->y / 256.0;
    dist3 = sqrt(pow(x - c->x / 256.0, 2) + pow(z - c->z / 256.0, 2) + dy * dy) + 1e-9;
    sl = fabs(dy) / dist3;
    if (sl < 0.15) sl = 0.15;
    a = thick / FOG_DEEP / sl;
    if (a > 1) a = 1;
    a *= F->density * edge;
    return opt_fogbreak ? 16 - a : a;                    /* -fogbreak: inverted, must fail `fogcheck` */
}

static void fog_zones(const camera *c, stats *st) {
    int z, i, j, k, t;
    cur_terr = 0; cur_a = 16;
    for (z = 0; z < nfsnap; z++) {
        const fogzone_t *F = &fsnap[z];
        int S, n, X0, Z0, top = (int)(F->top8 >> 8);
        if (!F->on || F->radius <= 0 || F->density <= 0) continue;
        S = F->radius / 8 < 2 ? 2 : F->radius / 8;
        if (getenv("FOGS")) S = atoi(getenv("FOGS"));
        X0 = (int)(F->x >> 8) - F->radius; Z0 = (int)(F->z >> 8) - F->radius;
        n = (2 * F->radius + S - 1) / S;
        if (opt_cull && box_out(c, X0, X0 + n * S, Z0, Z0 + n * S, top - 1, top + 1)) continue;
        cur_pat = 9 + z;
        for (j = 0; j < n; j++)
            for (i = 0; i < n; i++)
                for (t = 0; t < 2; t++) {
                    int px[3], pz[3], any = 0;
                    vtx v[3];
                    int qx = X0 + i * S, qz = Z0 + j * S;
                    if (!t) { px[0] = qx; pz[0] = qz; px[1] = qx + S; pz[1] = qz; px[2] = qx; pz[2] = qz + S; }
                    else    { px[0] = qx + S; pz[0] = qz; px[1] = qx + S; pz[1] = qz + S; px[2] = qx; pz[2] = qz + S; }
                    for (k = 0; k < 3; k++) {
                        double a = fog_alpha(F, c, px[k], pz[k]);
                        v[k] = transform_q(c, (i64)px[k] * 256, (i64)pz[k] * 256, F->top8);
                        v[k].al = (int)(a * 256);
                        if (v[k].al > 4095) v[k].al = 4095;
                        any |= v[k].al > 128;
                    }
                    if (!any) continue;
                    triangle(&v[0], &v[2], &v[1], 12, 30, st);   /* the clouds' pale colour; both sides: the back one is dropped by setup */
                    triangle(&v[0], &v[1], &v[2], 12, 30, st);
                }
    }
    cur_a = 16; cur_pat = 0; cur_terr = 1;
}

/* ---- the near ring: half-cell detail round a walking camera (-near R) ----
 * Inside ring 0's hole (R cells round the ring centre) each cell is drawn as 8 triangles
 * fanned from its centre through its edges' midpoints. The midpoints sit on the edges
 * (the mean of their ends: a neighbour never cracks); the centre takes the mean of the 4
 * corners plus a little baked detail noise (land only), so walking ground is not flat.
 * Toward the ring's outer edge it slides, by the vertex's distance from the camera as the
 * rings do, to exactly what ring 0 draws: the noise fades, the centre moves onto the cell's
 * diagonal (the fan is then the cell's two triangles), light and material shares blend to
 * ring 0's; the outermost cells skip their outer edges' midpoints, so the seam is ring 0's
 * edge. Materials, the blend and coasts by the rules ring 0 uses. Cost: 8 triangles a cell
 * for ~(2R)^2 cells, less what the per-cell box test drops. */
static int opt_near = 0, opt_nearfine = 0;
#define NEAR_AMP 4.0                                     /* detail noise, height units either way */

static double near_k(const camera *c, double x, double z) {   /* 0 (detail) .. 1 (ring 0), cells */
    double dx = fabs(x * 256 - c->x) / 256.0, dz = fabs(z * 256 - c->z) / 256.0, d = (dx > dz ? dx : dz) + opt_kshift / 256.0;
    double full = opt_near - 4 - 1, start = full - (opt_near > 10 ? opt_near / 3.0 : 3.0);
    if (d <= start) return 0;
    if (d >= full) return 1;
    return (d - start) / (full - start);
}
static double near_noise(int X, int Z) {                 /* -1..1, baked per cell */
    return ((hash2(X * 3 + 77777, Z * 5 + 99991) & 1023) / 511.5) - 1.0;
}

/* a half-grid vertex (hx, hz in half cells): heights x 256 (ground and true ground), light,
 * and its weight for sliding to ring 0 */
typedef struct { i64 x, z; double h8, raw8, light, k; } nvert;
static int near_flat = 0;                                /* near_vert without the detail noise */
static nvert near_vert(const camera *c, int hx, int hz, int kind) {
    nvert v;
    int X = hx >> 1, Z = hz >> 1, ox = hx & 1, oz = hz & 1;
    v.x = (i64)hx * 128; v.z = (i64)hz * 128;
    v.k = near_k(c, hx / 2.0, hz / 2.0);
    if (!ox && !oz) {
        v.h8 = CELL(hgt, X, Z) * 256.0; v.raw8 = CELL(hraw, X, Z) * 256.0; v.light = vl(0, X, Z, kind);
    } else if (ox && !oz) {
        v.h8 = (CELL(hgt, X, Z) + CELL(hgt, X + 1, Z)) * 128.0; v.raw8 = (CELL(hraw, X, Z) + CELL(hraw, X + 1, Z)) * 128.0;
        v.light = (vl(0, X, Z, kind) + vl(0, X + 1, Z, kind)) / 2.0;
    } else if (!ox && oz) {
        v.h8 = (CELL(hgt, X, Z) + CELL(hgt, X, Z + 1)) * 128.0; v.raw8 = (CELL(hraw, X, Z) + CELL(hraw, X, Z + 1)) * 128.0;
        v.light = (vl(0, X, Z, kind) + vl(0, X, Z + 1, kind)) / 2.0;
    } else {
        int ad = diag_ad(0, X, Z, 1), land = 1, i, j;
        double h4 = 0, r4 = 0, l4 = 0, hd, rd, ld;
        for (j = 0; j < 2; j++)
            for (i = 0; i < 2; i++) {
                h4 += CELL(hgt, X + i, Z + j); r4 += CELL(hraw, X + i, Z + j); l4 += vl(0, X + i, Z + j, kind);
                if (CELL(hraw, X + i, Z + j) < SEA + 2) land = 0;
            }
        if (ad) {
            hd = (CELL(hgt, X, Z) + CELL(hgt, X + 1, Z + 1)) / 2.0; rd = (CELL(hraw, X, Z) + CELL(hraw, X + 1, Z + 1)) / 2.0;
            ld = (vl(0, X, Z, kind) + vl(0, X + 1, Z + 1, kind)) / 2.0;
        } else {
            hd = (CELL(hgt, X + 1, Z) + CELL(hgt, X, Z + 1)) / 2.0; rd = (CELL(hraw, X + 1, Z) + CELL(hraw, X, Z + 1)) / 2.0;
            ld = (vl(0, X + 1, Z, kind) + vl(0, X, Z + 1, kind)) / 2.0;
        }
        h4 = h4 / 4 + (land && !near_flat ? NEAR_AMP * near_noise(X, Z) : 0); r4 = r4 / 4 + (land && !near_flat ? NEAR_AMP * near_noise(X, Z) : 0); l4 /= 4;
        v.h8 = (h4 + (hd - h4) * v.k) * 256; v.raw8 = (r4 + (rd - r4) * v.k) * 256; v.light = l4 + (ld - l4) * v.k;
    }
    return v;
}

/* the ring 0 triangle of cell (X, Z) holding the half-grid point (3 x the centroid, in half cells) */
static void near_cell_tri(int X, int Z, int mx6, int mz6, int *cx, int *cz) {
    int ad = diag_ad(0, X, Z, 1), u = mx6 - 6 * X, w = mz6 - 6 * Z;   /* x 6: 3 for the centroid, 2 for half cells */
    if (ad) {
        if (w > u) { cx[0] = X; cz[0] = Z; cx[1] = X; cz[1] = Z + 1; cx[2] = X + 1; cz[2] = Z + 1; }
        else       { cx[0] = X; cz[0] = Z; cx[1] = X + 1; cz[1] = Z + 1; cx[2] = X + 1; cz[2] = Z; }
    } else {
        if (u + w < 6) { cx[0] = X; cz[0] = Z; cx[1] = X; cz[1] = Z + 1; cx[2] = X + 1; cz[2] = Z; }
        else           { cx[0] = X + 1; cz[0] = Z; cx[1] = X; cz[1] = Z + 1; cx[2] = X + 1; cz[2] = Z + 1; }
    }
}

static double near_face(const camera *c, int X, int Z, const nvert *v) {   /* a face's sun light, 16ths (no ambient) */
    double sun[3], ax = v[0].x / 256.0, az = v[0].z / 256.0, ay = v[0].h8 * HS / 65536.0;
    double e1[3] = { v[1].x / 256.0 - ax, v[1].h8 * HS / 65536.0 - ay, v[1].z / 256.0 - az };
    double e2[3] = { v[2].x / 256.0 - ax, v[2].h8 * HS / 65536.0 - ay, v[2].z / 256.0 - az };
    double n[3] = { e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0] }, nl, b;
    sun_q14(c->x, sun);
    nl = sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]) + 1e-12;
    if (n[1] < 0) nl = -nl;
    b = (n[0] * sun[0] + n[1] * sun[1] + n[2] * sun[2]) / nl;
    if (b < 0) b = 0;
    b *= opt_sun ? sun_gain / 256.0 : 1.0;
    if (b > 1.1) b = 1.1;
    if (opt_sun && opt_shadow) b *= (16 - CELL(shL[0], X, Z)) / 16.0;
    return b * 40;
}

static void near_tri(const camera *c, int X, int Z, int hx0, int hz0, int hx1, int hz1, int hx2, int hz2, stats *st) {
    int hxs[3] = { hx0, hx1, hx2 }, hzs[3] = { hz0, hz1, hz2 }, k, cx[3], cz[3], m, l, lkind, below = 0, above = 0, A, B, lsea, lgnd;
    nvert v[3];
    vtx t[3];
    double kt = 0, lf = 0, sea8 = SEA * 256.0;
    i64 cr = (i64)(hx1 - hx0) * (hz2 - hz0) - (i64)(hz1 - hz0) * (hx2 - hx0);
    if (cr > 0) { k = hxs[1]; hxs[1] = hxs[2]; hxs[2] = k; k = hzs[1]; hzs[1] = hzs[2]; hzs[2] = k; }   /* face up, as grid_tri */
    near_cell_tri(X, Z, hxs[0] + hxs[1] + hxs[2], hzs[0] + hzs[1] + hzs[2], cx, cz);
    tri_ml(0, cx[0], cz[0], cx[1], cz[1], cx[2], cz[2], cx[0], cz[0], &m, &l);
    cur_iw = iwat && (iw_at(cx[0], cz[0]) || iw_at(cx[1], cz[1]) || iw_at(cx[2], cz[2]));
    lkind = (m & 15) <= 2 ? 2 : 0;
    for (k = 0; k < 3; k++) { v[k] = near_vert(c, hxs[k], hzs[k], lkind); kt += v[k].k / 3; lf += v[k].light / 3; below += v[k].raw8 < sea8; above += v[k].raw8 >= sea8; }
    {   /* the light: ring 0's for the triangle this one lies in, by grid_tri's rules (the open sea and
           a coast's sea flat, kind 2; ground as sand where the material is water, kind 1; else its
           slope), which doesn't move with the camera; land adds its bumps' shading, its face's light
           less the flat surface's, which fades with the noise in the slide: nothing else drifts, so a
           coarse dither step can't flip whole triangles as the camera moves */
        int m0 = m & 15;
        lsea = tri_l(0, cx[0], cz[0], cx[1], cz[1], cx[2], cz[2], 2);
        lgnd = opt_water ? tri_l(0, cx[0], cz[0], cx[1], cz[1], cx[2], cz[2], m0 <= 2 ? (cur_iw ? 2 : 1) : 0) : l;
        if (lkind == 0 && !(below && !above)) {
            nvert f[3];
            near_flat = 1;
            for (k = 0; k < 3; k++) f[k] = near_vert(c, hxs[k], hzs[k], lkind);
            near_flat = 0;
            lgnd += (int)lrint(near_face(c, X, Z, v) - near_face(c, X, Z, f));
        }
        l = lgnd;
        (void)lf; (void)kt;
    }
    if (opt_matblend) {                                  /* ring 0's triangle's pair; shares at the half points, linear */
        int sh[3];
        mb_pair(0, cx, cz, &A, &B);
        for (k = 0; k < 3; k++) sh[k] = mb_share(0, cx[k], cz[k], B) * 256;
        m = A == B ? A : A | B << 4 | 8 << 8;
        for (k = 0; k < 3; k++) {
            /* the share at a half point: the plane of the ring 0 triangle (barycentric from the corners) */
            double px = hxs[k] / 2.0, pz = hzs[k] / 2.0, x0 = cx[0], z0 = cz[0], x1 = cx[1], z1 = cz[1], x2 = cx[2], z2 = cz[2];
            double den = (z1 - z2) * (x0 - x2) + (x2 - x1) * (z0 - z2);
            double b0 = ((z1 - z2) * (px - x2) + (x2 - x1) * (pz - z2)) / den, b1 = ((z2 - z0) * (px - x2) + (x0 - x2) * (pz - z2)) / den;
            double b2 = 1 - b0 - b1;
            v[k].k = b0 * sh[0] + b1 * sh[1] + b2 * sh[2];   /* (k reused: the share) */
        }
    }
    for (k = 0; k < 3; k++) {
        /* the ground at its true height (its averages over underwater corners too), the open sea flat at
           SEA: so every point has one height whichever triangle draws it (no crack) */
        t[k] = transform_q(c, v[k].x, v[k].z, (i64)lrint(!opt_water ? v[k].h8 : below == 3 ? SEA * 256.0 : v[k].raw8));
        if (opt_matblend) t[k].mw = (int)v[k].k;
    }
    cur_fine = opt_nearfine && !(opt_water && below == 3);   /* -nearfine: the near ring's ground keeps the 4 x 4 light dither */
    if (opt_water && below && above) {                   /* the coast, as grid_tri: the true ground, the flat sea over it */
        triangle(&t[0], &t[1], &t[2], sandify(m), l, st);
        for (k = 0; k < 3; k++) {
            int mw = t[k].mw;
            t[k] = transform_q(c, v[k].x, v[k].z, (i64)SEA * 256);
            t[k].mw = mw;
        }
        cur_sea = 1; triangle(&t[0], &t[1], &t[2], waterify(m), lsea, st); cur_sea = 0;
        return;
    }
    if (opt_water && below == 3) m = waterify(m), l = lsea, cur_sea = 1;
    else if (opt_water) m = sandify(m);
    triangle(&t[0], &t[1], &t[2], m, l, st);
    cur_sea = 0; cur_iw = 0;
}

static void near_ring(const camera *c, stats *st) {
    int cx = (int)((c->x >> 8) & ~(i64)3) + opt_snap, cz = (int)((c->z >> 8) & ~(i64)3) + opt_snap, X, Z, R = opt_near;
    for (Z = cz - R; Z < cz + R; Z++)
        for (X = cx - R; X < cx + R; X++) {
            int south = Z == cz - R, north = Z == cz + R - 1, west = X == cx - R, east = X == cx + R - 1;
            int px[8], pz[8], keep[8], i, n = 0, qx[8], qz[8], hc = 2 * X + 1, vc = 2 * Z + 1, lo = 255, hi = 0, a2, b2;
            for (b2 = 0; b2 < 2; b2++) for (a2 = 0; a2 < 2; a2++) {
                int h1 = CELL(hraw, X + a2, Z + b2), h2 = CELL(hgt, X + a2, Z + b2);
                if (h1 < lo) lo = h1;
                if (h2 > hi) hi = h2;
            }
            if (opt_cull && box_out(c, X, X + 1, Z, Z + 1, lo - (int)NEAR_AMP - 1, hi + (int)NEAR_AMP + 1)) continue;   /* the cell as a box (the noise either way) */
            /* the perimeter in half cells: corners and mid-sides, in order; outer sides skip their middles */
            px[0] = 2 * X;     pz[0] = 2 * Z;     keep[0] = 1;
            px[1] = 2 * X + 1; pz[1] = 2 * Z;     keep[1] = !south;
            px[2] = 2 * X + 2; pz[2] = 2 * Z;     keep[2] = 1;
            px[3] = 2 * X + 2; pz[3] = 2 * Z + 1; keep[3] = !east;
            px[4] = 2 * X + 2; pz[4] = 2 * Z + 2; keep[4] = 1;
            px[5] = 2 * X + 1; pz[5] = 2 * Z + 2; keep[5] = !north;
            px[6] = 2 * X;     pz[6] = 2 * Z + 2; keep[6] = 1;
            px[7] = 2 * X;     pz[7] = 2 * Z + 1; keep[7] = !west;
            for (i = 0; i < 8; i++) if (keep[i]) { qx[n] = px[i]; qz[n] = pz[i]; n++; }
            for (i = 0; i < n; i++) near_tri(c, X, Z, qx[i], qz[i], qx[(i + 1) % n], qz[(i + 1) % n], hc, vc, st);
        }
}

static int opt_sky, sky_cam_ok;                           /* (the sky's bodies: defined with the sky fill) */
static camera sky_camv;
static void sky_dip_set(const camera *c);              /* (-skyhorizon: with the sky) */
#ifndef VISN
#define VISN 48
#endif
#include "tin.c"   /* -tin: a triangle-first terrain, a prototype (John, 2026-11-10) */
/* the ground a tree stands on (John, 2026-11-11: "the trees in the distance, that might be stamps, rise from the
   ground when getting closer. I believe it has to do with the trunks and we've run into this before"). It was the
   fine ground's height at its cell, and a far pine sunk 2 to 10 units deeper (the coarse rings' ground was under
   the fine ground). The mesh's far ground is its coarser levels': over or under the fine ground by up to their
   errors (2.5, 6, 14 units), not under it by rule: far pines stood 10 units into it, or more, and came up as the
   level under them changed and the sink eased. Now, with the mesh: the height of the mesh as it is drawn there
   (its tile's level, slid toward the next as its vertices are), and the sink 2 units at any distance.
   The core: a pine's foot from its tile's level (its height at each level baked: a byte a level a cluster's pine,
   or the level's triangle found as here). TREEDBG: the drawn ground against the fine ground, by distance */
/* (the tests' switches read once: getenv a tree, a triangle, was a large part of the emulator's frame) */
static int env_once(int *v, const char *name) { if (*v < 0) *v = getenv(name) != NULL; return *v; }
static int env_treefine = -1;
static int tree_mesh(void) { return opt_tin && !env_once(&env_treefine, "TREEFINE"); }
static long tree_dn[4]; static double tree_dsum[4], tree_dmax[4];
static void tree_dprint(void) {
    int i;
    for (i = 0; i < 4; i++) if (tree_dn[i]) fprintf(stderr, "trees %s cells off: %ld; the drawn ground from the fine ground: %.2f units mean, %.1f at most%c", i == 0 ? "under 64" : i == 1 ? "64-144" : i == 2 ? "144-244" : "past 244", tree_dn[i], tree_dsum[i] / tree_dn[i], tree_dmax[i], 10);
}
/* (each level's height under a cell's middle is kept once found: the search through its tile's triangles for every
   tree every frame was most of the emulator's frame with the far forests dense: 18 -> 40 ms on the PC) */
static int16_t *tree_hc[TIN_L];
static double tree_hl(int L, int x, int z) {
    int id = ((z & (GN - 1)) * GN) + (x & (GN - 1)), tx, tz;
    double h;
    if (!tree_hc[L]) { tree_hc[L] = malloc(sizeof(int16_t) * (size_t)GN * GN); memset(tree_hc[L], 0xFF, sizeof(int16_t) * (size_t)GN * GN); }
    if (tree_hc[L][id] != -1) return tree_hc[L][id] / 16.0;
    (void)tx; (void)tz;
    h = tin_surf(&tin[L][TIN_TI(L, x & (GN - 1), z & (GN - 1))], (x & (GN - 1)) + 0.5, (z & (GN - 1)) + 0.5);
    tree_hc[L][id] = (int16_t)(h < 0 ? -2 : lrint(h * 16));
    return tree_hc[L][id] / 16.0;
}
static void tree_hc_clear(void) { int L; for (L = 0; L < TIN_L; L++) if (tree_hc[L]) memset(tree_hc[L], 0xFF, sizeof(int16_t) * (size_t)GN * GN); }
/* -tinpack: the ground a pine stands on, by a rule the core can run (the model's own, below, finds the drawn
   mesh's triangle under each pine: no core can). At level 0 the pine's own ground (the blob's: level 0's surface at
   its cell's middle, said at the pack); at the others the level's surface as a 5 x 5 grid of the tile (every fourth
   cell's corner, a byte each, after the tile's pines), read between its four corners at the cell's middle (the
   weights eighths: 1, 3, 5, 7): units x 64. The two levels' by the slide, as the mesh's: (A x 256 + (B - A) x k
   + 8192) >> 14 */
static int pk_tree_h64(int L, int lx, int lz, int g0) {
    const uint8_t *g = pk_tgrid + 25 * (L - 1) + (lz >> 2) * 5 + (lx >> 2);
    int u = 2 * (lx & 3) + 1, w = 2 * (lz & 3) + 1;
    if (!L) return g0 * 64;
    return g[0] * (8 - u) * (8 - w) + g[1] * u * (8 - w) + g[5] * (8 - u) * w + g[6] * u * w;
}
static int pk_tree_ground(int x, int z, int g0) {
    int L = tin_dlevel((int)floor((double)x / TIN_T), (int)floor((double)z / TIN_T)), lx = x - pk_tgx, lz = z - pk_tgz;
    i64 A = pk_tree_h64(L, lx, lz, g0), B;
    int kq;
    if (L >= TIN_L - 1) return (int)((A + 32) >> 6);
    B = pk_tree_h64(L + 1, lx, lz, g0);
    kq = (int)lrint(tin_k(L, x + 0.5, z + 0.5) * 256);
    return (int)((A * 256 + (B - A) * kq + 8192) >> 14);
}
/* ---- -tinpack: a pine (a low wood's tree) made in whole numbers: the core's rule (emu/r3d_front.h has it again).
   The model's own (forest_tree_, above) is the look it keeps: the same tree to a rounding. A frame's numbers
   first (pine_frame): the reaches in 16ths of a cell, the kinds' heights, the trunk's and the crown's faces'
   lights as tables (a trunk's four; a crown's by the kind, its turn of 8 and the face: the model lit each face by
   its own slope, which a tree's own offset of +-3 hides), the thinning's constants.
   A tree, its cell (x, z), kind (0, 1 pines, 2 a low wood's), edge (0 the wood's outermost, 1 the next few, 2
   inner), dx, dz its cell from the rings' centre:
     r16 = root((dx^2 + dz^2) 256);  the cell's hashes: jx, jz -64..63 (256ths of a cell), jh 0..255, its rank
       0..1023, its turn 0..7, its light's offset (-3..3 by 3 bits)
     the fade, 256ths: 256 to the reach less its last cells (12; a low wood's 6), then down to 0 at the reach
     a pine past the dense reach: gone if rank x r16^2 >= 1024 D16^2; keep = (what is left of that) x 3200 / it,
       256ths, fades it the more; thin = r16 / D16 (256ths, 563 at most) widens it
     its tip over the ground: H (1.2 + 0.3 jh) (a low wood's: 13 or 14), by the fade; a pine's trunk under its
       crown: 10 units (0.8 + 0.4 jh), by the trunk's own fade (kt: all within its reach less 8 cells, none 8
       past it) less 2 where it has none, by the fade; an outermost tree a quarter (a third) shorter
     its half width, 256ths of a cell: 192 (154) x (0.85 + 0.3 jh) x thin, and x (0.4 + 0.6 fade) fading
     its trunk a square post +-38 about its middle, the ground - 1 to the crown's foot + 1; its crown four faces
       from the square of its half width turned by its turn to its tip */
/* (pinep_t, pinep: tinpack.c) */
static i64 pk_isqrt(i64 v) { i64 r; if (v <= 0) return 0; r = (i64)sqrt((double)v); while (r * r > v) r--; while ((r + 1) * (r + 1) <= v) r++; return r; }
static void pine_frame(void) {
    static const double SX[4] = { -1, 1, 1, -1 }, SZ[4] = { -1, -1, 1, 1 };
    double gain = opt_sun ? sun_gain / 256.0 : 1.0, sv[3];
    int k, t, kd;
    sun_q14(0, sv);
    pinep.R16 = PINE_R * 16; pinep.LOOP16 = FOREST_LOOP * 16; pinep.D16 = (int)lrint(PINE_DENSE * 16); pinep.FR16 = (int)lrint(opt_forest_r * 16); pinep.TREE16 = TREE_R * 16;
    pinep.SC16 = (int)lrint(opt_treescale * 16);
    pinep.ST16 = (int)lrint(opt_treestamp * 16); pinep.SB16 = (int)lrint(opt_stampband * 16);
    pinep.TRE16 = (int)lrint(PINE_EDGE_R * 16); pinep.TRI16 = PINE_TRUNK_R * 16; pinep.HB16 = PINE_TRUNK_BAND / 2 * 16;
    pinep.H[0] = (int)lrint(17 * 24.0 / HS); pinep.H[1] = (int)lrint(26 * 24.0 / HS); pinep.H[2] = fh_small;
    pinep.FFL = fh_small <= 13 ? 13 : fh_small * 7 / 10;
    pinep.KD = (i64)1024 * pinep.D16 * pinep.D16; pinep.RK = ((i64)3200 << 16) / (pinep.KD >> 16); pinep.RD = ((i64)1 << 20) / pinep.D16;
    for (k = 0; k < 4; k++) {                            /* a trunk's face: its outward way against the sun */
        int k2 = (k + 1) & 3;
        double ox = (SX[k] + SX[k2]) / 2, oz = (SZ[k] + SZ[k2]) / 2, b = (ox * sv[0] + oz * sv[2]) / hypot(ox, oz);
        int l = AMB + (int)((b < 0 ? 0 : b) * 40 * gain);
        pinep.lt[k] = l > 48 ? 48 : l;
    }
    for (kd = 0; kd < 3; kd++)                           /* a crown's face, the kind's usual shape: the model's light, wrapped */
        for (t = 0; t < 8; t++) {
            double th = t * (M_PI / 2) / 8, cs = cos(th), sn = sin(th), PX[4], PZ[4], w = pinep.H[kd] <= 13 ? 0.6 : 0.75;
            double hh = (pinep.H[kd] <= 13 ? 14 - pinep.FFL + pinep.H[kd] / 4 : pinep.H[kd] * 1.35 - PINE_TRUNK) * HS / 256.0;
            for (k = 0; k < 4; k++) { PX[k] = SX[k] * cs - SZ[k] * sn; PZ[k] = SX[k] * sn + SZ[k] * cs; }
            for (k = 0; k < 4; k++) {
                int k2 = (k + 1) & 3, l;
                double ex = (PX[k] + PX[k2]) * 0.5 * w, ez = (PZ[k] + PZ[k2]) * 0.5 * w, nx = ex * hh, nz = ez * hh, ny = w * w, b = (nx * sv[0] + ny * sv[1] + nz * sv[2]) / sqrt(nx * nx + ny * ny + nz * nz);
                b = (b + 0.35) / 1.35;
                l = AMB + (int)((b < 0 ? 0 : b) * 40 * gain);
                pinep.lc[kd][t][k] = l;
            }
        }
}
/* a face of the trunk's: a, b, c turned so it faces out (out2: twice its way out), as ftri turns it */
static void pine_face(const camera *c, const i64 *a, const i64 *b, const i64 *q, int ox2, int oz2, int m, int l, stats *st) {
    i64 ux = b[0] - a[0], uy = (b[1] - a[1]) * HS, uz = b[2] - a[2], wx = q[0] - a[0], wy = (q[1] - a[1]) * HS, wz = q[2] - a[2];
    i64 nx = uy * wz - uz * wy, nz = ux * wy - uy * wx;
    vtx va, vb, vc;
    if (nx * ox2 + nz * oz2 > 0) { const i64 *t = b; b = q; q = t; }
    va = transform_q(c, a[0], a[2], a[1] * 256); vb = transform_q(c, b[0], b[2], b[1] * 256); vc = transform_q(c, q[0], q[2], q[1] * 256);
    triangle(&va, &vb, &vc, m, l, st);
}
/* a far pine as a stamp, in whole numbers (-treestamp D with -tinpack; the model's own, stamp_add, catches the
   tree's triangles and measures them). Three points up the tree's middle into camera space: its tip, its crown's
   foot, its trunk's foot; projected (a point behind the near plane: the tree stays triangles). Then:
     h = the tip to the crown's foot, pixels (the nearest); none under 1, triangles over 16
     which stamp: the width by the crown's half width over its height against 0.26, 0.36, 0.52 (the narrower while
       the width has none so tall); the view down by the ray's fall over its run against tan 8 (and 20) degrees
     the quarter turn q the camera sees it from: the way to the camera turned back by the tree's turn less an
       eighth, its quadrant: the crown's faces' lights are relabelled by it at the draw
     its lights: the crown's four (the table's, the tree's offset), the trunk's (the brightest face toward the
       camera), each with the haze at the tree's depth
     its place: the tip's column less the stamp's middle; its first row the tip's; its depth the two points' mean
     its trunk (a crown of 5 pixels or more, a pine with one): the columns within 48/256 of a cell of its middle
       (the tip's column if none), down to its foot's row */
static int stamp_whole(void) { return pk_pines_on && !opt_trunkcol && !opt_pinesquare && !getenv("PK_FLOATPINES"); }
static int pine_stamp(const camera *c, i64 ox8, i64 oz8, int tip, int base, int foot, int trunk, int w8, int kind, int turn, int loff, stats *st) {
    static const int OX[4] = { 0, 1, 0, -1 }, OZ[4] = { -1, 0, 1, 0 };
    vtx vt = transform_q(c, ox8, oz8, (i64)tip * 256), vb = transform_q(c, ox8, oz8, (i64)base * 256), vf;
    i64 ex = c->x - ox8, ez = c->z - oz8, u, v, ccy, ccz, dy, z1, wa;
    i64 sp = sinq(c->pitch, cam_pf), cp = sinq(c->pitch + 256, cam_pf);
    int h, ai, ei, q, k, hz, A = (turn * 32 - 128) & 1023, lt = 0;
    const stamp_t *S;
    sinst_t *in;
    (void)st;
    if (vt.cz < ZNEAR || vb.cz < ZNEAR) return 0;
    project(&vt); project(&vb);
    h = (int)((vb.y - vt.y + 8) >> 4);
    if (h < 1) return 1;
    if (h > ST_H) return 0;
    wa = (i64)w8 * 100; k = (tip - base) * HS;
    ai = wa < 26 * (i64)k ? 0 : wa < 36 * (i64)k ? 1 : wa < 52 * (i64)k ? 2 : 3;
    while (h > ST_AH[ai]) ai--;
    ccy = (vt.cy + vb.cy) >> 1; ccz = (vt.cz + vb.cz) >> 1;
    dy = (ccy * cp - ccz * sp) >> 14; z1 = (ccy * sp + ccz * cp) >> 14;   /* the ray: its rise, its run */
    ei = opt_stampelev <= 1 ? 0 : -dy * 1024 < z1 * 144 ? 0 : -dy * 1024 < z1 * 373 ? 1 : 2;
    if (ei >= opt_stampelev) ei = opt_stampelev - 1;
    u = ex * SIN[(A + 256) & 1023] + ez * SIN[A]; v = ez * SIN[(A + 256) & 1023] - ex * SIN[A];
    q = u > 0 && v >= 0 ? 0 : u <= 0 && v > 0 ? 1 : u < 0 && v <= 0 ? 2 : 3;
    S = &stamps_set[h][ai][0][0][ei];
    if (nsinst == csinst) { csinst = csinst ? csinst * 2 : 4096; sinst = realloc(sinst, sizeof *sinst * csinst); }
    in = &sinst[nsinst++];
    in->S = S; in->h = S->rows; in->q = q; in->dw = 0;
    if (!stamps_set[h][ai][0][0][ei].used) { stamps_set[h][ai][0][0][ei].used = 1; stamps_used++; stamps_ubytes += ((long)S->w * S->rows + 1) / 2; }
    stamps_hist[h][ai][0][ei]++;
    in->px0 = (int)(vt.x >> 4) - S->ac; in->py0 = (int)((vt.y + 8) >> 4);
    in->iz = (vt.iz + vb.iz) >> 1;
    hz = (int)(((((i64)(3 * ccz)) >> 8) * haze_k) >> 8);
    in->l[0] = 0;
    for (k = 0; k < 4; k++) {
        int l = pinep.lc[kind][turn][k] + loff;
        l = (l < 0 ? 0 : l > 48 ? 48 : l) + hz;
        in->l[1 + k] = (uint8_t)(l > 48 ? 48 : l);
        if (OX[k] * ex + OZ[k] * ez > 0 && pinep.lt[k] > lt) lt = pinep.lt[k];
    }
    in->l[5] = (uint8_t)(lt + hz > 48 ? 48 : lt + hz);
    in->tx0 = 1; in->tx1 = 0; in->ty1 = 0;
    if (trunk && h >= ST_TRUNKH) {
        vf = transform_q(c, ox8, oz8, (i64)foot * 256);
        if (vf.cz >= ZNEAR) {
            i64 hw = (48 * (i64)opt_focal * 16 * recip30(vf.cz)) >> 30;
            project(&vf);
            in->tx0 = (int)((vf.x - hw + 8) >> 4); in->tx1 = (int)((vf.x + hw - 8) >> 4);
            if (in->tx1 < in->tx0) in->tx0 = in->tx1 = (int)(vt.x >> 4);
            in->ty1 = (int)((vf.y - 8) >> 4);
        }
    }
    return 1;
}
/* -treescale: a pine as a master stamp scaled, in two parts: the front end's (pine_scaled: which master, the
   quarter it is seen from, its lights, three points up its middle in camera space: a record of the calls' size)
   and the back end's (stamp_rec: the record onto the screen). One point a tree is transformed, its tip (John,
   2026-11-13: "ok do the one-point per tree rule"): the crown's foot and the trunk's are straight under it, and
   a point d lower (256ths of a cell: its height less x the height unit) is the tilt's cosine of d lower in
   camera space and its sine deeper: cx the tip's, cy - (d cp) >> 14, cz + (d sp) >> 14 (the curve's drop is the
   tip's own: the same place on the ground). Against each transformed (-treethree) a coordinate is at most one
   256th of a cell off: 2 pixels of a frame the forest's walk, 11 circling, none from 60 up.
   The record, 41 B (a call's with bit 7 of its flags):
     [0] its bands (and [7]'s low half), as a call's  [1] 0x80  [2] the master (turn x SM_NE + view)  [3] the
     quarter, bit 2 it has a trunk  [4] the crown's height, 256ths of a cell (2)  [6] its half width, 256ths of a
     cell (the high byte at [40])  [7] its kind (the high half)
     [8] the tip, [19] 0, 0 and the crown's depth (the tip's and its foot's mean), [30] the trunk's foot: cx, cy, cz (3 each), then two bytes: the crown's
     faces' lights 1, 2; 3, 4; the trunk's (before the haze) and the half width's high byte
   The front end, whole numbers: triangles still if the tip or the crown's foot is behind the near plane, or the
   crown stands over SM_MAXPX pixels (its height x the focal length > SM_MAXPX x its depth). The view down by the
   ray's fall over its run (tan 9, 23, 43.5, 67.5 degrees). The turn it is seen at: the way to the camera turned
   back by the tree's turn less half a step, then its sixteenth of a turn by its signs and two compares
   (tan 22.5: 424/1024): the quarter and the master's turn.
   The back end (no division: the reciprocal unit and a master's constants): r = recip30 of the crown's depth
   (the tip's and its foot's mean); pixels a cell there, 16ths: ppc = (256 f16 r) >> 30; its rows dh = (KH x
   the crown's height x ppc + 2^23) >> 24, its columns dw = (KW x its half width x ppc + 2^23) >> 24 (KH = the
   master's rows x 2^24 / (4096 SM_SC), KW the same of its width over SM_A0); nothing under one of either. The
   tip projected: its column less (dw x ACQ + 2^15) >> 16, its row less (dh x TRQ) >> 16 (the master's tip, 16
   bits). Its depth r >> 6. A pixel's texel: ((x - px0) x su) >> 16 across, su = (the master's width x
   recip30(dw)) >> 14, the last at most; the same down. The haze on its lights. Its trunk's columns from its
   foot projected (a crown of 5 rows or more).
   A tie in depth with a triangle goes to the one made first (the core draws in the order they come): seq */
#define SM_MAXPX 64
static void stamp_rec(uint8_t *b) {
    vtx p[3];
    const stamp_t *S = &smaster[b[2] / SM_NE][b[2] % SM_NE];
    int k, hz, ht8 = b[4] | b[5] << 8, w8 = b[6] | b[40] << 8, lt, y, ya, yb;
    i64 ccz, r, ppc, dh, dw;
    sinst_t *in;
    for (k = 0; k < 3; k++) {
        const uint8_t *q = b + 8 + 11 * k;
        p[k].cx = vd_get(q, 3); p[k].cy = vd_get(q + 3, 3); p[k].cz = vd_get(q + 6, 3);
    }
    ccz = p[1].cz;                                        /* (the record's second point: the crown's depth alone) */
    r = recip30(ccz);
    ppc = (256 * (i64)opt_focal * 16 * r) >> 30;
    dh = ((i64)S->kh * ht8 * ppc + (1 << 23)) >> 24;
    dw = ((i64)S->kw * w8 * ppc + (1 << 23)) >> 24;
    if (dh < 1 || dw < 1) return;
    if (dh > 255) dh = 255;
    if (dw > 255) dw = 255;
    project(&p[0]);
    if (nsinst == csinst) { csinst = csinst ? csinst * 2 : 4096; sinst = realloc(sinst, sizeof *sinst * csinst); }
    in = &sinst[nsinst++];
    in->S = S; in->h = (int)dh; in->dw = (int)dw; in->q = b[3] & 3; in->seq = ntri;
    in->px0 = (int)(p[0].x >> 4) - (int)((dw * S->acq + 32768) >> 16); in->py0 = (int)((p[0].y + 8) >> 4) - (int)((dh * S->trq) >> 16);
    in->su = (S->w * recip30(dw)) >> 14; in->sv = (S->rows * recip30(dh)) >> 14;
    r >>= 6;
    in->iz = (int)(r < 1 ? 1 : r > 65535 ? 65535 : r);
    hz = (int)(((((i64)(3 * ccz)) >> 8) * haze_k) >> 8);
    in->l[0] = 0;
    in->l[1] = b[17]; in->l[2] = b[18]; in->l[3] = b[28]; in->l[4] = b[29]; lt = b[39];
    for (k = 1; k < 5; k++) in->l[k] = (uint8_t)(in->l[k] + hz > 48 ? 48 : in->l[k] + hz);
    in->l[5] = (uint8_t)(lt + hz > 48 ? 48 : lt + hz);
    in->tx0 = 1; in->tx1 = 0; in->ty1 = 0;
    if ((b[3] & 4) && dh >= ST_TRUNKH && p[2].cz >= ZNEAR) {
        i64 hw = (48 * (i64)opt_focal * 16 * recip30(p[2].cz)) >> 30;
        project(&p[2]);
        in->tx0 = (int)((p[2].x - hw + 8) >> 4); in->tx1 = (int)((p[2].x + hw - 8) >> 4);
        if (in->tx1 < in->tx0) in->tx0 = in->tx1 = (int)(p[2].x >> 4);
        in->ty1 = (int)((p[2].y - 8) >> 4);
    }
    /* the bands its rows touch (the .vtx's: the record's bytes 0 and 7) */
    ya = in->py0; yb = in->py0 + (int)dh - 1;
    if (in->tx1 >= in->tx0 && in->ty1 > yb) yb = in->ty1;
    if (ya < 0) ya = 0;
    if (yb > SH - 1) yb = SH - 1;
    if (in->px0 + (int)dw - 1 >= 0 && in->px0 <= SW - 1)
        for (y = ya >> 4; y <= yb >> 4 && opt_fam; y++) { if (y < 8) b[0] |= (uint8_t)(1 << y); else b[7] |= (uint8_t)(1 << (y - 8)); }
}
static int pine_scaled(const camera *c, i64 ox8, i64 oz8, int tip, int base, int foot, int trunk, int w8, int kind, int turn, int loff, stats *st) {
    static const int OX[4] = { 0, 1, 0, -1 }, OZ[4] = { -1, 0, 1, 0 }, TE[4] = { 162, 434, 972, 2472 };
    vtx v[3];
    i64 ex = c->x - ox8, ez = c->z - oz8, ccy, ccz, dy, z1, u, w, au, aw;
    i64 sp = sinq(c->pitch, cam_pf), cp = sinq(c->pitch + 256, cam_pf);
    int ei, k, lt = 0, sec, B = (turn * 32 - 32) & 1023, l[4];
    uint8_t rec[VTX_B];
    (void)st;
    v[0] = transform_q(c, ox8, oz8, (i64)tip * 256);
    if (opt_treetip) {                                    /* the crown's foot and the trunk's from the tip (the rule, above) */
        i64 db = (i64)(tip - base) * HS, df = (i64)(tip - foot) * HS;
        v[1] = v[0]; v[1].cy = v[0].cy - ((db * cp) >> 14); v[1].cz = v[0].cz + ((db * sp) >> 14);
        v[2] = v[0]; v[2].cy = v[0].cy - ((df * cp) >> 14); v[2].cz = v[0].cz + ((df * sp) >> 14);
    } else { v[1] = transform_q(c, ox8, oz8, (i64)base * 256); v[2] = transform_q(c, ox8, oz8, (i64)foot * 256); }
    if (v[0].cz < ZNEAR || v[1].cz < ZNEAR) return 0;
    ccy = (v[0].cy + v[1].cy) >> 1; ccz = (v[0].cz + v[1].cz) >> 1;
    if ((i64)(tip - base) * HS * opt_focal > SM_MAXPX * ccz) return 0;
    dy = (ccy * cp - ccz * sp) >> 14; z1 = (ccy * sp + ccz * cp) >> 14;
    for (ei = 0; ei < SM_NE - 1 && -dy * 1024 >= z1 * TE[ei]; ei++) ;
    u = ex * SIN[(B + 256) & 1023] + ez * SIN[B]; w = ez * SIN[(B + 256) & 1023] - ex * SIN[B];
    au = u < 0 ? -u : u; aw = w < 0 ? -w : w;
    if (u > 0 && w >= 0) sec = 0; else if (u <= 0 && w > 0) { sec = 4; au = w; aw = -u; } else if (u < 0 && w <= 0) sec = 8; else { sec = 12; au = -w; aw = u; }
    sec += aw * 1024 < au * 424 ? 0 : aw < au ? 1 : au * 1024 > aw * 424 ? 2 : 3;
    for (k = 0; k < 4; k++) {
        l[k] = pinep.lc[kind][turn][k] + loff;
        l[k] = l[k] < 0 ? 0 : l[k] > 48 ? 48 : l[k];
        if (OX[k] * ex + OZ[k] * ez > 0 && pinep.lt[k] > lt) lt = pinep.lt[k];
    }
    memset(rec, 0, VTX_B);
    rec[1] = 0x80; rec[2] = (uint8_t)((sec & 3) * SM_NE + ei); rec[3] = (uint8_t)((sec >> 2) | (trunk ? 4 : 0));
    rec[4] = (uint8_t)((tip - base) * HS); rec[5] = (uint8_t)((tip - base) * HS >> 8); rec[6] = (uint8_t)w8; rec[40] = (uint8_t)(w8 >> 8);
    rec[7] = (uint8_t)(opt_fam ? K_PINE << 4 : K_PINE);
    for (k = 0; k < 3; k++) { vd_put(rec + 8 + 11 * k, v[k].cx, 3); vd_put(rec + 11 + 11 * k, v[k].cy, 3); vd_put(rec + 14 + 11 * k, v[k].cz, 3); }
    vd_put(rec + 19, 0, 3); vd_put(rec + 22, 0, 3); vd_put(rec + 25, ccz, 3);   /* (the crown's depth, the tip's and its foot's mean: the engine has no shift by one) */
    rec[17] = (uint8_t)l[0]; rec[18] = (uint8_t)l[1]; rec[28] = (uint8_t)l[2]; rec[29] = (uint8_t)l[3]; rec[39] = (uint8_t)lt;
    if (front_cap || vd_on) {
        if (vd_n == vd_cap) { vd_cap = vd_cap ? vd_cap * 2 : 8192; vd_buf = (uint8_t *)realloc(vd_buf, (size_t)vd_cap * VTX_B); }
        memcpy(vd_buf + (size_t)vd_n++ * VTX_B, rec, VTX_B);
        if (vd_on) stamp_rec(vd_buf + (size_t)(vd_n - 1) * VTX_B);   /* (-tridump: its bands) */
    } else stamp_rec(rec);
    return 1;
}
/* -treesmall: a small pine, whole numbers, from its tip alone (one point into camera space, where a scaled
   stamp takes three):
     the crown's middle from the tip and the crown's height ht (256ths of a cell): a point straight down is the
       tilt's cosine of that lower and its sine deeper, so ccy = the tip's cy - (ht x cp) >> 15, ccz = its cz +
       (ht x sp) >> 15 (pine_scaled's mean of the tip and the crown's foot, without the foot's point); behind
       the near plane there, or the crown's foot (ccz as far again): not small
     the view down by that point's ray, the turn and the quarter it is seen at (pine_scaled's rules): its
       constants its own master's, as a scaled stamp's (so its size and its place are that stamp's)
     r = recip30(ccz); ppc, its rows dh and columns dw as stamp_rec's: nothing under one of either; over N rows,
       or wider than the set keeps for its rows: not small (0: a scaled stamp, or triangles)
     the picture: the view's (whatever the turn), dh x dw; its place as stamp_rec's (the tip projected: its column less (dw x ACQ +
       2^15) >> 16, its row less (dh x TRQ) >> 16); its depth r >> 6; the quarter and the lights as
       pine_scaled's, the haze at ccz
     its trunk (a crown of 5 rows or more, a pine with one): the columns within 48/256 of a cell of the tip's
       column, (3 ppc) >> 4 sixteenths (the tip's own if none), down to its foot's row: the tip's less the fall
       of the tree's height there, (((tip - foot) x cp) >> 14) x ppc >> 8 sixteenths
   Drawn a texel a pixel (the raster's stamp path at a step of one), a tie in depth as a scaled stamp's */
static int pine_small(const camera *c, i64 ox8, i64 oz8, int tip, int base, int foot, int trunk, int w8, int kind, int turn, int loff) {
    static const int OX[4] = { 0, 1, 0, -1 }, OZ[4] = { -1, 0, 1, 0 }, TE[4] = { 162, 434, 972, 2472 };
    vtx vt = transform_q(c, ox8, oz8, (i64)tip * 256);
    i64 ex = c->x - ox8, ez = c->z - oz8, dy, z1, u, w, au, aw, r, ppc, dh, dw, ccy, ccz;
    i64 sp = sinq(c->pitch, cam_pf), cp = sinq(c->pitch + 256, cam_pf);
    int ei, k, lt = 0, q, sec, B = (turn * 32 - 32) & 1023, hz, ht8 = (tip - base) * HS;
    const stamp_t *M, *S;
    sinst_t *in;
    if (front_cap || vd_on) return 0;                     /* (the dumps are the specification's: it has no small picture yet) */
    ccy = vt.cy - ((ht8 * cp) >> 15); ccz = vt.cz + ((ht8 * sp) >> 15);
    if (vt.cz < ZNEAR || ccz < ZNEAR || 2 * ccz - vt.cz < ZNEAR) return 0;
    dy = (ccy * cp - ccz * sp) >> 14; z1 = (ccy * sp + ccz * cp) >> 14;
    for (ei = 0; ei < SM_NE - 1 && -dy * 1024 >= z1 * TE[ei]; ei++) ;
    u = ex * SIN[(B + 256) & 1023] + ez * SIN[B]; w = ez * SIN[(B + 256) & 1023] - ex * SIN[B];
    au = u < 0 ? -u : u; aw = w < 0 ? -w : w;
    if (u > 0 && w >= 0) sec = 0; else if (u <= 0 && w > 0) { sec = 4; au = w; aw = -u; } else if (u < 0 && w <= 0) sec = 8; else { sec = 12; au = -w; aw = u; }
    sec += aw * 1024 < au * 424 ? 0 : aw < au ? 1 : au * 1024 > aw * 424 ? 2 : 3;
    M = &smaster[sec & 3][ei]; q = sec >> 2;
    r = recip30(ccz);
    ppc = (256 * (i64)opt_focal * 16 * r) >> 30;
    dh = ((i64)M->kh * ht8 * ppc + (1 << 23)) >> 24;
    dw = ((i64)M->kw * w8 * ppc + (1 << 23)) >> 24;
    if (dh > opt_treesmall || dh > SMALL_H || (dh >= 1 && dw > SMALL_W[dh])) return 0;
    if (dh < 1 || dw < 1) return 1;
    S = &small_set[ei][dh][dw];
    project(&vt);
    if (nsinst == csinst) { csinst = csinst ? csinst * 2 : 4096; sinst = realloc(sinst, sizeof *sinst * csinst); }
    in = &sinst[nsinst++];
    in->S = S; in->h = (int)dh; in->dw = 0; in->q = q; in->seq = ntri; in->su = in->sv = 0;
    in->px0 = (int)(vt.x >> 4) - (int)((dw * M->acq + 32768) >> 16); in->py0 = (int)((vt.y + 8) >> 4) - (int)((dh * M->trq) >> 16);
    r >>= 6;
    in->iz = (int)(r < 1 ? 1 : r > 65535 ? 65535 : r);
    hz = (int)(((((i64)(3 * ccz)) >> 8) * haze_k) >> 8);
    in->l[0] = 0;
    for (k = 0; k < 4; k++) {
        int l = pinep.lc[kind][turn][k] + loff;
        l = (l < 0 ? 0 : l > 48 ? 48 : l) + hz;
        in->l[1 + k] = (uint8_t)(l > 48 ? 48 : l);
        if (OX[k] * ex + OZ[k] * ez > 0 && pinep.lt[k] > lt) lt = pinep.lt[k];
    }
    in->l[5] = (uint8_t)(lt + hz > 48 ? 48 : lt + hz);
    in->tx0 = 1; in->tx1 = 0; in->ty1 = 0;
    if (trunk && dh >= ST_TRUNKH) {
        i64 hw = (3 * ppc) >> 4, fy = vt.y + (((((i64)(tip - foot) * HS * cp) >> 14) * ppc) >> 8);
        in->tx0 = (int)((vt.x - hw + 8) >> 4); in->tx1 = (int)((vt.x + hw - 8) >> 4);
        if (in->tx1 < in->tx0) in->tx0 = in->tx1 = (int)(vt.x >> 4);
        in->ty1 = (int)((fy - 8) >> 4);
    }
    small_trees++; small_hist[dh]++;
    return 1;
}
static void pine_q(const camera *c, int x, int z, int kind, int edge, i64 dx, i64 dz, stats *st) {
    static const int SX[4] = { -1, 1, 1, -1 }, SZ[4] = { -1, -1, 1, 1 }, OFF8[8] = { -3, -2, -1, 0, 0, 1, 2, 3 };
    const pinep_t *P = &pinep;
    int pine = kind < 2, H = P->H[kind], small = H <= 13, R16 = pine ? P->R16 : P->TREE16, FD16 = (pine ? PINE_FADE : 6) * 16;
    int r16 = (int)pk_isqrt((dx * dx + dz * dz) * 256), g, lid, base, tip, foot, fade8, thin8 = 256, w8, k, was_kind = cur_kind, was_terr = cur_terr;
    int jx8 = (((int)(hash2(x * 17 + 3, z * 29 + 7) & 255) - 128) * 128) >> 8, jz8 = (((int)(hash2(x * 23 + 5, z * 13 + 1) & 255) - 128) * 128) >> 8;
    int jh = (int)(hash2(x * 37 + 11, z * 41 + 9) & 255), turn, loff;
    i64 ox8, oz8;
    vtx vb[4], vt;
    if (r16 > P->LOOP16 || r16 >= R16 || (!pine && r16 > P->FR16)) return;
    fade8 = r16 < R16 - FD16 ? 256 : ((R16 - r16) * 256) / FD16;
    if (pine && r16 > P->D16) {                          /* thinned past the dense reach */
        i64 num = P->KD - (i64)(hash2(x * 59 + 7, z * 83 + 29) & 1023) * r16 * r16, keep8;
        if (num <= 0) return;
        keep8 = ((num >> 16) * P->RK) >> 16;
        if (keep8 < 256) fade8 = (int)((fade8 * keep8) >> 8);
        thin8 = (int)((r16 * P->RD) >> 12);
        if (thin8 > 563) thin8 = 563;
        if (thin8 < 256) thin8 = 256;
    }
    g = pk_tree_ground(x, z, pk_tg0);
    lid = pine ? g : g + P->FFL;
    foot = g - 1;
    tip = small ? g + 13 + ((jh * 3 + 256) >> 9) : g + ((H * (307 + ((77 * jh) >> 8)) + 128) >> 8);
    if (pine) {
        int TR16 = edge < 2 ? P->TRE16 : P->TRI16, kt8 = r16 < TR16 - P->HB16 ? 256 : r16 > TR16 + P->HB16 ? 0 : ((TR16 + P->HB16 - r16) * 256) / (2 * P->HB16);
        int t8 = PINE_TRUNK * (205 + ((102 * jh) >> 8)), in8 = ((t8 * kt8) >> 8) - 2 * (256 - kt8);   /* the trunk's height, 256ths of a unit */
        base = g + ((in8 * fade8 + 32768) >> 16);
        tip = g + (((tip - g) * fade8 + 128) >> 8);
        if (!edge) tip = base + (tip - base) * 3 / 4;
        if (tip <= base + 1) return;
    } else {
        base = lid - H / 4;
        if (!edge) tip = base + (tip - base) * 2 / 3;
        tip = lid + (((tip - lid) * fade8 + 128) >> 8);
        if (tip <= lid) return;
    }
    w8 = ((((small ? 154 : 192) * (218 + ((77 * jh) >> 8))) >> 8) * thin8) >> 8;
    if (fade8 < 256) w8 = (w8 * (102 + ((154 * fade8) >> 8))) >> 8;
    ox8 = (i64)x * 256 + 128 + jx8; oz8 = (i64)z * 256 + 128 + jz8;
    {
        int m8 = (w8 * 362) >> 8;                        /* its corners out to its half width x root 2 */
        if (opt_cull && box_out(c, (int)((ox8 - m8) >> 8), (int)((ox8 + m8 + 255) >> 8), (int)((oz8 - m8) >> 8), (int)((oz8 + m8 + 255) >> 8), pine ? foot : base, tip)) return;
    }
    turn = (int)(hash2(x * 53 + 7, z * 71 + 3) & 7);
    loff = OFF8[(hash2(x * 29 + 11, z * 37 + 5) >> 4) & 7];
    if (pine && P->SC16 && r16 > P->SC16 && opt_treesmall > 0
        && pine_small(c, ox8, oz8, tip, base, foot, base > g + 1, w8, kind, turn, loff)) return;
    if (pine && P->SC16 && r16 > P->SC16
        && pine_scaled(c, ox8, oz8, tip, base, foot, base > g + 1, w8, kind, turn, loff, st)) return;
    if (pine && P->ST16 && r16 > P->ST16 + (((int)(hash2(x * 89 + 5, z * 97 + 3) & 1023) - 512) * P->SB16 >> 10)   /* far: a stamp */
        && pine_stamp(c, ox8, oz8, tip, base, foot, base > g + 1, w8, kind, turn, loff, st)) return;
    cur_terr = 2;
    if (pine && base > g + 1) {                          /* the trunk: a square post, the dirt's brown */
        cur_kind = K_TRUNK;
        for (k = 0; k < 4; k++) {
            int k2 = (k + 1) & 3;
            i64 a[3] = { ox8 + SX[k] * 38, foot, oz8 + SZ[k] * 38 }, b[3] = { ox8 + SX[k2] * 38, foot, oz8 + SZ[k2] * 38 };
            i64 b1[3] = { b[0], base + 1, b[2] }, a1[3] = { a[0], base + 1, a[2] };
            pine_face(c, a, b, b1, SX[k] + SX[k2], SZ[k] + SZ[k2], 9, P->lt[k], st);
            pine_face(c, a, b1, a1, SX[k] + SX[k2], SZ[k] + SZ[k2], 9, P->lt[k], st);
        }
    }
    cur_kind = pine ? K_PINE : K_BROAD;
    {
        int cs = SIN[turn * 32 + 256], sn = SIN[turn * 32];   /* the turn: a 32nd of a turn a step, the table's sine */
        for (k = 0; k < 4; k++)
            vb[k] = transform_q(c, ox8 + (((i64)(SX[k] * cs - SZ[k] * sn) * w8) >> 14), oz8 + (((i64)(SX[k] * sn + SZ[k] * cs) * w8) >> 14), (i64)base * 256);
    }
    vt = transform_q(c, ox8, oz8, (i64)tip * 256);
    for (k = 0; k < 4; k++) {
        int k2 = (k + 1) & 3, l = P->lc[kind][turn][k] + loff;
        triangle(&vb[k2], &vb[k], &vt, 7, l < 0 ? 0 : l > 48 ? 48 : l, st);
    }
    cur_kind = was_kind; cur_terr = was_terr;
}
static int tree_ground(int x, int z, int g, double r) {
    double px = x + 0.5, pz = z + 0.5, h, hm;
    int L;
    static int dbg = -1;
    if (!opt_tin || !tin_built) return g;
    if (pk_tgrid) return pk_tree_ground(x, z, pk_tg0);   /* (pines_draw's tile) */
    L = tin_dlevel((int)floor(px / TIN_T), (int)floor(pz / TIN_T));
    h = tree_hl(L, x, z);
    if (h < 0) return g;
    if (L < TIN_L - 1) {
        hm = tree_hl(L + 1, x, z);
        if (hm >= 0) h += (hm - h) * tin_k(L, px, pz);
    }
    if (dbg < 0) { dbg = getenv("TREEDBG") != NULL; if (dbg) atexit(tree_dprint); }
    if (dbg) { int b = r < 64 ? 0 : r < 144 ? 1 : r < 244 ? 2 : 3; double d = fabs(h - g); tree_dn[b]++; tree_dsum[b] += d; if (d > tree_dmax[b]) tree_dmax[b] = d; }
    return env_once(&env_treefine, "TREEFINE") ? g : (int)lrint(h);
}
static int pal_block_on;                 /* (the palette block, below: its forward declarations) */
static void palb_apply(void);
static void gather(const camera *c, stats *st) {
    int cx = (int)(((ring_on ? ring_x : c->x) >> 8) & ~(i64)3) + opt_snap, cz = (int)(((ring_on ? ring_z : c->z) >> 8) & ~(i64)3) + opt_snap;
    int r, x, z;
    cam_zq = c->z;
    if (opt_tin) {                                         /* -tinalt: this frame's reach, and the world's fall with it */
        tin_frame(opt_tinalt ? c->y - (i64)rground8(c->x, c->z) * HS / 256 : 0);
        tin_far = tin_reach8(tin_alt8);
        if (opt_tinalt) FALL_R0 = tin_far - 64;
        pine_dense_now = pine_dense_at(tin_alt);
    }
    sky_camv = *c; sky_cam_ok = 1;                         /* (the sky's bodies are drawn with the sky, after the raster) */
    sky_dip_set(c);
    if (pal_block_on) palb_apply(); else set_palette(c->x);   /* the palette: computed, or the 65816's block */
    if (cmd_sky_set) { int kc; for (kc = 0; kc < 3; kc++) PAL1[15][kc] = (uint8_t)cmd_sky_rgb[kc]; }   /* the 65816's sky colour (op 4): PAL1 entry 15 is SKY */
    if (opt_sun && opt_shadow && !opt_fixedlight) shadow_sweep(c->x);   /* (the core: spread over frames, the sun moves slowly) */
    if (opt_near) { near_ring(c, st); cur_fine = 0; }    /* half-cell detail in ring 0's hole */
    if (opt_tin) tin_gather(c, st, cx, cz);             /* -tin: the tiles instead of the rings */
    else {
    /* each ring's outer box: rings 0 and 1 on the camera's 4-cell grid; with 4 rings ring 2's outer edge
       goes out to the 8-cell grid (128 to 135 cells a side) so it is ring 3's edge, and ring 3 is centred
       on 8 cells; a ring's hole is the ring inside's box */
    int bx0[NLV], bx1[NLV], bz0[NLV], bz1[NLV], c8x = cx & ~7, c8z = cz & ~7;
    for (r = 0; r < nrings; r++) {
        bx0[r] = cx - RING_OUT[r]; bx1[r] = cx + RING_OUT[r]; bz0[r] = cz - RING_OUT[r]; bz1[r] = cz + RING_OUT[r];
        if (nrings == 4 && r == 2) { bx0[r] &= ~7; bz0[r] &= ~7; bx1[r] = (bx1[r] + 7) & ~7; bz1[r] = (bz1[r] + 7) & ~7; }
        if (r == 3) { bx0[r] = c8x - RING_OUT[r]; bx1[r] = c8x + RING_OUT[r]; bz0[r] = c8z - RING_OUT[r]; bz1[r] = c8z + RING_OUT[r]; }
    }
    for (r = 0; r < nrings; r++) {
        int s = 1 << r;
        int band = r < nrings - 1 ? 2 * s : 0;            /* the outermost ring has no coarser one */
        int x0 = bx0[r], x1 = bx1[r], z0 = bz0[r], z1 = bz1[r];
        int hx0 = r ? bx0[r - 1] : cx - RING_IN[0], hx1 = r ? bx1[r - 1] : cx + RING_IN[0];   /* the hole */
        int hz0 = r ? bz0[r - 1] : cz - RING_IN[0], hz1 = r ? bz1[r - 1] : cz + RING_IN[0];
        int sh = 3 + r, w = CB << r, nb = GN / w, vbx = x0 >> sh, vbz = z0 >> sh;
        static uint8_t vis[VISN][VISN];
        /* the blocks the ring touches (outside its hole), tested once each */
        {
            int bx, bz;
            for (bz = vbz; bz <= (z1 - 1) >> sh; bz++)
                for (bx = vbx; bx <= (x1 - 1) >> sh; bx++) {
                    int X0 = bx * w, Z0 = bz * w, k = (bz & (nb - 1)) * nb + (bx & (nb - 1));
                    if (X0 >= hx0 && X0 + w <= hx1 && Z0 >= hz0 && Z0 + w <= hz1) { vis[bz - vbz][bx - vbx] = 0; continue; }
                    st->blocks += opt_cull; st->sram += 2 * opt_cull;   /* (its bounds, 2 B) */
                    vis[bz - vbz][bx - vbx] = !(opt_cull && (opt_nudge ? box_out(c, X0 - npad[r][k], X0 + w + npad[r][k], Z0 - npad[r][k], Z0 + w + npad[r][k], nbmin[r][k], nbmax[r][k])
                                                                       : box_out(c, X0, X0 + w, Z0, Z0 + w, bmin[r][k], bmax[r][k])));   /* (-nudge: half a step out) */
                    st->bculled += !vis[bz - vbz][bx - vbx];
                }
        }
#define VIS(x, z) vis[((z) >> sh) - vbz][((x) >> sh) - vbx]
        if (band && ((x0 | z0 | x1 | z1) & (2 * s - 1))) { fprintf(stderr, "gather: ring %d's edge isn't on its 2x2 blocks' grid\n", r); exit(1); }
        /* the inside of the ring: plain quads */
        for (z = z0 + band; z < z1 - band; z += s)
            for (x = x0 + band; x < x1 - band; x += s) {
                if (x >= hx0 && x < hx1 && z >= hz0 && z < hz1) continue;
                if (!VIS(x, z)) continue;
                /* the diagonal: a-d when those two corners share a material and
                 * b, c don't, so a border runs along it rather than in steps
                 * (a rule on the vertex materials: no bit to store) */
                int ad = opt_tri && CELL(matL[r], x, z) == CELL(matL[r], x + s, z + s) && CELL(matL[r], x + s, z) != CELL(matL[r], x, z + s);
                if (opt_nudge) ad = nu_ad(r, x, z);      /* -nudge: a diagonal that doesn't cross a border where it can */
                if (!r && CELL(tdg, x, z)) ad = CELL(tdg, x, z) - 1;   /* (kept for a triangle's own material) */
                if (ad) {
                    grid_tri(c, x, z, x, z + s, x + s, z + s, s, st);
                    grid_tri(c, x, z, x + s, z + s, x + s, z, s, st);
                } else {
                    grid_tri(c, x, z, x, z + s, x + s, z, s, st);
                    grid_tri(c, x + s, z, x, z + s, x + s, z + s, s, st);
                }
            }
        if (!band) continue;
        /* the outer band: 2s x 2s blocks, their outer sides the coarser ring's */
        for (z = z0; z < z1; z += 2 * s)
            for (x = x0; x < x1; x += 2 * s) {
                int south = z == z0, north = z + 2 * s == z1, west = x == x0, east = x + 2 * s == x1;
                if ((south || north || west || east) && VIS(x, z)) block(c, x, z, s, south, east, north, west, st);
            }
#undef VIS
    }
    }
    cur_kind = K_CLOUD;
    if (opt_clouds) sky_objects(c, st);
    cur_kind = K_WOOD;                                    /* (forest_tree sets its own) */
    if (opt_canopy && nforest) { forest_mesh(c, st); if (opt_treestamp > 0) stamps_finish(c, st); }
    cur_kind = K_SPRITE;
    if (opt_sprites && nmoam) mesh_sprites(c, st);
    cur_kind = K_OTHER;
    if (nfsnap) fog_zones(c, st);
    cur_kind = K_GROUND;
}

/* ============================================================ raster */
static uint8_t fb_o[SH][SW];                              /* -objmock: the sprite layer's colour (16-79), 0 none */
static uint8_t fb_b[SH][SW];                              /* BG2, the sun or moon band: palette x 16 + index (49-95), 0 none */
/* The hero's silhouette: fb_hm marks the hero's pixels whatever is in front (sil_pal: its OBJ palette
   - 4, -1 off). When less than a tenth of it shows, every other hidden pixel is drawn in its
   palette's colour 15 (the silhouette's), the canopy showing through between: a ghost of the hero
   through a tall forest (or a hill), the sprite's own tiles, no colour of BG1's. */
static uint8_t fb_hm[SH][SW];
static int sil_pal = -1, sil_mask, sil_vis, sil_drawn, opt_nosil = 0;
static const uint8_t SIL_RGB[3] = { 20, 22, 27 };
static uint8_t fb_m[SH][SW], fb_l[SH][SW], fb_cov[SH][SW];   /* fb_cov: inside a terrain triangle (bit 0) or scenery's, a forest's (bit 1): the holes check */
static uint8_t fb_far[SH][SW];
/* -skyscreen N (John, 2026-11-09: "the sun and moon and stars to properly fade behind the gradient"): the sky back
   in BG1, a screen of it over what's behind. BG1's sky pixels are the horizon colour (the nearest of BG1's colours
   to the old palette's horizon sky) or transparent; behind them the backdrop, the old zenith sky (a free colour a
   frame), and the sun, the moon and the stars (on the cart BG2, out of the colour math). A row's share of horizon
   pixels is the old sky's place there between the two, in 16ths, by a pattern: N 1 whole lines, 2 dashes 16 wide,
   scattered. What is behind shows only through the transparent pixels, so the bodies fade as they sink into the
   denser sky low down. fb_body: a body's pixel (its colour in fb_bodyc, as BG1 would show it, for the preview) */
static int opt_skyscreen = 0;
/* -sky3 (John, 2026-11-09: "the 3 gradient bands I could see like in r3d_world2048.hxv"): the sky as that clip had it,
   three bands by elevation: the upper sky one colour, then a band of the two on alternate pixels, then the lower
   sky's colour to the horizon. Both are the backdrop (colour 0, free a frame: the old sky low in the view) less a
   BG3 shade: 0 below, and above the one that comes nearest the old sky up there (fam_sky3j). The edges at light
   10 and 20 of 48 (rows 25 and 50 in a level view, where the old clip's were). The bodies stay in BG1, in front */
static int opt_sky3 = 0, fam_sky3j = 1;
/* -skydith (John, 2026-11-09: "like r3d_split.hxv since that works on our new palette, just make sure the gradient
   is more correct even with the dithering"): -split's sky, the backdrop less BG3's shades dithered 4 x 4 in 16ths,
   but true to the old palette's sky: the backdrop (colour 0, free a frame) is the old horizon sky through the
   brightness, so shade 0 is the horizon, and each light's place along the four shades (the old sky's colour
   there projected onto them, the nearest segment) is its mix. By night the old sky's spread narrows and so does
   the mix (-split stretched every time over all four shades, its night by graying the shades). The bodies in BG1 */
static int opt_skydith = 0;
static uint8_t fam_dithU[49];                           /* a light's place along the shades, 16ths (0: the backdrop less COLDATA, 48: less shade 3) */
static uint8_t fb_body[SH][SW], fb_bodyc[SH][SW][3];
static uint8_t fam_scrA[3], fam_scrB = 0, fam_scrT[49];                          /* -split -farclean: a pixel past the distance (no dither) */
static uint16_t fb_iz[SH][SW];                          /* -split -hdark: the pixel's depth (1/cells x 65536), 0: none drawn */
static int8_t fb_fsh[SH][SW];                            /* a flowing pixel's shade moved (half steps), 0 none (flow_shade) */
static uint8_t fb_sm[SH][SW], fb_tw[SH][SW], fb_fine[SH][SW];                  /* for the checks: a model's shadow marked; a terrain triangle won (2: scenery, trees and rims; 3: a low wood's top) */
static uint16_t fb_z[SH][SW];                                 /* and the depth */
/* -fam (2026-11-09, docs/3d-core.md "The plan"): the pixel as a colour family and a shade, not a material.
   fb_s: each pixel's light before dithering (255: set by a level, the sky's bodies); fb_e1, fb_e3: the
   BG1 and BG3 indices the family and shade resolve to (encoded and previewed in place of fb_m, fb_l) */
static int opt_fam = 0;
static uint8_t fb_s[SH][SW], fb_e1[SH][SW], fb_e3[SH][SW];
static long tile_tested[RTX * RTY];                           /* the raster's work a tile (pixels tested), for `sched` */

static int level_of(int s, int x, int y) {
    int l;
    if (!opt_dither || opt_solid) { l = (s + 8) >> 4; return l > 3 ? 3 : l; }
    if (opt_dither2 == 2) {                              /* -dither2q: the 2 x 2 pattern in quarters, 13 shades */
        l = (s >> 4) + ((s & 15) > B2T[y & 1][x & 1]);
        return l > 3 ? 3 : l;
    }
    if (opt_dither2) {                                   /* to the nearest half level: a half is a checkerboard */
        int q = (s + 4) >> 3;
        l = (q >> 1) + ((q & 1) && ((x + y) & 1));
        return l > 3 ? 3 : l;
    }
    l = (s >> 4) + ((s & 15) > BAYER[y & 3][x & 3]);
    return l > 3 ? 3 : l;
}

/* The sky: what no triangle covers, colour 15 with the light rising toward
 * the bottom of the screen, dithered like the ground. A colour of its own,
 * not the backdrop: the siphon takes every HDMA channel, so there's none
 * for a backdrop gradient, and colour 0 stays black for the side columns
 * the window masks. */
#define SKY     15
/* -sky: the sun, the moon and the stars, drawn in the sky's pixels only (so terrain, clouds and mist
 * hide them). A body's direction is projected as a point at infinity through the camera's rotation.
 * The sun: a disc of SUN_R pixels in colour 13 (the sun's: warm white, orange setting), the sky round
 * it a level brighter out to SUN_GLOW. The moon: its own clock and phases (moon_draw). The stars: a fixed catalogue on the celestial sphere (right ascension, declination,
 * brightness 1-3), turned by the local hour and tilted by the latitude like the sun (so each hemisphere
 * has its own sky and it wheels through the night), one pixel each, fading in as the daylight goes.
 * Per frame: ~400 rotations and the plots. Procedural: no skybox to store or send. */
static int opt_sky = 1, sky_cam_ok = 0;                   /* -nosky: no sun, moon or stars */
static camera sky_camv;
#define SUN_R    5
#define SUN_GLOW 12

/* -skyk K: the stars answer the observer's travel at K of the true rate (their longitude and latitude
 * both), as if their sphere were a planet 1/K the size: steady as you walk, still turning over a
 * journey, each hemisphere's sky still its own (K x 180 degrees apart pole to pole). The sun and moon
 * keep the true rate: the sun's direction is the lighting's. After a lap the stars are turned (1 - K)
 * of a turn: nothing to see, as there is nothing to check them against. */
static double opt_skyk = 0.125, sky_k = 1.0;            /* -skyk K; the core's star-rate register, 256ths (32) */
static double star_hour(i64 cam_x) { if (cmd_star_on) return cmd_star_rot; return sun_tod + sun_frac / 64.0 + opt_skyk * cam_x * 4.0 / opt_worldc; }
static double sky_phi(void) {                            /* the observer's latitude for a body, radians (+ north) */
    double phi = opt_globe ? sky_k * lat_raw(cam_zq / 256.0) : 0;
    if (sky_star && sky_phi_force < 1e8) phi = sky_phi_force;
    if (phi > 256) phi = 256;
    if (phi < -256) phi = -256;
    return -phi * 2 * M_PI / 1024;
}
static void sky_dir(double hour, double dec1024, double *sv) {   /* a body at this hour angle and declination */
    double phi = sky_phi(), a = hour * 2 * M_PI / 1024, d = dec1024 * 2 * M_PI / 1024;
    sv[1] = sin(phi) * sin(d) + cos(phi) * cos(d) * cos(a);
    sv[0] = -cos(d) * sin(a);
    sv[2] = -(cos(phi) * sin(d) - sin(phi) * cos(d) * cos(a));
}
static int sky_project(const double *w, double *sx, double *sy) {   /* a world direction to the screen; 0 if behind */
    const camera *c = &sky_camv;
    double syw = sinq(c->yaw, cam_yf) / 16384.0, cyw = sinq(c->yaw + 256, cam_yf) / 16384.0;
    double sp = sinq(c->pitch, cam_pf) / 16384.0, cp = sinq(c->pitch + 256, cam_pf) / 16384.0;
    double x1 = w[0] * cyw - w[2] * syw, z1 = w[0] * syw + w[2] * cyw;
    double cyv = w[1] * cp + z1 * sp, czv = z1 * cp - w[1] * sp;
    if (czv <= 1e-6) return 0;
    *sx = 120 + opt_focal * x1 / czv; *sy = 96 - opt_focal * cyv / czv;
    return 1;
}
/* The moon on its own clock: its elongation (how far it has moved east of the sun, 1024ths of a turn)
 * grows a whole turn every opt_moondays days, so it rises later each day and goes through its phases:
 * new (0, with the sun), first quarter (256, up in the afternoon and evening), full (512, opposite: up
 * all night), last quarter (768, up after midnight into the morning). In the core a register the game
 * writes like the time (it doesn't advance itself); the model's flights advance it with their clock.
 * Its declination swings with it (the sun's at new moon, the opposite at full). The lit side faces the
 * sun: each disc pixel is a point on the moon's sphere, lit if it faces the sun, so crescents and
 * gibbous phases fall out. Dark side: the sky, but no stars through it. By day it is only a pale patch
 * (its lit pixels the sky a level brighter), through dusk too; white once the sky is dark. */
#define MOON_R 4
static int sky_shade(int y);
static int opt_moonbreak = 0;
static double opt_moon = 475, opt_moondays = 8, moon_elapsed = 0;   /* -moon E (1024ths), -moondays D; elapsed: 1024ths of days */
static double moon_el(void) { return fmod(opt_moon + moon_elapsed / opt_moondays, 1024); }
static double moon_r = MOON_R;                           /* the disc's radius: MOON_R (-nomerge), else BG2's moon's size (B2_MOONR, 11) */
/* how far below the true horizon the sun and moon are still drawn (the sine of the elevation). The
   world curves away (curve_drop), so from height the hills' skyline is several degrees below the
   eye line: a fixed cut near 0 (it was -0.05) made the setting sun vanish in open sky above them.
   Drawn down to here and only in sky pixels, the terrain hides them as they sink. */
#define BODY_LOW (-0.25)
static int sky_count(uint8_t sky[SH][SW], double px, double py, double r) {   /* sky pixels within r of a point */
    int x, y, n = 0;
    for (y = (int)floor(py - r); y <= (int)ceil(py + r); y++)
        for (x = (int)floor(px - r); x <= (int)ceil(px + r); x++)
            if (x >= 0 && x < SW && y >= 0 && y < SH && sky[y][x] && (x + 0.5 - px) * (x + 0.5 - px) + (y + 0.5 - py) * (y + 0.5 - py) <= r * r) n++;
    return n;
}
static void sun_vec(double hour, double *sv) {          /* the sun's world direction: the 65816's (op 5), else from the hour */
    if (cmd_sun_on) { sv[0] = cmd_sun[0]; sv[1] = cmd_sun[1]; sv[2] = cmd_sun[2]; return; }
    sky_dir(hour, opt_tilt, sv);
}
static void moon_vec(double hour, double *mv) {         /* the moon's: the 65816's (op 6), else its orbit */
    if (cmd_moon_on) { mv[0] = cmd_moon[0]; mv[1] = cmd_moon[1]; mv[2] = cmd_moon[2]; return; }
    sky_dir(hour - moon_el(), opt_tilt * cos(moon_el() * 2 * M_PI / 1024), mv);
}
/* where the moon is on the screen, the sun's direction on the screen from it (tx, ty), and the phase
   angle's cosine and sine; 0 if it's down or behind the camera */
static int moon_view(double hour, double *px, double *py, double *tx, double *ty, double *cpsi, double *spsi) {
    double el = moon_el(), m[3], s[3], qx, qy, tl, dot;
    moon_vec(hour, m);
    sun_vec(hour, s);
    if (m[1] <= BODY_LOW || !sky_project(m, px, py)) return 0;
    /* the sun's direction on the screen from the moon: project a point a little toward the sun */
    dot = s[0] * m[0] + s[1] * m[1] + s[2] * m[2];
    {
        double q[3] = { m[0] + 0.01 * (s[0] - dot * m[0]), m[1] + 0.01 * (s[1] - dot * m[1]), m[2] + 0.01 * (s[2] - dot * m[2]) };
        if (!sky_project(q, &qx, &qy)) { qx = *px + 1; qy = *py; }
    }
    *tx = qx - *px; *ty = qy - *py; tl = hypot(*tx, *ty);
    if (tl < 1e-9) { *tx = 1; *ty = 0; } else { *tx /= tl; *ty /= tl; }
    *cpsi = -dot;                                        /* the phase angle: between the viewer and the sun, seen from the moon */
    *spsi = sqrt(fmax(0, 1 - *cpsi * *cpsi));
    return 1;
}
/* the maria, in the disc's units (x right, y down, radius 1): Imbrium, Serenitatis, Tranquillitatis,
   Procellarum, Nubium, Fecunditatis, Crisium, Frigoris; edges dithered */
static const double MARIA[8][3] = {
    { -0.30, -0.42, 0.30 }, { 0.22, -0.36, 0.20 }, { 0.36, -0.02, 0.24 }, { -0.62, 0.02, 0.34 },
    { -0.12, 0.46, 0.20 }, { 0.62, 0.30, 0.14 }, { 0.74, -0.30, 0.11 }, { -0.05, -0.80, 0.12 },
};
/* a pixel of the disc (u, w: its centre in the disc's units; lx, ly: its place in the disc, for the dither)
   is mare: as the BG2 art (one mask, 128 B in the core) */
static int moon_mare(double u, double w, int lx, int ly) {
    double m = 0;
    int i;
    for (i = 0; i < 8; i++) {
        double e = 1 - hypot(u - MARIA[i][0], w - MARIA[i][1]) / MARIA[i][2];
        if (e > m) m = e;
    }
    return m * 3 > (BAYER[ly & 3][lx & 3] + 0.5) / 16;
}
/* is a pixel of the disc lit: exact on the sphere, each pixel its own (the BG2 moon's palettes cut it in
   7 buckets a half) */
static int moon_lit(double dx, double dy, double tx, double ty, double cpsi, double spsi) {
    double u = (dx * tx + dy * ty) * (opt_moonbreak ? -1 : 1);   /* toward the sun on the screen (-moonbreak: away) */
    return u * spsi + sqrt(fmax(0, 1 - dx * dx - dy * dy)) * cpsi > 0;   /* (the second: toward the viewer) */
}
/* The moon in BG1 (the default since 2026-11-07, John: BG2 freed for a text overlay; -bg2 the old way),
 * drawn by the renderer in the sky's pixels, as the sun: terrain, clouds and sprites in front hide it.
 * By night the highlands in colour 14 (the stars' fixed (24, 24, 27)) and the maria in snow (12: the
 * night palette's third, so a darker grey), both at the night's light level; by day the lit highlands
 * the sky a light level brighter and the maria half that (every other pixel, dithered). The dark side
 * is the sky, hiding the stars behind it at night. -nomerge: one colour, as before. */
static void moon_draw(uint8_t sky[SH][SW], double hour) {
    double px, py, tx, ty, cpsi, spsi;
    int x, y, day = day_k > 8, lv = day_k > 0 ? 1 : 2, R = (int)ceil(moon_r);   /* white only once the sky is dark: colour 13 is warm while any sun lights it */
    if (!moon_view(hour, &px, &py, &tx, &ty, &cpsi, &spsi)) return;
    for (y = (int)floor(py) - R; y <= (int)floor(py) + R; y++)
        for (x = (int)floor(px) - R; x <= (int)floor(px) + R; x++) {
            double dx = (x + 0.5 - px) / moon_r, dy = (y + 0.5 - py) / moon_r, r2 = dx * dx + dy * dy;
            int lx = x - (int)floor(px), ly = y - (int)floor(py), mare;
            if (x < 0 || x >= SW || y < 0 || y >= SH || !sky[y][x] || r2 > 1) continue;
            mare = opt_merge && moon_mare(dx, dy, lx, ly);
            if (moon_lit(dx, dy, tx, ty, cpsi, spsi)) {
                if (day) {
                    int l0 = level_of(sky_shade(y), x, y), up = mare ? ((lx + ly) & 1) : 1;
                    fb_m[y][x] = SKY; fb_l[y][x] = (uint8_t)(l0 + up < 3 ? l0 + up : 3);
                }
                else if (opt_merge) { fb_m[y][x] = (uint8_t)(mare ? 12 : 14); fb_l[y][x] = (uint8_t)lv; }   /* the stars' colour; the maria snow's */
                else { fb_m[y][x] = (uint8_t)SUNC; fb_l[y][x] = (uint8_t)lv; }
            } else if (!day) { fb_m[y][x] = SKY; fb_l[y][x] = (uint8_t)level_of(sky_shade(y), x, y); }   /* the dark side hides the stars */
        }
}
/* ---- -bg2 (on by default): the moon on BG2, 32 x 32, with its maria ----
 * The sun is BG1's (the hot colour, shared with lava); the moon is always BG2's, in BG2's own palettes
 * 4 and 5 (CGRAM 64-95), so it costs the terrain's palette nothing. Static tiles in the tilemap's
 * unshown rows: rows 24-27 cols 0-3 hold its map entries; its 12 tiles (a 22-pixel disc in a 32 x 32
 * box: the four corner tiles are empty) fill the rest, the second halves of rows 24-27 (4) and rows
 * 28-31 (8). No flips: the maria are its own, not mirrored. The corner entries point at one blank
 * tile kept in the sprite pool (table 2's last, $FFE0: BG2 tile 1023). BG2's char base is $8000.
 * One band a frame, BG2 on for the box's lines, clipped by window 2 to its 32 columns, scrolled so the
 * box sits on the moon. BG2 is below BG1, so where the disc shows the renderer leaves BG1 transparent
 * (colour 0) in sky pixels only: terrain, clouds and sprites in front hide it. No colour math on BG2.
 * The phase: each pixel holds its distance across its row of the disc, |x| / half-chord, in 7 buckets,
 * and whether it is highland or mare: index = bucket (1-7), + 7 for a mare. The left half's tiles take
 * palette 4, the right half's palette 5, each bucket lit (highland or mare grey) or the sky. On a
 * sphere the terminator is a straight cut in those units (lit iff t sin psi + sqrt(1 - t^2) cos psi > 0,
 * the same in every row), so every phase is two palettes: ~60 B a frame. The lit side is left or
 * right (the sign of the sun's direction on the screen), not tilted. By day the renderer leaves BG1's
 * dithered sky over the dark side (only the lit pixels are cleared): only the pale lit part shows. */
#define B2_MOONR  11.0
#define B2_NB     7
#define B2_BASE   0x8000
#define B2_BLANK  0xFFE0                                 /* a blank tile in the sprite pool: BG2 tile 1023 */
#define B2_GLOW   20                                     /* BG1's halo round the sun: the sky a level brighter */
static int opt_bg2 = 0;                                  /* -bg2: the moon on BG2 (the default until 2026-11-07; BG2 is the text overlay's now) */
static uint8_t b2m[32][32];                              /* the moon: colour indices 0-14 */
static uint8_t B2PAL[3][16][3];                          /* palettes 3 (unused), 4, 5 */
static int b2_body = -1, b2_bx, b2_by, b2_y0, b2_y1;     /* the band's body (1 the moon, -1 none), its box's top-left, its lines */
static int b2_corner_bad = 0;                            /* (art check) a corner tile not empty */
static void b2_art(void) {
    int x, y, i;
    for (y = 0; y < 32; y++)
        for (x = 0; x < 32; x++) {
            double dx = x + 0.5 - 16, dy = y + 0.5 - 16, d = hypot(dx, dy), m = 0;
            int v = 0;
            if (d <= B2_MOONR) {
                double c = sqrt(B2_MOONR * B2_MOONR - dy * dy), t = fabs(dx) / c, u = dx / B2_MOONR, w = dy / B2_MOONR;
                int bk = (int)floor(t * B2_NB);
                v = 1 + (bk > B2_NB - 1 ? B2_NB - 1 : bk);
                for (i = 0; i < 8; i++) {                /* how deep in a mare: 1 at its middle, 0 at its edge */
                    double e = 1 - hypot(u - MARIA[i][0], w - MARIA[i][1]) / MARIA[i][2];
                    if (e > m) m = e;
                }
                if (m * 3 > (BAYER[y & 3][x & 3] + 0.5) / 16) v += B2_NB;
            }
            b2m[y][x] = (uint8_t)v;
            if (v && (x < 8 || x >= 24) && (y < 8 || y >= 24)) b2_corner_bad = 1;
        }
}
/* the moon's bucket b (1-7) on the side s (-1 left, +1 right) lit, for the sun's side sgn */
static int b2_lit(int b, int s, int sgn, double cpsi, double spsi) {
    double t = (b - 0.5) / B2_NB, u = s * sgn * t;
    return u * spsi + sqrt(1 - t * t) * cpsi > 0;
}
static int b2_bucket(int v) { return (v - 1) % B2_NB + 1; }
/* the static block: the moon's map entries and 12 tiles, in the tilemap's rows 24-31 */
static uint8_t vram[65536];
static int b2_tile_addr(int k) { return k < 4 ? MAP + (24 + k) * 64 + 32 : MAP + 28 * 64 + 32 * (k - 4); }
static void b2_vram(void) {
    int r, c, k = 0, row, col;
    memset(vram + B2_BLANK, 0, 32);
    for (r = 0; r < 4; r++)
        for (c = 0; c < 4; c++) {
            int corner = (r == 0 || r == 3) && (c == 0 || c == 3), t, e, a = MAP + 2 * ((24 + r) * 32 + c);
            if (corner) t = (B2_BLANK - B2_BASE) / 32;
            else {
                uint8_t *tl = vram + b2_tile_addr(k);
                t = (b2_tile_addr(k) - B2_BASE) / 32;
                for (row = 0; row < 8; row++) {
                    uint8_t pl[4] = { 0, 0, 0, 0 };
                    for (col = 0; col < 8; col++) {
                        int v = b2m[r * 8 + row][c * 8 + col], i;
                        for (i = 0; i < 4; i++) if (v >> i & 1) pl[i] |= (uint8_t)(0x80 >> col);
                    }
                    tl[2 * row] = pl[0]; tl[2 * row + 1] = pl[1]; tl[16 + 2 * row] = pl[2]; tl[16 + 2 * row + 1] = pl[3];
                }
                k++;
            }
            e = t | (c < 2 ? 4 : 5) << 10;
            vram[a] = (uint8_t)e; vram[a + 1] = (uint8_t)(e >> 8);
        }
}
/* the sky's colour at screen row y, plus lift light levels (the sky's dither, averaged) */
static void b2_skycol(int y, double lift, double *col) {
    double l = sky_shade(y < 0 ? 0 : y >= SH ? SH - 1 : y) / 16.0 + lift;
    int k, l0;
    if (l > 3) l = 3;
    l0 = (int)floor(l);
    for (k = 0; k < 3; k++) {
        double a = l0 >= 3 ? ADD3[3][k] : ADD3[l0][k] + (ADD3[l0 + 1][k] - ADD3[l0][k]) * (l - l0);
        col[k] = fmin(31, PAL1[SKY][k] + a);
    }
}
static void b2_put(int pal, int i, const double *c) {
    int k;
    for (k = 0; k < 3; k++) B2PAL[pal - 3][i][k] = (uint8_t)clamp31((int)lrint(c[k]));
}
/* this frame's band: the moon's palettes, its box, and BG1 cleared under its pixels */
static void b2_draw(uint8_t sky[SH][SW], double px, double py, double tx, double cpsi, double spsi) {
    static const double HIGH_N[3] = { 27, 27, 25 }, MARE_N[3] = { 16, 16, 17 };
    double sk[3], hi_d[3], ma_d[3], hi[3], ma[3], dk = day_k > 64 ? 1 : day_k / 64.0;
    int x, y, i, k, s, sgn = tx >= 0 ? 1 : -1, dayside = day_k > 8;
    b2_body = 1; b2_bx = (int)lrint(px - 16); b2_by = (int)lrint(py - 16);
    b2_y0 = b2_by < 0 ? 0 : b2_by; b2_y1 = b2_by + 31 >= SH ? SH - 1 : b2_by + 31;
    b2_skycol(b2_by + 16, 0, sk);
    b2_skycol(b2_by + 16, 1, hi_d);                      /* by day a pale patch: the sky a level brighter, */
    b2_skycol(b2_by + 16, 0.5, ma_d);                    /* the maria half that */
    for (k = 0; k < 3; k++) { hi[k] = HIGH_N[k] * (1 - dk) + hi_d[k] * dk; ma[k] = MARE_N[k] * (1 - dk) + ma_d[k] * dk; }
    for (s = 0; s < 2; s++)
        for (i = 1; i <= 2 * B2_NB; i++) {
            int lit = b2_lit(b2_bucket(i), s ? 1 : -1, sgn, cpsi, spsi);
            b2_put(4 + s, i, !lit ? sk : i > B2_NB ? ma : hi);
        }
    for (y = b2_y0; y <= b2_y1; y++)
        for (x = b2_bx < 0 ? 0 : b2_bx; x <= b2_bx + 31 && x < SW; x++) {
            int lx = x - b2_bx, ly = y - b2_by, v = b2m[ly][lx], pal = lx < 16 ? 4 : 5;
            if (!v || !sky[y][x]) continue;
            /* by day the dark side is BG1's own sky (its dither), BG1 left over it: a flat palette
               colour there would show as a disc; at night it stays, hiding the stars behind it */
            if (dayside && !b2_lit(b2_bucket(v), lx < 16 ? -1 : 1, sgn, cpsi, spsi)) continue;
            fb_m[y][x] = 0; fb_l[y][x] = 0; fb_b[y][x] = (uint8_t)(pal * 16 + v);
        }
}
static int b2_onscreen(double px, double py) { return px + 16 > 0 && px - 16 < SW && py + 16 > 0 && py - 16 < SH; }

static void stars_scatter(void) {                        /* no catalogue yet: 400 scattered evenly over the sphere */
    int i;
    if (stars_made) return;
    for (i = 0; i < 400; i++) {
        uint32_t h1 = hash2(i * 7 + 31337, 17), h2 = hash2(i * 13 + 4242, 29), h3 = hash2(i * 3 + 999, 7);
        star_ra[i] = (h1 & 0xFFFF) / 65536.0 * 1024;
        star_dec[i] = asin(2 * ((h2 & 0xFFFF) / 65536.0) - 1) * 1024 / (2 * M_PI);   /* even over the sphere */
        star_lv[i] = (h3 & 255) < 13 ? 3 : (h3 & 255) < 77 ? 2 : 1;
    }
    nstar = 400; stars_made = 1;
}
/* a star's direction (world) at the camera: its number */
static void star_dir(int i, double *sv) {
    sky_k = opt_skylat >= 0 ? opt_skylat : opt_skyk; sky_star = 1;
    sky_dir(star_hour(sky_camv.x) - star_ra[i], star_dec[i], sv);
    sky_k = 1.0; sky_star = 0;
}
/* the other way: a world direction to the right ascension and declination of the star that would stand there now
   (the editor: a click in the sky) */
static void star_undir(const double *sv, double *ra, double *dec) {
    double phi, u, v, l = sqrt(sv[0] * sv[0] + sv[1] * sv[1] + sv[2] * sv[2]), s0 = sv[0] / l, s1 = sv[1] / l, s2 = sv[2] / l;
    sky_k = opt_skylat >= 0 ? opt_skylat : opt_skyk; sky_star = 1;
    phi = sky_phi();
    sky_k = 1.0; sky_star = 0;
    v = sin(phi) * s1 - cos(phi) * s2; u = cos(phi) * s1 + sin(phi) * s2;
    *dec = asin(v < -1 ? -1 : v > 1 ? 1 : v) * 1024 / (2 * M_PI);
    *ra = star_hour(sky_camv.x) - atan2(-s0, u) * 1024 / (2 * M_PI);
    *ra -= 1024 * floor(*ra / 1024);
}
/* ---- the sun and the moon as stamps (-oldsky: the drawn-by-geometry sun and moon, for comparison). The 65816 has the
 * angles it sent; it projects them onto the screen with tables (below: sine and cosine of 1024ths, a reciprocal of the
 * depth), the same frame as sky_project. A stamp: a small grid, each pixel clear, or a material and light written over the
 * sky, or a light level added to the sky's (the glow). The moon's phase is one of eight stamps, chosen by the azimuth
 * between the moon and the sun. Only sky pixels take a stamp, so the terrain still hides them. */
static int opt_oldsky = 0;
#include "../../../snes/sky_clock/sky_tables.h"   /* the sky's tables: SKY_SIN (Q14) and SKY_RECIP, the 65816's too (sky.c) */
static void trig_make(void) { }                  /* (the tables are in sky_tables.h) */
#define TS(a) ((int)SKY_SIN[(a) & 1023])
#define TC(a) ((int)SKY_SIN[((a) + 256) & 1023])
static int skm14(int a, int b) { return (a * b) >> 14; }   /* floor, as the 65816's multiplier words give it */
/* a body's screen position from its azimuth and elevation (1024ths) and the camera's yaw and pitch: the core's integer
 * model, which the 65816 computes too (snes/sky_clock/sky.c, sk_body), bit for bit. 0 when it is behind the camera, more
 * than 76 degrees off the view's middle, off the screen (the tangent beyond 1), or below the sun's horizon margin (BODY_LOW) */
static int body_screen_tbl(int yaw, int pitch, int az, int el, int *sx, int *sy) {
    int ce, se, w0, w1, w2, cy, syw, cp, sp, x1, z1, cyv, czv, i, rr, rx, ry;
    trig_make();
    if (el < -41 || el > 256) return 0;
    ce = TC(el); se = TS(el);
    w0 = skm14(ce, TS(az)); w1 = se; w2 = skm14(ce, TC(az));
    cy = TC(yaw); syw = TS(yaw); cp = TC(pitch); sp = TS(pitch);
    x1 = skm14(w0, cy) - skm14(w2, syw);
    z1 = skm14(w0, syw) + skm14(w2, cy);
    cyv = skm14(w1, cp) + skm14(z1, sp);
    czv = skm14(z1, cp) - skm14(w1, sp);
    if (czv < 4096) return 0;
    if (x1 > czv || x1 < -czv || cyv > czv || cyv < -czv) return 0;
    i = czv >> 5; if (i > 511) i = 511;
    rr = SKY_RECIP[i];                               /* 2^27 / czv */
    rx = (x1 * rr) >> 13; ry = (cyv * rr) >> 13;     /* x / depth, Q14 */
    *sx = 120 + skm14(opt_focal, rx);
    *sy = 96 - skm14(opt_focal, ry);
    return 1;
}
typedef struct { int w, h, ox, oy, day_add; uint8_t *mode, *mat, *lt; } skystamp_t;   /* mode: 0 clear, 1 write mat and light, 2 add a light; day_add: a mode 1 pixel adds a light by day (the moon's lit side) */
static skystamp_t stamp_sun, stamp_moon[8];
static uint8_t sun_m[41 * 41], sun_t[41 * 41], sun_l[41 * 41];   /* up to the halo's B2_GLOW (20) each side */
static uint8_t moon_m[8][41 * 41], moon_t[8][41 * 41], moon_l[8][41 * 41];   /* up to B2_MOONR (11) each side */
static int skystamps_made = 0;
static void stamps_make(void) {
    int x, y, p;
    if (skystamps_made) return;
    {   /* the old drawing's sizes: the halo (B2_GLOW with merge or bg2, else SUN_GLOW), the disc (7 with merge, else SUN_R);
         * the disc's light 0 with merge, else 3 */
        int gr = (opt_merge || opt_bg2) ? B2_GLOW : SUN_GLOW, S = 2 * gr + 1;
        double dr = opt_merge ? 7.0 : SUN_R;
        stamp_sun.w = stamp_sun.h = S; stamp_sun.ox = stamp_sun.oy = gr; stamp_sun.day_add = 0;
        stamp_sun.mode = sun_m; stamp_sun.mat = sun_t; stamp_sun.lt = sun_l;
        for (y = 0; y < S; y++)
            for (x = 0; x < S; x++) {
                int dx = x - gr, dy = y - gr, d2 = dx * dx + dy * dy, k = y * S + x;
                sun_m[k] = (uint8_t)(d2 <= dr * dr ? 1 : d2 <= gr * gr ? 2 : 0);
                sun_t[k] = (uint8_t)SUNC; sun_l[k] = (uint8_t)(opt_merge ? 0 : 3);
            }
    }
    {
        int mr = (opt_merge || opt_bg2) ? B2_MOONR : MOON_R, S = 2 * mr + 1;   /* the old drawing's radius (moon_r) */
        for (p = 0; p < 8; p++) {                    /* 0 new, 4 full; 1-3 waxing, 5-7 waning */
            skystamp_t *st = &stamp_moon[p];
            int sgn = p <= 4 ? -1 : 1, kf = p <= 4 ? p : 8 - p;   /* the sun's side: left while the moon is east of it */
            double f = (1 - cos(kf * M_PI / 4)) / 2, thr = mr * (1 - 2 * f);   /* the terminator, the lit fraction f */
            st->w = st->h = S; st->ox = st->oy = mr; st->day_add = 1;
            st->mode = moon_m[p]; st->mat = moon_t[p]; st->lt = moon_l[p];
            for (y = 0; y < S; y++)
                for (x = 0; x < S; x++) {
                    int dx = x - mr, dy = y - mr, k = y * S + x;
                    int disc = dx * dx + dy * dy <= mr * mr;
                    moon_m[p][k] = (uint8_t)(!disc ? 0 : (sgn * dx > thr ? 1 : 0));
                    moon_t[p][k] = 14; moon_l[p][k] = 2;
                }
        }
    }
    skystamps_made = 1;
}
static void stamp_draw(uint8_t sky[SH][SW], const skystamp_t *st, int cx, int cy, int day) {
    int i, j;
    for (j = 0; j < st->h; j++)
        for (i = 0; i < st->w; i++) {
            int k = j * st->w + i, x = cx - st->ox + i, y = cy - st->oy + j;
            int add;
            if (!st->mode[k] || x < 0 || x >= SW || y < 0 || y >= SH || !sky[y][x]) continue;
            add = st->mode[k] == 2 || (st->mode[k] == 1 && st->day_add && day);
            if (add) { if (fb_m[y][x] == SKY && fb_l[y][x] < 3) fb_l[y][x]++; }
            else { fb_m[y][x] = st->mat[k]; fb_l[y][x] = st->lt[k]; }
        }
}
/* the sun's and the moon's screen positions, sent by the 65816 (ops 12 and 13; sky.c): when set they are drawn where they
 * say, and the projection above is not used for them */
static int scr_sun_on, scr_sun_hid, scr_sun_x, scr_sun_y;
static int scr_moon_on, scr_moon_hid, scr_moon_x, scr_moon_y, scr_moon_ph;
void sun_scr_set(int x, int y, int hidden) { scr_sun_x = x; scr_sun_y = y; scr_sun_hid = hidden; scr_sun_on = 1; }   /* op 12 */
void moon_scr_set(int x, int y, int phase, int hidden) { scr_moon_x = x; scr_moon_y = y; scr_moon_ph = phase & 7; scr_moon_hid = hidden; scr_moon_on = 1; }   /* op 13 */
static int stamp_path(void) { return (cmd_sun_on || scr_sun_on || scr_moon_on) && !opt_oldsky; }
static void stamp_bodies(uint8_t sky[SH][SW], double hour) {
    int sx, sy, day = day_k > 8, maz = cmd_moon_az, mel = cmd_moon_el, mon = cmd_moon_on;
    double mv[3];
    stamps_make();
    if (scr_sun_on) { if (!scr_sun_hid) stamp_draw(sky, &stamp_sun, scr_sun_x, scr_sun_y, day); }
    else if (cmd_sun_on && body_screen_tbl(sky_camv.yaw, sky_camv.pitch, cmd_sun_az, cmd_sun_el, &sx, &sy)) stamp_draw(sky, &stamp_sun, sx, sy, day);
    if (scr_moon_on) { if (!scr_moon_hid) stamp_draw(sky, &stamp_moon[scr_moon_ph], scr_moon_x, scr_moon_y, day); return; }
    if (!mon) {                                      /* no moon command: its orbit, as the geometry has it (moon_vec) */
        moon_vec(hour, mv);
        maz = (int)lrint(atan2(mv[0], mv[2]) * 1024.0 / (2 * M_PI)) & 1023;
        mel = (int)lrint(asin(mv[1]) * 1024.0 / (2 * M_PI));
        mon = 1;
    }
    if (mon && body_screen_tbl(sky_camv.yaw, sky_camv.pitch, maz, mel, &sx, &sy)) {
        int e = (maz - cmd_sun_az) & 1023;           /* the elongation: 0 new, 256 quarter, 512 full */
        stamp_draw(sky, &stamp_moon[((e + 64) >> 7) & 7], sx, sy, day);
    }
}
/* -projtest N: the table projection against sky_project, for N random directions that land on the screen (within 200 x
 * 150 px of its middle); the first few mismatches are printed */
static void projtest(int n) {
    int i, both = 0, shown = 0;
    double maxe = 0, sum = 0;
    srand(1);
    for (i = 0; i < n; i++) {
        int yaw = rand() & 1023, pitch = rand() % 512 - 128, az = rand() & 1023, el = rand() % 400 - 100;
        double w[3], sxd = 0, syd = 0, e;
        int sxi = 0, syi = 0, vd, vt;
        sky_camv.yaw = yaw; sky_camv.pitch = pitch;
        w[0] = cos(el * 2 * M_PI / 1024) * sin(az * 2 * M_PI / 1024);
        w[1] = sin(el * 2 * M_PI / 1024);
        w[2] = cos(el * 2 * M_PI / 1024) * cos(az * 2 * M_PI / 1024);
        vd = sky_project(w, &sxd, &syd);
        if (!vd || fabs(sxd - 120) > 200 || fabs(syd - 96) > 150) continue;
        vt = body_screen_tbl(yaw, pitch, az, el, &sxi, &syi);
        if (!vt) continue;
        both++;
        e = hypot(sxd - sxi, syd - syi);
        if (e > maxe) maxe = e;
        sum += e;
        if (e > 2 && shown < 6) { shown++; printf("  yaw %d pitch %d az %d el %d: sky_project (%.1f, %.1f), table (%d, %d)\n", yaw, pitch, az, el, sxd, syd, sxi, syi); }
    }
    printf("projection: %d of %d on-screen directions; max error %.2f px, mean %.3f px\n", both, n, maxe, both ? sum / both : 0.0);
}

static void sky_bodies(uint8_t sky[SH][SW]) {
    double hour = cam_hour(sky_camv.x), sv[3], px, py;
    double mpx = 0, mpy = 0, mtx = 0, mty = 0, mc = 0, ms = 0;
    int i, x, y, sun_up, moon_bg2 = 0, glow = opt_merge || opt_bg2 ? B2_GLOW : SUN_GLOW;
    double sunr = opt_merge ? 7.0 : SUN_R;
    stars_scatter();
    /* the stars, as the daylight goes: the brightest first. Snow and the light layer (-nomerge: the
       sun's colour, white at night) */
    for (i = 0; i < nstar && !(opt_split && opt_bg2sky); i++) {   /* (-bg2sky: BG2's field instead) */
        int lv = star_lv[i] - (day_k > 32 ? (day_k - 32) / 21 : 0);
        if (lv <= 0) continue;
        star_dir(i, sv);
        if (sv[1] <= BODY_LOW || !sky_project(sv, &px, &py)) continue;   /* (to BODY_LOW, as the sun and moon: the visible sky reaches below the true horizon where the world falls away; the land hides the rest. John, 2026-11-09) */
        x = (int)floor(px); y = (int)floor(py);
        if (x < 0 || x >= SW || y < 0 || y >= SH || !sky[y][x]) continue;
        fb_m[y][x] = (uint8_t)(opt_merge ? 14 : SUNC); fb_l[y][x] = (uint8_t)(lv > 3 ? 3 : lv);
    }
    if (stamp_path()) { stamp_bodies(sky, hour); return; }   /* the 65816's sun and moon, as stamps */
    /* the moon: BG2's band when any of its disc is in the sky's pixels, else (or -nobg2) BG1's */
    moon_r = opt_bg2 || opt_merge ? B2_MOONR : MOON_R;   /* (BG1's moon, with its maria, at BG2's size) */
    if (opt_bg2 && moon_view(hour, &mpx, &mpy, &mtx, &mty, &mc, &ms) && b2_onscreen(mpx, mpy) && sky_count(sky, mpx, mpy, B2_MOONR) > 0) moon_bg2 = 1;
    if (!moon_bg2) moon_draw(sky, hour);
    /* the sun and its glow, BG1's: with the merge a fixed hot colour (lava's), drawn as it is; else
       the setting disc in view holds its deepest orange down to the hills (the warmth curve peaks 6
       degrees up and whitens below it, for the stars, which share the colour then) */
    sun_vec(hour, sv);
    sun_up = sv[1] > BODY_LOW && sky_project(sv, &px, &py) && sky_count(sky, px, py, sunr) > 0;
    if (!opt_merge && sun_up && sv[1] < 0.1) sun_colour(256);
    if (getenv("SKYDBG")) {
        double mv[3], mx = -1, my = -1, sx = -1, sy2 = -1;
        int sp = sky_project(sv, &sx, &sy2), mp;
        sky_dir(hour - moon_el(), opt_tilt * cos(moon_el() * 2 * M_PI / 1024), mv);
        mp = sky_project(mv, &mx, &my);
        fprintf(stderr, "sky: sun dir (%.2f, %.2f, %.2f) yaw to face it %d, on screen %d (%.0f, %.0f); moon up %.2f on screen %d (%.0f, %.0f); daylight %d\n",
                sv[0], sv[1], sv[2], (int)lrint(atan2(sv[0], sv[2]) * 512 / M_PI) & 1023, sp, sx, sy2, mv[1], mp, mx, my, day_k);
        fprintf(stderr, "moonaim %d %d\n", (int)lrint(atan2(mv[0], mv[2]) * 512 / M_PI) & 1023, (int)lrint(-asin(mv[1]) * 512 / M_PI));
    }
    if (sv[1] > BODY_LOW && sky_project(sv, &px, &py))
        for (y = (int)py - glow; y <= (int)py + glow; y++)
            for (x = (int)px - glow; x <= (int)px + glow; x++) {
                double d2 = (x - px) * (x - px) + (y - py) * (y - py);
                if (x < 0 || x >= SW || y < 0 || y >= SH || !sky[y][x] || d2 > glow * glow) continue;
                if (d2 <= sunr * sunr) { fb_m[y][x] = (uint8_t)SUNC; fb_l[y][x] = (uint8_t)(opt_merge ? 0 : 3); }
                else if (fb_m[y][x] == SKY && fb_l[y][x] < 3) fb_l[y][x]++;
            }
    (void)sun_up;
    if (moon_bg2) b2_draw(sky, mpx, mpy, mtx, mc, ms);
}

/* the sky's shade by elevation, not screen row: each row's ray (the centre column's; there is no roll)
 * through the camera's pitch, its elevation's tangent put back on the row a level camera would see it
 * on, so a level camera keeps the old picture exactly (29 degrees up the darkest, 8 down the
 * horizon's), and looking up shows the dark zenith, not the horizon's band. -skyrows: by row. */
static int opt_skyrows = 0;
/* -skyhorizon (John, 2026-11-09: "the horizon should stay flush with the current curvature of the globe, no matter
   the camera height or orientation up or down"): the sky's light by elevation above the visible sea horizon, not
   above eye level. The horizon's dip from the camera's height h over the sea: the least grazing angle,
   min over d of (h + drop(d)) / d, drop the renderer's own (curve_drop: the curve, and the fall past FALL_R0).
   Elevation e reads as e + dip - 7.7 degrees (the old fixed place of the brightest light, 23 rows below the
   centre), so at the old height the sky is as it was, and higher up the horizon sinks and more of the
   gradient opens above it. On the core: a small table of the dip by height (the curve is fixed per world) */
static int opt_skyhz = 0;
static double sky_dip = 0;                               /* this frame's horizon dip, tan, less the old 23/170 */
static void sky_dip_set(const camera *c) {
    double h = (c->y - (double)SEA * HS) / 256.0, best = 1e9;
    int d;
    sky_dip = 0;
    if (!opt_skyhz) return;
    if (h < 0.01) h = 0.01;
    for (d = 1; d <= 2048; d++) {
        double d2 = (double)d * d, drop = d2 * opt_curv / 65536.0, q;
        if (d > FALL_R0) drop += (d2 - (double)FALL_R0 * FALL_R0) * opt_fall / 65536.0;
        q = (h + drop) / d;
        if (q < best) best = q;
    }
    sky_dip = best;                                      /* (tan of the dip) */
}
/* -skycurve (John, 2026-11-09: "warp the dithered sky gradient around the curvature"): the light by each pixel's own
   ray, not the centre column's: a line of one elevation (the sea's horizon is one) is a curve on the screen once
   the camera tilts, so the bands bend with the horizon. Elevation = atan2(up, |level part|), the level part with
   the ray's sideways component. On the core: per row a quadratic in x is close (the bend is ~ x^2 sin(pitch)) */
static int opt_skycurve = 0;
static int sky_shade_xy(int x, int y);
static int sky_shade(int y) {
    double sp, cp, t, w1, z1, y0;
    if (opt_skyhz && sky_cam_ok) {                       /* -skyhorizon: the row's elevation above the horizon, shifted */
        double el, a;
        sp = sinq(sky_camv.pitch, cam_pf) / 16384.0; cp = sinq(sky_camv.pitch + 256, cam_pf) / 16384.0;
        t = (96 - y) / (double)opt_focal;
        w1 = t * cp - sp; z1 = t * sp + cp;
        el = atan2(w1, z1);                              /* the row's elevation (the centre column's ray) */
        a = el + atan(sky_dip) - atan(23.0 / opt_focal);
        if (a > 1.5) return 0;
        y0 = 96 - opt_focal * tan(a);
        if (y0 < 0) return 0;
        if (y0 > 119) return 47;
        return (int)floor(y0 * 48 / 120 + 1e-6);
    }
    if (opt_skyrows || !sky_cam_ok || (sky_camv.pitch == 0 && !cam_pf)) return y * 48 / 120;
    sp = sinq(sky_camv.pitch, cam_pf) / 16384.0; cp = sinq(sky_camv.pitch + 256, cam_pf) / 16384.0;
    t = (96 - y) / (double)opt_focal;
    w1 = t * cp - sp; z1 = t * sp + cp;                  /* the ray's up and level parts (sky_project inverted) */
    if (z1 <= 1e-6) return w1 > 0 ? 0 : 47;              /* past straight up or down */
    y0 = 96 - opt_focal * (w1 / z1);
    if (y0 < 0) return 0;
    if (y0 > 119) return 47;
    return (int)floor(y0 * 48 / 120 + 1e-6);
}
static int sky_shade_xy(int x, int y) {               /* -skycurve: the pixel's own ray (else the row's) */
    double sp, cp, t, u, w1, z1, el, a, y0;
    if (!opt_skycurve || !sky_cam_ok) return sky_shade(y);
    sp = sinq(sky_camv.pitch, cam_pf) / 16384.0; cp = sinq(sky_camv.pitch + 256, cam_pf) / 16384.0;
    t = (96 - y) / (double)opt_focal; u = (x + 0.5 - 120) / (double)opt_focal;
    w1 = t * cp - sp; z1 = t * sp + cp;
    el = atan2(w1, sqrt(z1 * z1 + u * u));
    a = el + (opt_skyhz ? atan(sky_dip) - atan(23.0 / opt_focal) : 0);
    if (a > 1.5) return 0;
    y0 = 96 - opt_focal * tan(a);
    if (y0 < 0) return 0;
    if (y0 > 119) return 47;
    return (int)floor(y0 * 48 / 120 + 1e-6);
}
/* -skytab: the curved sky as the core can have it. The pixel's own ray (sky_shade_xy) is an arctangent and a
   tangent a pixel. The shade grows down the screen and away from the middle column, so: a table of the middle
   column's shade by row (320 rows: past the screen's foot too), and a table of how many rows further down a
   column's shade stands (by its distance from the middle, 120), taken at the row where the middle's shade is
   24 (the sky's middle). A pixel's shade: sky_row[y + sky_off[its column's distance]]. Two tables a frame, 440 B,
   one add a pixel */
static uint8_t sky_row[320], sky_off[120];
static int sky_shade_uy(double u, double y) {            /* (sky_shade_xy's, a ray u across at row y) */
    double sp, cp, t, w1, z1, el, a, y0;
    if (!sky_cam_ok) return sky_shade((int)y);
    sp = sinq(sky_camv.pitch, cam_pf) / 16384.0; cp = sinq(sky_camv.pitch + 256, cam_pf) / 16384.0;
    t = (96 - y) / (double)opt_focal;
    w1 = t * cp - sp; z1 = t * sp + cp;
    el = atan2(w1, sqrt(z1 * z1 + u * u));
    a = el + (opt_skyhz ? atan(sky_dip) - atan(23.0 / opt_focal) : 0);
    if (a > 1.5) return 0;
    y0 = 96 - opt_focal * tan(a);
    if (y0 < 0) return 0;
    if (y0 > 119) return 47;
    return (int)floor(y0 * 48 / 120 + 1e-6);
}
static void skytab_make(void) {
    int r, i, yr = 96, d;
    for (r = 0; r < 320; r++) sky_row[r] = (uint8_t)sky_shade_uy(0.5 / opt_focal, r);
    for (r = 0; r < 192; r++) if (sky_row[r] >= 24) { yr = r; break; }
    for (i = 0; i < 120; i++) {
        int want = sky_shade_uy((i + 0.5) / opt_focal, yr);
        for (d = 0; d < 127 && sky_row[yr + d] < want; d++) ;
        sky_off[i] = (uint8_t)d;
    }
}
static int skytab(int x, int y) { return sky_row[y + sky_off[x < 120 ? 119 - x : x - 120]]; }
static void sky_fill(void) {
    static uint8_t sky[SH][SW];
    int x, y;
    memset(fb_b, 0, sizeof fb_b); b2_body = -1;
    for (y = 0; y < SH; y++) {
        int s = sky_shade(y);
        for (x = 0; x < SW; x++) {
            sky[y][x] = !fb_m[y][x] && !fb_o[y][x];
            if (sky[y][x]) { fb_m[y][x] = SKY; fb_l[y][x] = (uint8_t)level_of(s > 47 ? 47 : s, x, y); fb_s[y][x] = (uint8_t)(s > 47 ? 47 : s); }
        }
    }
    if (opt_sky && sky_cam_ok) sky_bodies(sky);
    for (y = 0; y < SH; y++)                             /* (-fam) the bodies set levels, not light */
        for (x = 0; x < SW; x++) {
            if (sky[y][x] && fb_m[y][x] != SKY) fb_s[y][x] = 255;
            fb_body[y][x] = (uint8_t)(sky[y][x] && fb_m[y][x] != SKY);   /* (-skyscreen: behind the sky) */
        }
}

/* ---- -fam: the colour families (docs/3d-core.md, "The palette: 8 colour families x 8 shades") ----
 * BG1's 16 colours are 8 families x 2 bases: family f, shade v (0-7) is BG1 index 2 f + (v >> 2) and BG3
 * index 3 - (v & 3), the light layer SUBTRACTED (CGADSUB bit 7): BG3 index 0 is transparent, so its
 * shade is COLDATA's, the brightest (subtract nothing by day). Family 0 (gray) holds index 0, the
 * backdrop (colour math on it: CGADSUB bit 5; the masked side columns then need the colour window's clip
 * to black). The material table maps a material to a family and a shade range, the light (0-48) picking
 * the shade along it, dithered 2 x 2 in quarters (water and the near ring's fine ground 4 x 4). The time
 * of day leaves the 16 bases alone: the 4 shades take a tint (3 CGRAM words and COLDATA) and the
 * darkness is the master brightness (INIDISP); the sky's family is chosen by the frame. COLDATA and the
 * brightness ride in the record's CGRAM, words 126 and 127 (palette 7, unused), for the player. */
enum { FA_GRAY, FA_RED, FA_ORANGE, FA_YELLOW, FA_GREEN, FA_BLUE, FA_VIOLET, FA_TEAL };
/* dark base, light base a family: the darks fitted (palfit, subtract), the lights saturated (John, 2026-11-09:
   the fit's pastel tops made the day shimmer white); gray's raised from the fit (10,11,11 / 25,23,24) */
static const uint8_t FAM_BASE[16][3] = {
    { 16, 16, 17 }, { 31, 31, 31 },                      /* gray: the dark one is the backdrop, the light one white (snow, sails) */
    { 17, 6, 8 }, { 31, 13, 12 },                        /* red */
    { 17, 7, 0 }, { 31, 17, 5 },                         /* orange (its dark end the browns) */
    { 13, 11, 0 }, { 29, 25, 6 },                        /* yellow */
    { 8, 12, 0 }, { 15, 26, 6 },                         /* green */
    { 6, 10, 16 }, { 12, 19, 31 },                       /* blue */
    { 11, 9, 17 }, { 24, 14, 31 },                       /* violet */
    { 0, 12, 11 }, { 5, 24, 22 },                        /* teal */
};
static const uint8_t GRAYSTONE[3] = { 20, 19, 19 };     /* -graymtn's stone (a touch warm: the shades take blue-green off) */
static const uint8_t FAM_OFF[4][3] = { { 0, 0, 0 }, { 4, 3, 3 }, { 8, 6, 6 }, { 12, 9, 10 } };   /* BG3 index j subtracts */
typedef struct { uint8_t fam, lo, hi; } fam_mat;
static fam_mat FAM_MAT[16] = {                           /* the material table ("natural", water blue: John) */
    { FA_GRAY, 0, 0 },
    { FA_BLUE, 2, 2 },     /* 1 deep water: one shade, no light (John: no shimmer); a model's shadow a shade down */
    { FA_BLUE, 4, 4 },     /* 2 shallow water */
    { FA_YELLOW, 2, 7 },   /* 3 sand */
    { FA_GREEN, 2, 7 },    /* 4 light grass */
    { FA_GREEN, 1, 6 },    /* 5 grass */
    { FA_GREEN, 0, 5 },    /* 6 dark grass */
    { FA_TEAL, 0, 4 },     /* 7 forest */
    { FA_GREEN, 0, 3 },    /* 8 dark forest (and dark rock, merged) */
    { FA_ORANGE, 1, 5 },   /* 9 dirt */
    { FA_GRAY, 1, 5 },     /* 10 rock */
    { FA_ORANGE, 7, 7 },   /* 11 the sun, lava's glow: lit by nothing */
    { FA_GRAY, 3, 7 },     /* 12 snow (and the clouds) */
    { FA_RED, 2, 2 },      /* 13 lava's crust: lit by nothing */
    { FA_GRAY, 7, 7 },     /* 14 the stars, the moon */
    { FA_BLUE, 2, 6 },     /* 15 the sky (its family by the frame: fam_palette) */
};
static uint8_t FAM_CG1[16][3], FAM_CG3[4][3];            /* this frame's: BG1's 16, the 4 shades (0: COLDATA) */
static int fam_bright = 15, fam_sky = FA_BLUE, fam_skyhi = 6;
static uint8_t fam_skyA[49], fam_skyB[49], fam_skyT[49];
/* The land at dusk (John, 2026-11-09: it kept its day greens while the sky went to sunset): while the sunset's
   warmth lasts (sun_warm, set_palette's w: it peaks with the sun just over the horizon and is 0 by full day and
   full night), each lit material's colour moves from its family colour toward the old palette's (PAL1 + ADD3,
   which dims and warms the land), by the warmth, and is made of the two family colours nearest it, dithered
   4 x 4 as the sky. Day and night are the families' own; water keeps its calm shades */
static uint8_t fam_dA[16][49], fam_dB[16][49], fam_dT[16][49], fam_dok[16][49];
static double fam_O[64][3];   /* the sky by its light: two family colours (f x 8 + v), the mix in 16ths */
/* -split's colours (BG1 index = slot) and which slot a material takes on the terrain, on an object; a
   material's shade bias in half shades (light and dark grass one colour, apart by their shade) */
static const uint8_t SPLIT_CG[16][3] = {
    { 12, 19, 31 },                                      /* 0 the sky (the backdrop) */
    { 5, 11, 24 }, { 9, 18, 29 }, { 29, 26, 13 }, { 14, 26, 7 }, { 5, 17, 8 }, { 21, 17, 12 }, { 31, 31, 31 },   /* terrain: deep, shallow, sand, grass, dark green, rock/dirt, snow */
    { 8, 14, 28 }, { 28, 24, 16 }, { 12, 24, 8 }, { 22, 13, 6 }, { 31, 24, 8 }, { 31, 31, 31 }, { 28, 9, 6 },   /* objects: blue, cream, green, wood, lantern, white, red */
    { 31, 30, 24 },                                      /* 15 the sun, the moon, the stars */
};
/* (11, dark rock: -split keeps it apart from 8, the forests' dark green, which the merge had folded it
   into: the steep high slopes among the snow came out green; John, 2026-11-09. Rock's slot, darker) */
static const uint8_t SPLIT_T[16] = { 0, 1, 2, 3, 4, 4, 4, 5, 5, 6, 6, 6, 7, 6, 15, 0 };
static const uint8_t SPLIT_O[16] = { 8, 8, 8, 9, 10, 10, 10, 10, 10, 11, 9, 12, 13, 14, 14, 8 };
static const int8_t SPLIT_BIAS[16] = { 0, 0, 0, 0, 1, 0, -1, 0, -1, 0, 1, -2, 0, -2, 0, 0 };
static const uint8_t SPLIT_G[4] = { 0, 4, 8, 12 };      /* the modifiers by day: BG3 index j subtracts this gray (0: COLDATA) */
static void fam_palette(void) {
    static const uint8_t GRASS_DAY[3] = { 12, 19, 6 }, SKY_DAY[3] = { 8, 14, 26 };
    double tint[3], tmax = 0, g = 0, gd = 0, sk = 0, skd = 0;
    int k, j;
    if (opt_split) {                                     /* night: every modifier 14 grayer, by the daylight; or (SPLITB=1) */
        int nn = (256 - day_k) * 14 / 256, br = getenv("SPLITB") && atoi(getenv("SPLITB"));   /* the brightness instead */
        memcpy(FAM_CG1, SPLIT_CG, sizeof FAM_CG1);
        for (j = 0; j < 4; j++) for (k = 0; k < 3; k++) FAM_CG3[j][k] = (uint8_t)clamp31(SPLIT_G[j] + (br ? 0 : nn));
        fam_bright = br ? 4 + (day_k * 11 + 128) / 256 : 15;
        return;
    }
    memcpy(FAM_CG1, FAM_BASE, sizeof FAM_CG1);
    for (k = 0; k < 3; k++) {                            /* the hue of the day's light, from the grass's colour now */
        /* (set_palette's grass before its rounding to 5 bits: from the rounded one the ratios wobbled as one
           channel ticked before another, and COLDATA's blue went 3, 4, 3, 6, 5, 8, 5 through a sunset: the
           sun, drawn less COLDATA alone, flickered; John, 2026-11-09) */
        double day = PAL1_DAY[4][k], night = PAL1_DAY[4][k] * 85 / 256.0 + (k == 2), gc;
        gc = (night * (256 - day_k) + day * day_k) / 256 + (k == 0 ? sun_warm * 3 / 256.0 : k == 2 ? -sun_warm * 2 / 256.0 : 0);
        gc = gc < 0 ? 0 : gc > 31 ? 31 : gc;
        tint[k] = gc / GRASS_DAY[k];
        if (tint[k] > tmax) tmax = tint[k];
        g += gc; gd += GRASS_DAY[k]; sk += PAL1[SKY][k]; skd += SKY_DAY[k];
    }
    for (k = 0; k < 3; k++) {
        int wash = (int)lrint((1 - tint[k] / (tmax > 0 ? tmax : 1)) * 10);   /* subtract more of what the light lacks */
        for (j = 0; j < 4; j++) FAM_CG3[j][k] = (uint8_t)clamp31(FAM_OFF[j][k] + wash);
        if (getenv("NOCOLDATA")) FAM_CG3[0][k] = 0;     /* (NOCOLDATA=1: COLDATA held at 0, the brightest shade and the sun by the brightness alone; John, 2026-11-09) */
    }
    /* (tried 2026-11-09: the wash x 16, the brightness by (g / gd)^0.8 and everything's dusk on that measure:
       the water went black at sunset and the sky's pairs went tan; back to these) */
    fam_bright = (int)lrint(16 * sqrt(g / gd)) - 1;
    fam_bright = fam_bright < 5 ? 5 : fam_bright > 15 ? 15 : fam_bright;
    {   /* the sky's family by the model's sky colour; at night its shades go low */
        int r = PAL1[SKY][0], b = PAL1[SKY][2], gg = PAL1[SKY][1];
        double lum = sk / skd;
        fam_sky = b * 10 >= r * 12 ? FA_BLUE : b * 10 >= r * 8 ? FA_VIOLET : r * 2 > gg * 3 ? FA_RED : FA_ORANGE;
        if (cmd_sky_set && abs(r - gg) <= 2 && abs(gg - b) <= 2 && abs(r - b) <= 2) fam_sky = FA_GRAY;   /* a gray sky from the 65816 */
        fam_skyhi = FAM_MAT[SKY].lo + (int)lrint((FAM_MAT[SKY].hi - FAM_MAT[SKY].lo) * pow(lum > 1 ? 1 : lum, 1.5));   /* (^1.5: day's top, night's low: John) */
    }
    {   /* The sky by colour, not by family (John, 2026-11-09: the dusk jumped blue -> purple -> deep red, "bright
           off colours"): for each light the sky takes (0-48), the colour the old palette shows there (the model's
           day/night sky, PAL1 + ADD3, which fades smoothly), made of the two of the 64 family colours (as they come
           out: BG1 - BG3, then the brightness) whose dither comes nearest, the mix in 16ths of a 4 x 4. Close pairs
           are preferred (the dither's own contrast costs). The core's background takes this per row: two entries
           and a mix */
        int si, i, jj, kk;
        double (*O)[3] = fam_O, skyk = opt_skyld ? (getenv("SKYK") ? atof(getenv("SKYK")) : 4.0) : 1.0;
        memset(fam_dok, 0, sizeof fam_dok);
        if (opt_skybg2) {                                /* (the slots as -skybg2 has them, before the pairs) */
            static const uint8_t STONE0[3] = { 21, 17, 12 };
            memcpy(FAM_CG1[2], opt_splitmtn ? STONE0 : FAM_BASE[0], 3);
            memset(FAM_CG1[0], 0, 3);
        }
        if (opt_graymtn) memcpy(FAM_CG1[2 * FA_VIOLET], GRAYSTONE, 3);   /* -graymtn: violet's dark a gray stone */
        for (i = 0; i < 64; i++) {
            int f = i >> 3, v = i & 7;
            for (kk = 0; kk < 3; kk++) {
                int o = FAM_CG1[2 * f + (v >> 2)][kk] - FAM_CG3[3 - (v & 3)][kk];
                O[i][kk] = (o < 0 ? 0 : o) * (fam_bright + 1) / 16;
            }
        }
        for (si = 0; si <= 48; si++) {
            double T[3], best = 1e18, l = si / 16.0;
            static const double WT[3] = { 3, 4, 2 };
            int l0 = (int)l;
            for (kk = 0; kk < 3; kk++) {
                double a = l0 >= 3 ? ADD3[3][kk] : ADD3[l0][kk] + (ADD3[l0 + 1][kk] - ADD3[l0][kk]) * (l - l0);
                T[kk] = fmin(31, PAL1[SKY][kk] + a);
            }
            for (i = 0; i < 64; i++)
                for (jj = i; jj < 64; jj++) {
                    double d2 = 0, dt = 0, t, e = 0, sp = 0;
                    if (opt_skybg2 && (((i >> 3) < 2 && (i & 7) < 4) || ((jj >> 3) < 2 && (jj & 7) < 4))) continue;   /* (gray's, red's darks: moved) */
                    if (opt_graymtn && (((i >> 3) == FA_VIOLET && (i & 7) < 4) || ((jj >> 3) == FA_VIOLET && (jj & 7) < 4))) continue;
                    for (kk = 0; kk < 3; kk++) { double u = O[jj][kk] - O[i][kk]; d2 += WT[kk] * u * u; dt += WT[kk] * u * (T[kk] - O[i][kk]); }
                    t = d2 > 0 ? dt / d2 : 0;
                    t = t < 0 ? 0 : t > 1 ? 1 : t;
                    t = floor(t * 16 + 0.5) / 16;
                    for (kk = 0; kk < 3; kk++) { double q = O[i][kk] + t * (O[jj][kk] - O[i][kk]) - T[kk]; e += WT[kk] * q * q; }
                    sp = d2 * t * (1 - t) * 0.5 * skyk;  /* the dither's contrast (-skyld: weighted SKYK) */
                    if (e + sp < best) { best = e + sp; fam_skyA[si] = (uint8_t)i; fam_skyB[si] = (uint8_t)jj; fam_skyT[si] = (uint8_t)lrint(t * 16); }
                }
        }
        if (opt_skyscreen) {                             /* -skyscreen: the horizon colour, and each light's share of it */
            double Z[3], Hc[3], best = 1e18;
            static const double WT[3] = { 3, 4, 2 };
            for (kk = 0; kk < 3; kk++) { Z[kk] = fmin(31, PAL1[SKY][kk] + ADD3[0][kk]); Hc[kk] = fmin(31, PAL1[SKY][kk] + ADD3[3][kk]); }
            for (i = 0; i < 64; i++) {
                double e = 0;
                if (((i >> 3) < 2 && (i & 7) < 4)) continue;   /* (gray's, red's darks: moved; gray's 0-3 index 0) */
                for (kk = 0; kk < 3; kk++) e += WT[kk] * (O[i][kk] - Hc[kk]) * (O[i][kk] - Hc[kk]);
                if (e < best) { best = e; fam_scrB = (uint8_t)i; }
            }
            for (si = 0; si <= 48; si++) {
                double l = si / 16.0, T[3], d2 = 0, dt = 0, t;
                int l0 = (int)l;
                for (kk = 0; kk < 3; kk++) {
                    double a = l0 >= 3 ? ADD3[3][kk] : ADD3[l0][kk] + (ADD3[l0 + 1][kk] - ADD3[l0][kk]) * (l - l0);
                    double u = O[fam_scrB][kk] - Z[kk];
                    T[kk] = fmin(31, PAL1[SKY][kk] + a);
                    d2 += WT[kk] * u * u; dt += WT[kk] * u * (T[kk] - Z[kk]);
                }
                t = d2 > 0 ? dt / d2 : 0;
                t = t < 0 ? 0 : t > 1 ? 1 : t;
                fam_scrT[si] = (uint8_t)lrint(t * 16);
            }
            for (kk = 0; kk < 3; kk++)                   /* the backdrop: the zenith, through the brightness and less COLDATA */
                fam_scrA[kk] = (uint8_t)clamp31((int)lrint(Z[kk] * 16 / (fam_bright + 1) + FAM_CG3[0][kk]));
        }
        if (opt_skybg2) {                                /* -skybg2: gray's dark base in red's dark slot, the backdrop black */
            static const uint8_t STONE[3] = { 21, 17, 12 };
            memcpy(FAM_CG1[2], opt_splitmtn ? STONE : FAM_BASE[0], 3);
            memset(FAM_CG1[0], 0, 3);
            if (opt_skyscreen) memcpy(FAM_CG1[0], fam_scrA, 3);
        }
        if (opt_graymtn) memcpy(FAM_CG1[2 * FA_VIOLET], GRAYSTONE, 3);
        if (opt_skydith) {                               /* -skydith: the backdrop the horizon; each light's place along the shades */
            double C[4][3];
            static const double WT[3] = { 3, 4, 2 };
            int j, b0[3], dr, dg, db, bestbd[3];
            double bestall = 1e18;
            for (kk = 0; kk < 3; kk++)
                b0[kk] = clamp31((int)lrint(fmin(31, PAL1[SKY][kk] + ADD3[3][kk]) * 16 / (fam_bright + 1) + FAM_CG3[0][kk]));
            memcpy(bestbd, b0, sizeof bestbd);
            for (dr = -3; dr <= 3; dr++)                 /* the backdrop: near the horizon's, the one whose shades fit the old sky best */
                for (dg = -3; dg <= 3; dg++)              /*   over the lights a view shows (8-47) */
                    for (db = -3; db <= 3; db++) {
                        int bd[3] = { b0[0] + dr, b0[1] + dg, b0[2] + db }, sj;
                        double tot = 0;
                        if (bd[0] < 0 || bd[0] > 31 || bd[1] < 0 || bd[1] > 31 || bd[2] < 0 || bd[2] > 31) continue;
                        for (j = 0; j < 4; j++)
                            for (kk = 0; kk < 3; kk++) { double o = bd[kk] - FAM_CG3[j][kk]; C[j][kk] = (o < 0 ? 0 : o) * (fam_bright + 1) / 16; }
                        for (sj = 8; sj <= 47 && tot < bestall; sj += 3) {
                            double l = sj / 16.0, T[3], be = 1e18;
                            int l0 = (int)l, jj2;
                            for (kk = 0; kk < 3; kk++) {
                                double aa = l0 >= 3 ? ADD3[3][kk] : ADD3[l0][kk] + (ADD3[l0 + 1][kk] - ADD3[l0][kk]) * (l - l0);
                                T[kk] = fmin(31, PAL1[SKY][kk] + aa);
                            }
                            for (jj2 = 0; jj2 < 3; jj2++) {
                                double d2 = 0, dt = 0, t, e = 0;
                                for (kk = 0; kk < 3; kk++) { double u = C[jj2 + 1][kk] - C[jj2][kk]; d2 += WT[kk] * u * u; dt += WT[kk] * u * (T[kk] - C[jj2][kk]); }
                                t = d2 > 0 ? dt / d2 : 0;
                                t = t < 0 ? 0 : t > 1 ? 1 : t;
                                for (kk = 0; kk < 3; kk++) { double q = C[jj2][kk] + t * (C[jj2 + 1][kk] - C[jj2][kk]) - T[kk]; e += WT[kk] * q * q; }
                                if (e < be) be = e;
                            }
                            tot += be;
                        }
                        if (tot < bestall) { bestall = tot; memcpy(bestbd, bd, sizeof bestbd); }
                    }
            for (kk = 0; kk < 3; kk++) FAM_CG1[0][kk] = (uint8_t)bestbd[kk];
            for (j = 0; j < 4; j++)
                for (kk = 0; kk < 3; kk++) {
                    double o = FAM_CG1[0][kk] - FAM_CG3[j][kk];
                    C[j][kk] = (o < 0 ? 0 : o) * (fam_bright + 1) / 16;
                }
            for (si = 0; si <= 48; si++) {
                double l = si / 16.0, T[3], best = 1e18, bu = 0;
                int l0 = (int)l;
                for (kk = 0; kk < 3; kk++) {
                    double a = l0 >= 3 ? ADD3[3][kk] : ADD3[l0][kk] + (ADD3[l0 + 1][kk] - ADD3[l0][kk]) * (l - l0);
                    T[kk] = fmin(31, PAL1[SKY][kk] + a);
                }
                for (j = 0; j < 3; j++) {                /* the segment j..j+1 nearest the old colour */
                    double d2 = 0, dt = 0, t, e = 0;
                    for (kk = 0; kk < 3; kk++) { double u = C[j + 1][kk] - C[j][kk]; d2 += WT[kk] * u * u; dt += WT[kk] * u * (T[kk] - C[j][kk]); }
                    t = d2 > 0 ? dt / d2 : 0;
                    t = t < 0 ? 0 : t > 1 ? 1 : t;
                    for (kk = 0; kk < 3; kk++) { double q = C[j][kk] + t * (C[j + 1][kk] - C[j][kk]) - T[kk]; e += WT[kk] * q * q; }
                    if (e < best - 1e-9) { best = e; bu = j + t; }
                }
                fam_dithU[si] = (uint8_t)lrint(bu * 16);
            }
            for (si = 47; si >= 0; si--)                 /* (never lighter above than below: the light only rises toward the horizon) */
                if (fam_dithU[si] < fam_dithU[si + 1]) fam_dithU[si] = fam_dithU[si + 1];
        }
        else if (opt_sky3) {                             /* -sky3: the backdrop = the old sky at light 32 (the lower band); the upper's shade */
            double Tl[3], Tu[3], best = 1e18;
            int j;
            for (kk = 0; kk < 3; kk++) {
                Tl[kk] = fmin(31, PAL1[SKY][kk] + ADD3[2][kk]);
                Tu[kk] = fmin(31, PAL1[SKY][kk] + (ADD3[0][kk] * 3 + ADD3[1][kk]) / 4.0);
                FAM_CG1[0][kk] = (uint8_t)clamp31((int)lrint(Tl[kk] * 16 / (fam_bright + 1) + FAM_CG3[0][kk]));
            }
            for (j = 1; j < 4; j++) {
                double e = 0;
                for (kk = 0; kk < 3; kk++) {
                    double o = FAM_CG1[0][kk] - FAM_CG3[j][kk];
                    o = (o < 0 ? 0 : o) * (fam_bright + 1) / 16 - Tu[kk];
                    e += o * o;
                }
                if (e < best) { best = e; fam_sky3j = j; }
            }
        }
        else if (opt_skybd && !opt_skyline) {            /* -skybd: the backdrop out at the brightest band = the old horizon sky */
            for (kk = 0; kk < 3; kk++) {
                double t = fmin(31, PAL1[SKY][kk] + (opt_skyflat ? (ADD3[1][kk] + ADD3[2][kk]) / 2.0 : ADD3[3][kk])) * 16 / (fam_bright + 1) + FAM_CG3[0][kk];
                FAM_CG1[0][kk] = (uint8_t)clamp31((int)lrint(t));
            }
        }
        if (opt_skytiles) {                              /* -skytiles: the 15 bands' colours and BG2VOFS */
            int k, yy;
            double sum = 0;
            int nsum = 0;
            for (k = 1; k <= 15; k++) {
                double l = (8 * (k - 1) + 4) * 48.0 / 120 / 16, a;
                int l0 = (int)l;
                for (kk = 0; kk < 3; kk++) {
                    a = l0 >= 3 ? ADD3[3][kk] : ADD3[l0][kk] + (ADD3[l0 + 1][kk] - ADD3[l0][kk]) * (l - l0);
                    fam_b2col[k][kk] = (uint8_t)clamp31((int)lrint(fmin(31, PAL1[SKY][kk] + a) * 16 / (fam_bright + 1)));
                }
            }
            for (yy = 0; yy < 96; yy++) {               /* the level row each screen row sees (sky_shade's), the mean offset */
                double sp, cp, t, w1, z1;
                if (!sky_cam_ok || sky_camv.pitch == 0) { sum += 0; nsum++; continue; }
                sp = sinq(sky_camv.pitch, cam_pf) / 16384.0; cp = sinq(sky_camv.pitch + 256, cam_pf) / 16384.0;
                t = (96 - yy) / (double)opt_focal;
                w1 = t * cp - sp; z1 = t * sp + cp;
                if (z1 <= 1e-6) continue;
                sum += (96 - opt_focal * (w1 / z1)) - yy; nsum++;
            }
            fam_b2vofs = ((int)lrint(nsum ? sum / nsum : 0) + 64 - 17) & 255;   /* map row = line + VOFS, line = row + 17 */
            for (yy = 0; yy < SH; yy++) {
                int R = ((yy + 17 + fam_b2vofs) & 255) >> 3, bk = R - 7 < 1 ? 1 : R - 7 > 15 ? 15 : R - 7;
                memcpy(fam_bdline[yy], fam_b2col[bk], 3);
            }
        }
        else if (opt_skyline) {                          /* -skyline: the backdrop line by line */
            int yy;
            for (yy = 0; yy < SH; yy++) {
                double c[3];
                b2_skycol(yy, 0, c);
                for (kk = 0; kk < 3; kk++)
                    fam_bdline[yy][kk] = (uint8_t)clamp31((int)lrint(c[kk] * 16 / (fam_bright + 1) + (opt_skybg2 ? 0 : FAM_CG3[0][kk])));
            }
        }
        if (opt_solidsky) {                              /* -solid(sky): one colour, the nearest, never darker than the light below */
            double prev = -1;
            for (si = 0; si <= 48; si++) {
                double T[3], l = si / 16.0, e, lum, best;
                static const double WT[3] = { 3, 4, 2 };
                int l0 = (int)l, c = 0;
                best = 1e18;
                for (kk = 0; kk < 3; kk++) {
                    double a = l0 >= 3 ? ADD3[3][kk] : ADD3[l0][kk] + (ADD3[l0 + 1][kk] - ADD3[l0][kk]) * (l - l0);
                    T[kk] = fmin(31, PAL1[SKY][kk] + a);
                }
                for (i = 0; i < 64; i++) {
                    lum = 3 * O[i][0] + 4 * O[i][1] + 2 * O[i][2];
                    if (lum < prev) continue;
                    for (e = 0, kk = 0; kk < 3; kk++) e += WT[kk] * (O[i][kk] - T[kk]) * (O[i][kk] - T[kk]);
                    if (e < best) { best = e; c = i; }
                }
                if (best < 1e18) prev = 3 * O[c][0] + 4 * O[c][1] + 2 * O[c][2];
                else c = fam_skyA[si - 1];               /* (nothing as bright: the row above's) */
                fam_skyA[si] = fam_skyB[si] = (uint8_t)c; fam_skyT[si] = 0;
            }
        }
    }
}
/* -fam -flatground (John, 2026-11-09: no lighting on the terrain, variety instead, shadows still for
   objects): the flat land and a low wood's top take one shade a material, exact at the flat light (no
   dither), scaled down where a model's shadow takes the sun's part (and up by a lantern); 0: the ramp
   as before (water, rock and snow, which -flatground keeps dull-shaded, trees and objects). 13 is dry
   grass (-dry) unless there's a volcano */
static const uint8_t FAM_FLAT[16] = { 0, 0, 0, 6, 5, 4, 3, 3, 2, 3, 0, 0, 0, 4, 0, 0 };
static void fam_pair(const double *T, uint8_t *A, uint8_t *B, uint8_t *t16) {   /* the nearest dithered pair */
    static const double WT[3] = { 3, 4, 2 };
    double best = 1e18;
    int i, j, k;
    for (i = 0; i < 64; i++)
        for (j = i; j < 64; j++) {
            double d2 = 0, dt = 0, t, e = 0;
            for (k = 0; k < 3; k++) { double u = fam_O[j][k] - fam_O[i][k]; d2 += WT[k] * u * u; dt += WT[k] * u * (T[k] - fam_O[i][k]); }
            t = d2 > 0 ? dt / d2 : 0;
            t = t < 0 ? 0 : t > 1 ? 1 : t;
            t = floor(t * 16 + 0.5) / 16;
            for (k = 0; k < 3; k++) { double q = fam_O[i][k] + t * (fam_O[j][k] - fam_O[i][k]) - T[k]; e += WT[k] * q * q; }
            e += d2 * t * (1 - t) * 0.5;
            if (e < best) { best = e; *A = (uint8_t)i; *B = (uint8_t)j; *t16 = (uint8_t)lrint(t * 16); }
        }
}
/* ---- -bg2sky: the sky on BG2 (-split; John, 2026-11-09) ----
 * BG1 leaves the sky transparent (index 0) and BG2, under it and out of the colour math, shows it: one
 * colour a line (the old palette's sky by row, so the dusk fades as it did; on the SNES an HDMA channel
 * writes BG2's index 1 each line, $2121 twice and $2122 twice) and white stars from a few dotted tiles,
 * flipped, in a 32 x 8 strip (the tilemap's spare rows 24-31) that repeats every 64 lines and scrolls with
 * the view: a fixed field that fakes the sky's turning. BG3's gray never reaches it, so the stars stay
 * white at night. The place labels that had those rows are dropped for now. Here: the preview only (the
 * record and the clip don't carry BG2 yet). */
#define B2S_NT 6
static uint8_t b2s_tile[B2S_NT][8][8];                  /* 0 blank; 1-5 a dot or two, each its level 1-3 */
static uint8_t b2s_map[8][32];                          /* a tile | 0x40 h-flip | 0x80 v-flip */
static int b2s_made, b2s_hofs, b2s_vofs;
static double b2s_fade[4];                              /* a star level's share of white over the sky behind it (0..1; John, 2026-11-09: fade in and out with the sky, not pop) */
static uint8_t b2s_line[SH][3];                         /* this frame's colour a line (5-bit) */
static uint8_t b2s_ln3[3][SH][3];                       /* -skytv: each TV frame's table (the three the same without it) */
static void b2s_make(void) {
    int t, k, x, y;
    memset(b2s_tile, 0, sizeof b2s_tile);
    for (t = 1; t < B2S_NT; t++) {
        int nd = 1 + (int)(hash2(t, 91) & 1);
        for (k = 0; k < nd; k++) {
            uint32_t h = hash2(t * 17 + k, 53);
            int r = (int)((h >> 6) & 7);
            b2s_tile[t][(h >> 3) & 7][h & 7] = (uint8_t)(r < 1 ? 3 : r < 4 ? 2 : 1);
        }
    }
    for (y = 0; y < 8; y++)
        for (x = 0; x < 32; x++) {
            uint32_t h = hash2(y * 32 + x + 777, 61);
            t = (h & 31) < 26 ? 0 : 1 + (int)((h >> 5) % (B2S_NT - 1));
            b2s_map[y][x] = (uint8_t)(t | ((h >> 8) & 1 ? 0x40 : 0) | ((h >> 9) & 1 ? 0x80 : 0));
        }
    b2s_made = 1;
}
/* -skyhsv (John, 2026-11-09, a routine ChatGPT gave him): the sky a lerp from a top colour to a bottom one
   down the sky's rows, its hue then rotated by the time of day (the sunset turns the day's blue on through
   violet and magenta to salmon, more toward the horizon), its value lowered by night. Floating here, so the
   line dither does the rounding; on the cart a table a time step, made ahead in PSRAM. 0 (default): the
   old palette's sky by row */
static int opt_skyhsv = 0;
static void rgb_hsv(const double *c, double *h, double *s, double *v) {   /* 0..1 in; h in degrees */
    double mx = fmax(c[0], fmax(c[1], c[2])), mn = fmin(c[0], fmin(c[1], c[2])), d = mx - mn;
    *v = mx; *s = mx > 0 ? d / mx : 0;
    if (d <= 0) *h = 0;
    else if (mx == c[0]) *h = 60 * fmod((c[1] - c[2]) / d + 6, 6);
    else if (mx == c[1]) *h = 60 * ((c[2] - c[0]) / d + 2);
    else *h = 60 * ((c[0] - c[1]) / d + 4);
}
static void hsv_rgb(double h, double s, double v, double *c) {
    double f, p, q, t;
    int i;
    h = fmod(fmod(h, 360) + 360, 360) / 60;
    i = (int)floor(h); f = h - i;
    p = v * (1 - s); q = v * (1 - s * f); t = v * (1 - s * (1 - f));
    switch (i % 6) {
    case 0: c[0] = v; c[1] = t; c[2] = p; break;
    case 1: c[0] = q; c[1] = v; c[2] = p; break;
    case 2: c[0] = p; c[1] = v; c[2] = t; break;
    case 3: c[0] = p; c[1] = q; c[2] = v; break;
    case 4: c[0] = t; c[1] = p; c[2] = v; break;
    default: c[0] = v; c[1] = p; c[2] = q; break;
    }
}
static void b2s_hsvcol(int y, double *col) {             /* this line's sky, 0..31 (not rounded) */
    /* fitted to the old palette's sky over the clip's flight (4,399 lines, 93 times of day; rms 0.97 of 31,
       0.31 by day, 2.3 at sunset, where it runs a little bluer) */
    static const double TOP[3] = { 6.40, 12.37, 26.70 }, BOT[3] = { 16.13, 22.22, 31 };
    static const double A = 176.56, W0 = 0.786, C = 1.522, D = 0.277, PW = 1.236, N = 10.99, E = 0.326, VW = -0.296, SS = 0.682, WV = 0.847;
    double g = sky_shade(y < 0 ? 0 : y >= SH ? SH - 1 : y) / 47.0, c[3], h, s, v;
    double warm = sun_warm / 256.0, day = day_k / 256.0;
    int k;
    if (g > 1) g = 1;
    for (k = 0; k < 3; k++) c[k] = (TOP[k] + (BOT[k] - TOP[k]) * g) / 31;
    rgb_hsv(c, &h, &s, &v);
    h += A * pow(warm, PW) * (W0 + (1 - W0) * g) + N * (1 - day);   /* the sunset: the blue on toward salmon; night a touch on */
    s *= (1 - C * warm * g) * (1 + E * (1 - day));
    s = s < 0 ? 0 : s > 1 ? 1 : s;
    s += (SS - s) * warm * g;                             /* (the sunset's saturation toward SS low down) */
    v *= 1 + VW * warm * g;
    v = v > 1 ? 1 : v;
    v *= D + (1 - D) * fmax(day, WV * warm);              /* the night: the value down; the warmth holds it up while the sun is low */
    hsv_rgb(h, s, v, c);
    for (k = 0; k < 3; k++) col[k] = c[k] * 31;
}
/* the frame's BG2: the lines' colours, the stars' scroll (the celestial equator's ra 0 point on the screen,
   at a pixel a 1024th of a turn: the 256-pixel strip four times round) and how many levels the daylight hides */
static void b2s_frame(void) {
    double best = 1e9, bx = 0, by = 0, sv[3], px, py, col[3];
    int a, y, k, br = getenv("SPLITB") && atoi(getenv("SPLITB"));
    if (!b2s_made) b2s_make();
    for (y = 0; y < SH; y++) {
        int ph;
        if (opt_skyhsv) b2s_hsvcol(y, col); else b2_skycol(y, 0, col);
        for (ph = 0; ph < 3; ph++)
            for (k = 0; k < 3; k++) {
                static const int ORD8[8] = { 0, 4, 2, 6, 1, 5, 3, 7 };   /* a line's threshold, 8ths: lines in an order that spreads them */
                static const int SKOFF[3] = { 3, 0, 6 };   /* (each channel its own place in the order, so a line seldom steps all three at once: softer, John) */
                double c = br ? col[k] * 15 / fam_bright : col[k];   /* (SPLITB: the brightness would dim it twice) */
                /* -skytv: the pattern moves down 3 lines each TV frame (a table each of the three), so a line
                   takes 3 spread thresholds in a picture's 50 ms and the eye sees the mean (John, 2026-11-09) */
                int sh = opt_skytv ? 3 * ph : 0;
                if (opt_skylines) {                      /* -skylines: between two of the 32 levels, the line takes the upper */
                    double f = floor(c);                 /* in proportion (still one solid colour a line): no 10-line bands */
                    b2s_ln3[ph][y][k] = (uint8_t)clamp31((int)f + (c - f > (ORD8[(y + SKOFF[k] - sh) & 7] + 0.5) / 8));
                } else
                    b2s_ln3[ph][y][k] = (uint8_t)clamp31((int)lrint(c));
            }
        memcpy(b2s_line[y], b2s_ln3[opt_skyshow < 0 ? 0 : opt_skyshow][y], 3);
    }
    /* the stars' scroll by the sky's motion at the screen's centre (John, 2026-11-09: following one point's
       projection ran fast off-centre and jumped when the nearest point changed): the star-sphere point that
       was at the centre last frame, projected now; the strip moves by that, kept frame to frame (the core: an
       accumulator). The sky turns about a level axis, so no fixed mapping of hour and declination to the
       strip's x and y holds for every heading; this follows what the eye sees mid-screen */
    {
        static double acc_x, acc_y, prev_ra, prev_dec;
        static int have_prev;
        const camera *cv = &sky_camv;
        double syw = sinq(cv->yaw, cam_yf) / 16384.0, cyw = sinq(cv->yaw + 256, cam_yf) / 16384.0;
        double sp = SIN[cv->pitch & 1023] / 16384.0, cp = SIN[(cv->pitch + 256) & 1023] / 16384.0;
        double w[3], phi, hr = star_hour(cv->x), s, u, dec, ha;
        (void)a; (void)best; (void)bx; (void)by;
        sky_k = opt_skyk;
        if (have_prev) {
            sky_dir(hr - prev_ra, prev_dec, sv);
            if (sky_project(sv, &px, &py) && fabs(px - 120) < 120 && fabs(py - 96) < 96) { acc_x -= px - 120; acc_y -= py - 96; }
        }
        /* the centre's ray (sky_project inverted at 120, 96), then sky_dir inverted: its hour angle, declination */
        w[0] = cp * syw; w[1] = -sp; w[2] = cp * cyw;
        phi = opt_globe ? sky_k * lat_raw(cam_zq / 256.0) : 0;
        if (phi > 256) phi = 256;
        if (phi < -256) phi = -256;
        phi = -phi * 2 * M_PI / 1024;
        s = sin(phi) * w[1] - cos(phi) * w[2];           /* sin(dec) */
        u = cos(phi) * w[1] + sin(phi) * w[2];           /* cos(dec) cos(hour) */
        dec = asin(s > 1 ? 1 : s < -1 ? -1 : s);
        ha = atan2(-w[0], u);
        prev_dec = dec * 1024 / (2 * M_PI); prev_ra = hr - ha * 1024 / (2 * M_PI); have_prev = 1;
        sky_k = 1.0;
        b2s_hofs = ((int)floor(acc_x) % 256 + 256) % 256;
        b2s_vofs = ((int)floor(acc_y) % 64 + 64) % 64;
    }
    {   /* the level that went at (day_k - 32) / 21 a whole step at once now fades over that step: the brightest last */
        double t = day_k > 32 ? (day_k - 32) / 21.0 : 0;
        for (a = 1; a < 4; a++) b2s_fade[a] = a - t >= 1 ? 1 : a - t <= 0 ? 0 : a - t;
    }
}
static int b2s_pixel(int x, int y, uint8_t *c) {        /* BG2 at a screen pixel, 5-bit; 1: a star */
    static const uint8_t STAR[4][3] = { { 0, 0, 0 }, { 20, 20, 23 }, { 26, 26, 28 }, { 31, 31, 31 } };
    int mx = (x + b2s_hofs) & 255, my = (y + b2s_vofs) & 63, e = b2s_map[my >> 3][mx >> 3];
    int tx = mx & 7, ty = my & 7, lv;
    if (e & 0x40) tx = 7 - tx;
    if (e & 0x80) ty = 7 - ty;
    lv = b2s_tile[e & 7][ty][tx];
    if (lv && b2s_fade[lv] > 0) {                     /* the star: its white over this line's sky by its share (on the SNES: its
                                                          entry written each line by the HDMA while a fade is on; white all night) */
        int k;
        for (k = 0; k < 3; k++) c[k] = (uint8_t)lrint(b2s_line[y][k] + b2s_fade[lv] * (STAR[lv][k] - b2s_line[y][k]));
        return 1;
    }
    memcpy(c, b2s_line[y], 3);
    return 0;
}
/* -split's picture as the SNES shows it: BG1's colour less BG3's gray, by the master brightness; where BG1
   is transparent the backdrop (CGRAM 0) less the gray, or with -bg2sky BG2 (no colour math) */
static void split_rgb(uint8_t *rgb) {
    int x, y, k;
    if (opt_bg2sky) b2s_frame();
    for (y = 0; y < SH; y++)
        for (x = 0; x < SW; x++) {
            int sl = fb_e1[y][x], g = fb_e3[y][x] & 3;
            uint8_t c[3];
            if (opt_bg2sky && sl == 0) {
                if (!b2s_pixel(x, y, c) && opt_skyshow < 0) {   /* (the preview: the three TV frames' mean, as seen) */
                    for (k = 0; k < 3; k++)
                        rgb[(y * SW + x) * 3 + k] = (uint8_t)lrint((b2s_ln3[0][y][k] + b2s_ln3[1][y][k] + b2s_ln3[2][y][k]) / 3.0 * fam_bright / 15 * 255 / 31);
                    continue;
                }
            } else for (k = 0; k < 3; k++) { int v = FAM_CG1[sl][k] - FAM_CG3[g][k]; c[k] = (uint8_t)(v < 0 ? 0 : v); }
            for (k = 0; k < 3; k++) rgb[(y * SW + x) * 3 + k] = (uint8_t)(c[k] * fam_bright / 15 * 255 / 31);
        }
}
/* the families' tables a frame for the core's resolve (-tridump, R3T2; emu/r3d_back.h): a material's family and
   its shade in 16ths by its light, plain and flat (-flatground's land); as fam_resolve has them */
static int fam_v4m(int m, int s, int flat, int *famo) {
    int fam = FAM_MAT[m].fam, lo = FAM_MAT[m].lo, hi = FAM_MAT[m].hi, v4;
    if (opt_graymtn && m == 14) { fam = FA_VIOLET; lo = FAM_MAT[10].lo; hi = FAM_MAT[10].hi; }
    v4 = lo * 16 + (hi - lo) * s / 3;
    if (flat) {
        if (m == 13) fam = FA_YELLOW;
        v4 = FAM_FLAT[m] * 16 * s / opt_flatlevel;
    }
    if (opt_fixedlight && lo < hi) {
        int dq = (day_k + 16) / 32;
        v4 = lo * 16 + (v4 - lo * 16) * (2 + 6 * dq / 8) / 8;
    }
    *famo = fam;
    return v4 < 0 ? 0 : v4 > 127 ? 127 : v4;
}
static int fam_flat_ok(int m) { return opt_flatground && FAM_FLAT[m] && !(m == 13 && opt_volcano); }
static void fam_resolve(void) {
    int x, y;
    if (opt_skytab) skytab_make();
    if (opt_split) {                                     /* -split: a slot by terrain or object, a shade from the baked light */
        for (y = 0; y < SH; y++)
            for (x = 0; x < SW; x++) {
                int m = fb_m[y][x], s = fb_s[y][x], slot, h, v;
                if (s == 255) {                          /* the sky's bodies: their level */
                    slot = 15; v = fb_l[y][x];
                } else {
                    if (m == SKY && fb_l[y][x] * 16 > s) s = fb_l[y][x] * 16 + 8;   /* (the glow) */
                    if (m == SKY) { slot = 0; h = (s - 8) * 6 / 40; }
                    else if (m == 1 || m == 2) { slot = SPLIT_T[m]; h = 6 - (fb_sm[y][x] ? 2 : 0); }   /* water: full, a shade down in a model's shadow */
                    else {
                        slot = fb_tw[y][x] == 0 ? SPLIT_O[m] : SPLIT_T[m];
                        h = ((s - AMB) * 6 + 20) / 40 + SPLIT_BIAS[m];   /* the baked light (4..44) in half shades */
                    }
                    if (opt_hdark && m != SKY && fb_tw[y][x] != 0 && fb_iz[y][x]) {   /* -hdark: the terrain darker toward the horizon */
                        int d = 65536 / fb_iz[y][x], sp = 256 - opt_hdark;
                        if (d > opt_hdark && sp > 0) h -= (d - opt_hdark > sp ? sp : d - opt_hdark) * 4 / sp;
                    }
                    h = h < 0 ? 0 : h > 6 ? 6 : h;
                    v = fb_far[y][x] && m != SKY && opt_farlight ? (h + 1) >> 1 : (h >> 1) + ((h & 1) && ((x + y) & 1));   /* (far: whole shades, -farlight) */
                    if (m == SKY && opt_skygrad) {               /* -skygrad: the sky in 16ths of a shade, the 4 x 4 pattern */
                        int t = (s - 8) * 48 / 40 - 4;            /* (- 4: the old half shades rounded down; the same mean) */
                        t = t < 0 ? 0 : t > 48 ? 48 : t;
                        v = (t >> 4) + ((t & 15) > BAYER[y & 3][x & 3]);
                    }
                    if (m == SKY && opt_bg2sky) v = 3;           /* (-bg2sky: BG1 transparent, BG2's sky; BG3 no matter) */
                }
                if (v > 3) v = 3;
                fb_e1[y][x] = (uint8_t)slot;
                fb_e3[y][x] = (uint8_t)(3 - v);
            }
        return;
    }
    for (y = 0; y < SH; y++)
        for (x = 0; x < SW; x++) {
            int m = fb_m[y][x], s = fb_s[y][x], fam, lo, hi, v4, v, fine;
            /* a level (a body, the glow). (The sky's own level is its light rounded or dithered, up to a level
               above: only past that is it a glow. It was "> s": the top half of every step took a level more,
               a band brighter than the one under it toward the horizon; John, 2026-11-09) */
            if (s == 255 || (m == SKY && fb_l[y][x] * 16 > s + 15)) s = fb_l[y][x] * 16 + (fb_l[y][x] ? 8 : 0);
            if (s > 48) s = 48;
            fam = FAM_MAT[m].fam; lo = FAM_MAT[m].lo; hi = FAM_MAT[m].hi;
            if (opt_graymtn && m == 14 && !fb_body[y][x]) { fam = FA_VIOLET; lo = FAM_MAT[10].lo; hi = FAM_MAT[10].hi; }   /* gray rock */
            if (m == SKY) { fam = fam_sky; hi = opt_skyld == 2 ? FAM_MAT[SKY].hi : fam_skyhi; }   /* (-skyramp: the range fixed, so the lines stay
                                                    put as the time changes and only the palette darkens it; John, 2026-11-09:
                                                    "the lines in the ramp are different when the palette changes") */
            fine = fb_fine[y][x];
            v4 = lo * 16 + (hi - lo) * s / 3;            /* the shade in 16ths: lo + (hi - lo) s / 48 */
            if (opt_flatground && (fb_tw[y][x] == 1 || fb_tw[y][x] == 3) && FAM_FLAT[m] && !(m == 13 && opt_volcano)) {
                if (m == 13) fam = FA_YELLOW;            /* dry grass */
                v4 = FAM_FLAT[m] * 16 * s / opt_flatlevel;
            }
            if (opt_fixedlight && m != SKY && lo < hi) {   /* -fixedlight: by night the lit surfaces sink toward their ramp's */
                int dq = (day_k + 16) / 32;              /*   dark end (the sun no longer dims them; John liked v2's dark */
                v4 = lo * 16 + (v4 - lo * 16) * (2 + 6 * dq / 8) / 8;   /*   nights): a quarter of the shading kept, the */
            }                                            /*   daylight in eighths (a few steps a dusk) */
            if (sun_warm > 0 && !opt_solid && !opt_nodusk && m != SKY && m != 1 && m != 2 && lo < hi && fb_s[y][x] != 255) {   /* the dusk's blend */
                if (!fam_dok[m][s]) {
                    double T[3], vv = v4 / 16.0, wgt = sun_warm / 256.0;
                    int v0 = (int)vv, k;
                    for (k = 0; k < 3; k++) {
                        double l = s / 16.0, a, fc, oc;
                        int l0 = (int)l, c0 = fam * 8 + (v0 > 7 ? 7 : v0), c1 = fam * 8 + (v0 + 1 > 7 ? 7 : v0 + 1);
                        fc = fam_O[c0][k] + (fam_O[c1][k] - fam_O[c0][k]) * (vv - v0);   /* the family's, between shades */
                        a = l0 >= 3 ? ADD3[3][k] : ADD3[l0][k] + (ADD3[l0 + 1][k] - ADD3[l0][k]) * (l - l0);
                        oc = fmin(31, PAL1[m][k] + a);   /* the old palette's */
                        T[k] = fc + (oc - fc) * wgt;
                    }
                    fam_pair(T, &fam_dA[m][s], &fam_dB[m][s], &fam_dT[m][s]);
                    fam_dok[m][s] = 1;
                }
                {
                    int code = BAYER[y & 3][x & 3] < fam_dT[m][s] ? fam_dB[m][s] : fam_dA[m][s];
                    fam = code >> 3; v = code & 7;
                }
            }
            else if (m == SKY && fb_s[y][x] != 255 && opt_solidsky) {   /* -solidsky: the blue family only, its shade by the */
                fam = FA_BLUE;                           /*   light, rounded (John, 2026-11-09: the nearest of all 64 a row jumped */
                v = (v4 + 8) >> 4;                       /*   blue, gray, red, beige through the dusk). fam_skyhi lowers the top by night */
            }
            else if (m == SKY && fb_s[y][x] != 255) {    /* the sky: its pair by its light, dithered 4 x 4 (fam_palette) */
                static const int ORD8L[8] = { 0, 4, 2, 6, 1, 5, 3, 7 };
                int code = (opt_skyld ? ORD8L[y & 7] * 2 + 1 : BAYER[y & 3][x & 3]) < fam_skyT[s] ? fam_skyB[s] : fam_skyA[s];   /* (-skyld: by line) */
                fam = code >> 3; v = code & 7;
                if (opt_skyld == 2) {                    /* -skyramp: the blue family's ramp, a line between two neighbouring */
                    fam = FA_BLUE;                       /*   shades (one BG3 step: the least contrast there is), by the light */
                    v = (v4 >> 4) + ((v4 & 15) > ORD8L[y & 7] * 2 + 1);
                }
            }
            else if (m == 1 || m == 2) {                 /* water: its one shade, no light (no shimmer), going down two by night in */
                int h = 2 * lo - ((256 - day_k) * 4 + 128) / 256;   /* half steps (a whole sea at once, a few times a dusk) */
                v = (opt_solid ? (h + 1) >> 1 : (h >> 1) + ((h & 1) && ((x + y) & 1))) - (fb_sm[y][x] ? 1 : 0);   /* and a model's shadow one down */
            }
            else if (opt_solid || (fb_far[y][x] && opt_farlight)) v = (v4 + 8) >> 4;   /* -solid, and far snow (-farclean -farlight): the nearest whole shade */
            else if (fine) v = (v4 + BAYER[y & 3][x & 3]) >> 4;   /* the near ring's fine ground: 4 x 4 */
            else {                                       /* to the nearest half shade, a half a checkerboard (John: the */
                int h = (v4 + 4) >> 3;                   /*   quarters' sparse dots read as a white shimmer by day) */
                v = (h >> 1) + ((h & 1) && ((x + y) & 1));
            }
            if (fb_fsh[y][x]) {                          /* a flowing pixel: its shade moved, half steps dithered */
                int hv = 2 * v + fb_fsh[y][x];
                v = (hv >> 1) + ((hv & 1) && ((x + y) & 1));
            }
            if (v > 7) v = 7;
            if (v < 0) v = 0;
            if (opt_skyscreen && (m == SKY || fb_body[y][x])) {   /* -skyscreen: the horizon colour or a hole */
                static const int ORD16[16] = { 0, 8, 4, 12, 2, 10, 6, 14, 1, 9, 5, 13, 3, 11, 7, 15 };
                int sr = sky_shade(y), thr = opt_skyscreen == 2 ? ORD16[(y + 7 * (x >> 4)) & 15] : ORD16[y & 15];
                if (sr > 48) sr = 48;
                if (sr < 0) sr = 0;
                if (fb_body[y][x]) {                     /* the body's colour, as BG1 would show it (BG2's on the cart) */
                    int idx = (opt_skybg2 && v < 4 && fam == FA_GRAY) ? 2 : (opt_skybg2 && v < 4 && fam == FA_RED) ? 2 * FA_ORANGE : 2 * fam + (v >> 2), kk2;
                    for (kk2 = 0; kk2 < 3; kk2++) {
                        int o = FAM_CG1[idx][kk2] - FAM_CG3[3 - (v & 3)][kk2];
                        fb_bodyc[y][x][kk2] = (uint8_t)(o < 0 ? 0 : o);
                    }
                }
                if (fam_scrT[sr] > thr) {                /* the horizon colour */
                    int i2 = fam_scrB, f2 = i2 >> 3, v2 = i2 & 7;
                    fb_e1[y][x] = (uint8_t)(2 * f2 + (v2 >> 2));
                    fb_e3[y][x] = (uint8_t)(3 - (v2 & 3));
                } else { fb_e1[y][x] = 0; fb_e3[y][x] = 0; }
                continue;
            }
            if (opt_skydith && fb_body[y][x] && m != SKY) {   /* -skydith: a body (the sun, the moon, a star) into the sky by its */
                int sr = sky_shade_xy(x, y), f16, u, k3;        /*   elevation (John, 2026-11-09: "bring the sun and moon onto the */
                sr = sr < 0 ? 0 : sr > 48 ? 48 : sr;      /*   rendered layer"): all of it above light 20, 6/16 at the horizon, */
                f16 = sr <= 20 ? 16 : 16 - (sr - 20) * 10 / 27;   /* the rest the sky's own pixels by the same 4 x 4 */
                if (f16 <= BAYER[y & 3][x & 3]) {
                    u = fam_dithU[sr];
                    k3 = (u >> 4) + ((u & 15) > BAYER[y & 3][x & 3]);
                    fb_e1[y][x] = 0; fb_e3[y][x] = (uint8_t)(k3 > 3 ? 3 : k3);
                    continue;
                }
            }
            if (opt_skydith && m == SKY) {               /* -skydith: the row's place along the shades, 4 x 4 */
                int sr = opt_skytab ? skytab(x, y) : sky_shade_xy(x, y), u, k3;
                sr = sr < 0 ? 0 : sr > 48 ? 48 : sr;
                u = fam_dithU[sr];
                k3 = (u >> 4) + ((u & 15) > BAYER[y & 3][x & 3]);
                fb_e1[y][x] = 0; fb_e3[y][x] = (uint8_t)(k3 > 3 ? 3 : k3);
                continue;
            }
            if (opt_sky3 && m == SKY) {                  /* -sky3: the three bands by the row's elevation */
                int sr = sky_shade(y);
                fb_e1[y][x] = 0;
                fb_e3[y][x] = (uint8_t)(sr < 10 ? fam_sky3j : sr < 20 ? (((x + y) & 1) ? fam_sky3j : 0) : 0);
                continue;
            }
            if (opt_skybd && m == SKY) {                 /* -skybd: transparent, the backdrop less a band's shade */
                int b = fb_s[y][x] == 255 || opt_skyflat || opt_skyline ? 3 : fb_s[y][x] * 4 / 49;
                fb_e1[y][x] = 0; fb_e3[y][x] = (uint8_t)(3 - b);
                continue;
            }
            if (opt_skybg2 && v < 4 && (fam == FA_GRAY || fam == FA_RED)) {   /* -skybg2: gray's dark in red's slot */
                fb_e1[y][x] = (uint8_t)(fam == FA_GRAY ? 2 : 2 * FA_ORANGE);
                fb_e3[y][x] = (uint8_t)(3 - (v & 3));
                continue;
            }
            if (opt_skybd && !opt_skybg2 && fam == FA_GRAY && v < 4) {  /* (index 0 is the sky's now) */
                if (m == 10) fam = FA_BLUE; else v = 4;
            }
            fb_e1[y][x] = (uint8_t)(2 * fam + (v >> 2));
            fb_e3[y][x] = (uint8_t)(3 - (v & 3));
        }
}
static void fam_cgram(uint8_t *cg) {                    /* (make_cgram's, -fam) */
    int i, c;
    memset(cg, 0, 256);
    for (i = 0; i < 16; i++) {                           /* BG1's palette 2, and the backdrop (colour 0) = index 0 */
        int v = FAM_CG1[i][0] | FAM_CG1[i][1] << 5 | FAM_CG1[i][2] << 10;
        c = i ? PAL * 16 + i : 0;
        cg[2 * c] = (uint8_t)v; cg[2 * c + 1] = (uint8_t)(v >> 8);
    }
    for (i = 1; i < 4; i++) {                            /* BG3's palette 2, 1-3 */
        int v = FAM_CG3[i][0] | FAM_CG3[i][1] << 5 | FAM_CG3[i][2] << 10;
        cg[2 * (PAL * 4 + i)] = (uint8_t)v; cg[2 * (PAL * 4 + i) + 1] = (uint8_t)(v >> 8);
    }
    if (opt_skytiles)                                    /* -skytiles: BG2's palette 1, the bands (17-31) */
        for (i = 1; i <= 15; i++) {
            int v = fam_b2col[i][0] | fam_b2col[i][1] << 5 | fam_b2col[i][2] << 10;
            cg[2 * (16 + i)] = (uint8_t)v; cg[2 * (16 + i) + 1] = (uint8_t)(v >> 8);
        }
    {                                                    /* word 126 COLDATA (BG3's index 0), 127 the brightness, bit 7 subtract */
        int v = FAM_CG3[0][0] | FAM_CG3[0][1] << 5 | FAM_CG3[0][2] << 10;
        cg[252] = (uint8_t)v; cg[253] = (uint8_t)(v >> 8);
        cg[254] = (uint8_t)(fam_bright | 0x80); cg[255] = 0;
    }
}

/* E(P) for the edge a->b, and whether the edge is top or left (pixels on it are in) */
static int inside(const tri *t, i64 px, i64 py) {
    int e;
    for (e = 0; e < 3; e++) {
        int a = e, b = (e + 1) % 3;
        i64 dx = t->x[b] - t->x[a], dy = t->y[b] - t->y[a];
        i64 E = dx * (py - t->y[a]) - dy * (px - t->x[a]);
        int tl = (dy < 0) || (dy == 0 && dx > 0);
        if (E < 0 || (E == 0 && !tl)) return 0;
    }
    return 1;
}

/* (John, 2026-11-11: "Could I get the flow to be more random and maybe use some shadow palette colors to help give a
   varying pattern?") Each column across the flow its own streak: its phase, its length and its speed from a hash of
   the column (a 16-entry table in the core), a 16-pixel run along it, so the streaks slip past each other, not in
   step. And a second, coarser and slower field (a hash of 2-pixel columns and 4-pixel steps) moves a flowing
   pixel's shade a half or a whole step either way: the water through the blues next to its own, the lava through
   the darker oranges and reds, the falls' white through the grays (fb_fsh, at the colours) */
/* (2026-11-11, the look at the game's pixels, John: "sure" to the list.) The flow's kinds (a triangle's flow field):
   1 water (streaks), 2 a waterfall (streaks; its blend's share a plane down the face: bluer at its lip, whiter
   toward its foot; a crest of white at the lip), 3 lava (plates: slow dark crust, glowing cracks between).
   - The hash a proper mix (a table in the core): the multiply alone stepped evenly from column to column, and the
     streaks leaned.
   - The shade's move held along a column (2 pixels wide, 32 long): ribbons down a fall, lines along a river; it was
     2 x 4 blocks, confetti.
   - Lava: plates 4 pixels across, 8 along, each column pair's offset its own; a plate's edge always the glow (the
     cracks); a plate the glow where the blend's share beats its hash, else the crust. So a flow's crust is dark
     plates with glowing cracks, its core mostly glow with a few plates, drifting */
static unsigned flow_h(int a) {
    unsigned h = (unsigned)a;
    h ^= h >> 16; h *= 0x7feb352du; h ^= h >> 15; h *= 0x846ca68bu; h ^= h >> 16;
    return h & 255;
}
/* a lava pixel's plate (its id; *crack: on a crack between plates). A plate about 4 across, its sides wobbling a
   pixel as it goes, 6 to 13 long by its column: slabs, not bricks */
static int lava_plate(const tri *t, int x, int y, int *crack) {
    int al = x * t->fdx + y * t->fdy, ac = y * t->fdx - x * t->fdy, b0 = al - ((anim_t * t->fsp) >> 2) + (1 << 20);
    int aw = ac + (int)(flow_h((b0 >> 2) * 31 + (ac >> 3)) & 1), a2 = aw >> 2, len = 6 + (int)(flow_h(a2 * 57 + 11) & 7);
    int bb = b0 + (int)(flow_h(a2) & 15);
    *crack = !(aw & 3) || !(bb % len);
    return a2 * 131 + (bb / len) * 977;
}
static int flow_th(const tri *t, int x, int y) {         /* a flowing pixel's threshold (0-15) */
    int al = x * t->fdx + y * t->fdy, ac = y * t->fdx - x * t->fdy;
    if (t->flow == 3) {                                  /* lava: its plates */
        int crack, id = lava_plate(t, x, y, &crack);
        if (crack) return 0;                             /* a crack: the glow */
        return 3 + (int)(flow_h(id) % 13);
    }
    {
        unsigned h = flow_h(ac);
        int sh = (anim_t * t->fsp * (12 + (int)(h >> 6) * 3)) >> 6;   /* (its speed: 3/4 to 1 5/16 of the triangle's) */
        int b = (al - sh + (int)(h & 15)) & 15, v = (b * (6 + (int)((h >> 4) & 7))) >> 3;   /* (a ramp along the run, its scale 3/4 to 1 5/8) */
        return v > 15 ? 15 : v;
    }
}
static int flow_shade(const tri *t, int x, int y) {      /* a flowing pixel's shade moved: half steps */
    int al = x * t->fdx + y * t->fdy, ac = y * t->fdx - x * t->fdy, sh = (anim_t * t->fsp) >> 2;
    if (t->flow == 3) {                                  /* lava: a plate's own */
        int crack, id = lava_plate(t, x, y, &crack);
        return crack ? 0 : (int)(flow_h(id * 7 + 3) % 3) - 1;
    }
    return (int)(flow_h(((ac >> 1) * 7919) ^ (((al - sh) >> 5) * 104729)) % 5) - 2;   /* a ribbon's */
}
#define FTH(t, x, y) ((t)->flow ? flow_th(t, x, y) : DTH(x, y))
static void raster(stats *st) {
    static uint8_t fs[RT][RT], smask[RT][RT];          /* the tile's light (16ths, before the dither) and shadow marks */
    static uint16_t zb[RT * RT];
    if (!band_rows) memset(tile_tested, 0, sizeof tile_tested);   /* (a band pass clears its own rows' in frame) */
    int tx, ty, k;
    for (ty = 0; ty < RTY; ty++)
        for (tx = 0; tx < RTX; tx++) {
            int x0 = tx * RT, y0 = ty * RT, b = ty * RTX + tx;
            if (band_rows && !((band_rows >> ty) & 1)) continue;   /* another band's: drawn in its pass */
            memset(zb, 0, sizeof zb);
            for (k = 0; k < RT; k++) {
                int x;
                if (y0 + k >= SH) break;
                for (x = x0; x < x0 + RT && x < SW; x++) { fb_m[y0 + k][x] = 0; fb_l[y0 + k][x] = 0; fb_s[y0 + k][x] = 255; fb_cov[y0 + k][x] = 0; fb_o[y0 + k][x] = 0; fb_hm[y0 + k][x] = 0; fb_far[y0 + k][x] = 0; fb_iz[y0 + k][x] = 0; fb_tid[y0 + k][x] = -1; fb_fsh[y0 + k][x] = 0; }
            }
            memset(fs, 0, sizeof fs); memset(smask, 0, sizeof smask);
            for (k = 0; k < nbin[b]; k++) {
                const tri *t = &tris[bin[b][k]];
                int xa = t->px0 > x0 ? t->px0 : x0, xb = t->px1 < x0 + RT - 1 ? t->px1 : x0 + RT - 1;
                int ya = t->py0 > y0 ? t->py0 : y0, yb = t->py1 < y0 + RT - 1 ? t->py1 : y0 + RT - 1;
                int x, y;
                if (t->shadow) continue;                         /* the second pass's */
                for (y = ya; y <= yb; y++)
                    for (x = xa; x <= xb; x++) {
                        i64 px = (i64)x * 16 + 8, py = (i64)y * 16 + 8, iz;
                        uint16_t *z = &zb[(y - y0) * RT + (x - x0)];
                        st->tested++; tile_tested[b]++;
                        if (!inside(t, px, py)) continue;
                        if (t->terr) fb_cov[y][x] |= (uint8_t)(t->terr == 1 ? 1 : 2);
                        /* see-through: drawn on a/16 of the pixels, by the pattern turned and shifted by the cloud's offset */
                        if (t->a < 16 && t->a <= (opt_solid ? 7 : DTH(x + (t->pat >> 2), y + 3 * t->pat + 1))) continue;   /* (-solid: drawn where half or more) */
                        if (t->aplane) {   /* the opacity across the triangle, one more plane: drawn where it beats the pattern */
                            i64 al = t->al0q + ((t->aa16 * (px - t->x[0]) + t->ab16 * (py - t->y[0])) >> 16);
                            if (opt_alpersp) {
                                i64 izp = t->iz0 + ((t->a16 * (px - t->x[0]) + t->b16 * (py - t->y[0])) >> 16);
                                al = izp > 0 ? al / izp : 0;     /* (the core: the reciprocal it already has for Z) */
                            }
                            if (al <= (opt_solid ? 7 : DTH(x + (t->pat >> 2), y + 3 * t->pat + 1)) * 256 + 128) continue;
                        }
                        st->inside++;
                        if (sil_pal >= 0 && t->m >= 16 && ((t->m - 16) >> 4) == sil_pal) fb_hm[y][x] = 1;   /* the hero, in front or not */
                        iz = t->iz0 + ((t->a16 * (px - t->x[0]) + t->b16 * (py - t->y[0])) >> 16);
                        if (iz < 1) iz = 1;
                        if (iz > 65535) iz = 65535;
                        if (t->sea && opt_seabias) { iz += iz >> opt_seabias; if (iz > 65535) iz = 65535; }
                        if (iz <= *z) continue;
                        *z = (uint16_t)iz;
                        fb_tid[y][x] = bin[b][k];                /* (the editor's pick) */
                        /* -split -farclean: far snow, no dither (the larger share) */
                        fb_far[y][x] = (uint8_t)(opt_solid || ((opt_split || (opt_fam && (opt_skybd || opt_skyld))) && opt_farclean && (t->m == 12 || t->m2 == 12) && iz * opt_farclean < 65536));
                        fb_iz[y][x] = (uint16_t)iz;
                        int fsh5 = 0;
                        if (t->mwplane) {                        /* -matblend: B where its share beats the pattern */
                            i64 w = t->mw0 + ((t->ma16 * (px - t->x[0]) + t->mb16 * (py - t->y[0])) >> 16);
                            if (t->flow == 5) {                  /* a cliff's face: the top's ground over its edge, the rock's strata */
                                int cap = (i64)t->fsp * 64 - w < FACE_CAP && t->m2 != t->m;
                                fb_m[y][x] = cap ? t->m2 : t->m;
                                fsh5 = cap ? 0 : face_shade(w, (uint8_t)t->fdx);
                            } else
                            fb_m[y][x] = (t->flow == 2 && w < FALL_CREST) || (fb_far[y][x] ? w >= 2048 : w > FTH(t, x, y) * 256 + 128) ? t->m2 : t->m;   /* (a waterfall's lip: its crest) */
                        } else
                            fb_m[y][x] = (fb_far[y][x] ? t->f >= 8 : t->f > FTH(t, x, y)) ? t->m2 : t->m;   /* transposed: not in step with the light's */
                        if (fb_m[y][x] >= 16) { fb_o[y][x] = fb_m[y][x]; fb_m[y][x] = 0; }   /* a sprite-layer pixel: BG1 clear under it */
                        else fb_o[y][x] = 0;
                        if (t->gplane) {                         /* -gouraud: the light's plane at the pixel */
                            i64 lv = (t->lt0 + ((t->la16 * (px - t->x[0]) + t->lb16 * (py - t->y[0])) >> 16) + 128) >> 8;
                            fs[y - y0][x - x0] = (uint8_t)(lv < 0 ? 0 : lv > 48 ? 48 : lv);
                        } else
                            fs[y - y0][x - x0] = t->s;           /* the light, 16ths, dithered at the tile's end */
                        fb_tw[y][x] = t->terr;
                        fb_fine[y][x] = t->fine;
                        fb_fsh[y][x] = (int8_t)(t->flow == 5 ? fsh5 : t->flow ? flow_shade(t, x, y) : 0);
                        st->written++;
                    }
            }
            if (opt_treestamp > 0)                               /* -treestamp: the far pines' stamps, one depth each */
                for (k = 0; k < nsbin[b]; k++) {
                    const sinst_t *I = &sinst[sbin[b][k]];
                    const stamp_t *S = I->S;
                    int w = I->dw ? I->dw : S->w, h = I->h + (I->tx1 >= I->tx0 && I->ty1 > I->py0 + I->h - 1 ? I->ty1 - (I->py0 + I->h - 1) : 0), x, y;
                    int xa = I->px0 > x0 ? I->px0 : x0, xb = I->px0 + w - 1 < x0 + RT - 1 ? I->px0 + w - 1 : x0 + RT - 1;
                    int ya = I->py0 > y0 ? I->py0 : y0, yb = I->py0 + h - 1 < y0 + RT - 1 ? I->py0 + h - 1 : y0 + RT - 1;
                    if (xb > SW - 1) xb = SW - 1;
                    if (yb > SH - 1) yb = SH - 1;
                    for (y = ya; y <= yb; y++)
                        for (x = xa; x <= xb; x++) {
                            int tu = I->dw ? (int)(((x - I->px0) * I->su) >> 16) : 0, tv = I->dw ? (int)(((y - I->py0) * I->sv) >> 16) : 0;
                            int p = y - I->py0 >= I->h ? 0 : I->dw ? S->px[(tv > S->rows - 1 ? S->rows - 1 : tv) * S->w + (tu > S->w - 1 ? S->w - 1 : tu)] : S->px[(y - I->py0) * w + (x - I->px0)];
                            uint16_t *z = &zb[(y - y0) * RT + (x - x0)];
                            if (!p && x >= I->tx0 && x <= I->tx1 && y <= I->ty1 && y >= I->py0 + I->h / 2) p = 5;   /* the trunk, where the crown's clear */
                            st->tested++; st->sptest++; tile_tested[b]++;
                            if (!p) continue;
                            st->inside++;
                            if (I->iz < *z || (I->iz == *z && !((I->dw || S->sm) && fb_tid[y][x] >= I->seq))) continue;   /* (a tie: to a scaled stamp made before the triangle there) */
                            *z = (uint16_t)I->iz;
                            fb_tid[y][x] = -1;
                            fb_far[y][x] = 0;
                            fb_iz[y][x] = (uint16_t)I->iz;
                            fb_m[y][x] = p == 5 ? 9 : 7;      /* the trunk's, the crown's */
                            fb_o[y][x] = 0;
                            fs[y - y0][x - x0] = p == 5 ? I->l[5] : I->l[1 + ((p - 1 + stamp_qs * I->q + 8) & 3)];   /* the face's own light (relabelled by the quarter turn) */
                            fb_cov[y][x] |= 2;
                            fb_tw[y][x] = 2;
                            fb_fine[y][x] = 0; fb_fsh[y][x] = 0;
                            st->written++;
                        }
                }
            if (opt_trunkcol)                                    /* -trunkcol: the trunks' columns, one depth each, two lights */
                for (k = 0; k < ntcbin[b]; k++) {
                    const tcol_t *T = &tcol[tcbin[b][k]];
                    int xa = T->x0 > x0 ? T->x0 : x0, xb = T->x1 < x0 + RT - 1 ? T->x1 : x0 + RT - 1;
                    int ya = T->y0 > y0 ? T->y0 : y0, yb = T->y1 < y0 + RT - 1 ? T->y1 : y0 + RT - 1, x, y;
                    if (xb > SW - 1) xb = SW - 1;
                    if (yb > SH - 1) yb = SH - 1;
                    for (y = ya; y <= yb; y++)
                        for (x = xa; x <= xb; x++) {
                            uint16_t *z = &zb[(y - y0) * RT + (x - x0)];
                            st->tested++; tile_tested[b]++;
                            st->inside++;
                            if (T->iz <= *z) continue;
                            *z = (uint16_t)T->iz;
                            fb_tid[y][x] = -1;
                            fb_far[y][x] = 0;
                            fb_iz[y][x] = (uint16_t)T->iz;
                            fb_m[y][x] = 9;
                            fb_o[y][x] = 0;
                            fs[y - y0][x - x0] = x < T->xs ? T->ll : T->lr;
                            fb_cov[y][x] |= 2;
                            fb_tw[y][x] = 2;
                            fb_fine[y][x] = 0; fb_fsh[y][x] = 0;
                            st->written++;
                        }
                }
            if (opt_cloudstamp && opt_clouds)                   /* -cloudstamp: the far puffs, one stamp scaled */
                for (k = 0; k < ncpbin[b]; k++) {
                    const cpuff_t *P = &cpuf[cpbin[b][k]];
                    int xa = P->x0 > x0 ? P->x0 : x0, xb = P->x1 < x0 + RT - 1 ? P->x1 : x0 + RT - 1;
                    int ya = P->y0 > y0 ? P->y0 : y0, yb = P->y1 < y0 + RT - 1 ? P->y1 : y0 + RT - 1, x, y, l;
                    if (xb > SW - 1) xb = SW - 1;
                    if (yb > SH - 1) yb = SH - 1;
                    for (y = ya; y <= yb; y++)
                        for (x = xa; x <= xb; x++) {
                            uint16_t *z = &zb[(y - y0) * RT + (x - x0)];
                            st->tested++; st->sptest++; tile_tested[b]++;
                            if (!cpuff_pixel(P, x, y, &l)) continue;
                            st->inside++;
                            if (P->iz <= *z) continue;
                            *z = (uint16_t)P->iz;
                            fb_tid[y][x] = -1;
                            fb_far[y][x] = (uint8_t)(opt_solid || ((opt_split || (opt_fam && (opt_skybd || opt_skyld))) && opt_farclean && P->iz * opt_farclean < 65536));
                            fb_iz[y][x] = (uint16_t)P->iz;
                            fb_m[y][x] = 12;
                            fb_o[y][x] = 0;
                            fs[y - y0][x - x0] = (uint8_t)l;
                            fb_tw[y][x] = 0;
                            fb_fine[y][x] = 0; fb_fsh[y][x] = 0;
                            st->written++;
                        }
                }
            /* the models' shadows, a second pass over the tile: a shadow triangle (a
             * model's face laid along the sun onto the ground) marks the pixels whose
             * surface is at it or behind it, but not far behind (a bias each way in
             * inverse depth); marked once however many overlap, then darkened once */
            for (k = 0; k < nbin[b]; k++) {
                const tri *t = &tris[bin[b][k]];
                int xa = t->px0 > x0 ? t->px0 : x0, xb = t->px1 < x0 + RT - 1 ? t->px1 : x0 + RT - 1;
                int ya = t->py0 > y0 ? t->py0 : y0, yb = t->py1 < y0 + RT - 1 ? t->py1 : y0 + RT - 1;
                int x, y;
                if (!t->shadow) continue;
                for (y = ya; y <= yb; y++)
                    for (x = xa; x <= xb; x++) {
                        i64 px = (i64)x * 16 + 8, py = (i64)y * 16 + 8, iz, zp = zb[(y - y0) * RT + (x - x0)];
                        st->tested++; tile_tested[b]++;
                        if (!zp || !inside(t, px, py)) continue;
                        iz = t->iz0 + ((t->a16 * (px - t->x[0]) + t->b16 * (py - t->y[0])) >> 16);
                        if (t->shadow == 2 && fb_tw[y][x] != 1) continue;   /* a crease darkens the plain ground only (a wood's own top is near it in depth at its far edge) */
                        if (zp <= iz + (iz >> opt_swf) + 2 && zp >= iz - (iz >> opt_swb) - 2) smask[y - y0][x - x0] |= t->shadow;   /* 1 a model's, 2 a forest's crease */
                    }
            }
            for (k = 0; k < RT && y0 + k < SH; k++) {
                int x;
                for (x = x0; x < x0 + RT && x < SW; x++) {
                    int s = fs[k][x - x0];
                    fb_sm[y0 + k][x] = smask[k][x - x0] & 1;    /* (the check: models' shadows only) */
                    fb_z[y0 + k][x] = zb[k * RT + (x - x0)];
                    if (!fb_m[y0 + k][x]) continue;
                    if (smask[k][x - x0] && s > AMB) s = AMB + ((s - AMB) * 6 >> 4);   /* the sun's part, mostly gone */
                    {   /* -dither2: water keeps the 4 x 4 (calm water's light is nearly even, and a 2 x 2 step
                           flips a whole patch at once as the sun moves; the 4 x 4 steps a sixteenth) */
                        int keep = opt_dither2;
                        if (opt_dither2 && opt_water4 && (fb_m[y0 + k][x] == 1 || fb_m[y0 + k][x] == 2)) opt_dither2 = 0;
                        if (opt_dither2 && fb_fine[y0 + k][x]) opt_dither2 = 0;
                        fb_l[y0 + k][x] = (uint8_t)level_of(s, x, y0 + k);
                        fb_s[y0 + k][x] = (uint8_t)(s < 0 ? 0 : s > 250 ? 250 : s);
                        opt_dither2 = keep;
                    }
                }
            }
        }
}

/* after the raster: the hero's silhouette where it is hidden (sil_pal >= 0) */
static void silhouette(void) {
    int x, y, idx;
    sil_mask = sil_vis = sil_drawn = 0;
    if (sil_pal < 0) return;
    idx = 16 + sil_pal * 16 + 15;
    for (y = 0; y < SH; y++)
        for (x = 0; x < SW; x++) {
            if (!fb_hm[y][x]) continue;
            sil_mask++;
            if (fb_o[y][x] && ((fb_o[y][x] - 16) >> 4) == sil_pal) sil_vis++;
        }
    if (opt_nosil || !sil_mask || sil_vis * 10 >= sil_mask) return;
    memcpy(PAL1[idx], SIL_RGB, 3);
    for (y = 0; y < SH; y++)
        for (x = 0; x < SW; x++)
            if (fb_hm[y][x] && !fb_o[y][x] && ((x + y) & 1)) { fb_o[y][x] = (uint8_t)idx; sil_drawn++; }
}

/* ============================================================ encode, the record, VRAM */
static uint8_t chr1[NTILE][32], chr3[NTILE][16];   /* (vram: with BG2's static block, above) */

static void encode(void) {
    int p, r, c;
    for (p = 0; p < NTILE; p++) {
        int x0 = (p % TCOL) * 8, y0 = (p / TCOL) * 8;
        for (r = 0; r < 8; r++) {
            uint8_t b0 = 0, b1 = 0, b2 = 0, b3 = 0, c0 = 0, c1 = 0;
            for (c = 0; c < 8; c++) {
                int m = opt_fam ? fb_e1[y0 + r][x0 + c] : fb_m[y0 + r][x0 + c], l = opt_fam ? fb_e3[y0 + r][x0 + c] : fb_l[y0 + r][x0 + c], bit = 0x80 >> c;
                if (m & 1) b0 |= bit;
                if (m & 2) b1 |= bit;
                if (m & 4) b2 |= bit;
                if (m & 8) b3 |= bit;
                if (l & 1) c0 |= bit;
                if (l & 2) c1 |= bit;
            }
            chr1[p][2 * r] = b0; chr1[p][2 * r + 1] = b1;          /* planes 0-1, then 2-3 */
            chr1[p][16 + 2 * r] = b2; chr1[p][16 + 2 * r + 1] = b3;
            chr3[p][2 * r] = c0; chr3[p][2 * r + 1] = c1;
        }
    }
}

/* the record: the part outside the shared slots (BG1 run, BG3 run), then
 * the shared part (BG1, BG3), which the flip window carries. Even frames:
 * screen tiles 0-511 then 512-719; odd: 208-719 then 0-207. Each part is
 * one contiguous VRAM run per layer. Returns the bytes. */
static int record(int parity, uint8_t *rec, int prev_parity) {
    int n = 0, part, p;
    for (part = 0; part < 2; part++) {
        int p0, p1;
        if (parity == 0) { p0 = part ? 512 : 0;   p1 = part ? 720 : 512; }
        else             { p0 = part ? 0 : 208;   p1 = part ? 208 : 720; }
        for (p = p0; p < p1; p++) { memcpy(rec + n, chr1[p], 32); n += 32; }
        for (p = p0; p < p1; p++) { memcpy(rec + n, chr3[p], 16); n += 16; }
        /* and into VRAM, checking the part outside the shared slots misses
         * every slot the frame on screen is using */
        for (p = p0; p < p1; p++) {
            int s = p + (parity ? OFF : 0);
            if (part == 0 && prev_parity >= 0) {
                int lo = prev_parity ? OFF : 0;
                if (s >= lo && s < lo + NTILE) { fprintf(stderr, "layout: slot %d is on screen\n", s); exit(1); }
            }
            memcpy(vram + BG1_POOL + 32 * s, chr1[p], 32);
            memcpy(vram + BG3_POOL + 16 * s, chr3[p], 16);
        }
    }
    return n;
}

static void tilemap(void) {
    int p;
    memset(vram + MAP, 0, 2048);
    for (p = 0; p < NTILE; p++) {
        int e = p | (PAL << 10), a = MAP + 2 * ((p / TCOL) * 32 + (p % TCOL));
        vram[a] = (uint8_t)e;
        vram[a + 1] = (uint8_t)(e >> 8);
    }
    b2_art();                                            /* BG2's sun and moon in rows 24-31 */
    b2_vram();
}

/* BG2 as the PPU shows it: on for the band's lines, inside window 2 (the box's columns), the map
   pixel by HOFS / VOFS, the tile's flips and palette; returns palette x 16 + index, 0 transparent */
static int b2_pixel(int x, int y) {
    int hofs, vofs, X, Y, e, t, r, c, bit, v;
    const uint8_t *tl;
    if (b2_body < 0 || y < b2_y0 || y > b2_y1 || x < b2_bx || x > b2_bx + 31) return 0;
    hofs = -b2_bx; vofs = 24 * 8 - b2_by;
    X = (x + hofs) & 255; Y = (y + vofs) & 255;
    e = vram[MAP + 2 * ((Y >> 3) * 32 + (X >> 3))] | vram[MAP + 2 * ((Y >> 3) * 32 + (X >> 3)) + 1] << 8;
    t = e & 0x3FF; r = Y & 7; c = X & 7;
    if (e & 0x8000) r = 7 - r;
    if (e & 0x4000) c = 7 - c;
    tl = vram + ((B2_BASE + 32 * t) & 0xFFFF); bit = 7 - c;
    v = (tl[2 * r] >> bit & 1) | (tl[2 * r + 1] >> bit & 1) << 1 | (tl[16 + 2 * r] >> bit & 1) << 2 | (tl[16 + 2 * r + 1] >> bit & 1) << 3;
    return v ? ((e >> 10) & 7) * 16 + v : 0;
}

/* the PPU's view: the tilemap, the parity's two char bases, colour math */
static int preview(int parity, uint8_t *rgb) {
    int b1 = BG1_POOL + (parity ? 32 * OFF : 0), b3 = BG3_POOL + (parity ? 16 * OFF : 0);
    int x, y, bad = 0;
    for (y = 0; y < SH; y++)
        for (x = 0; x < SW; x++) {
            int a = MAP + 2 * ((y >> 3) * 32 + (x >> 3));
            int e = vram[a] | (vram[a + 1] << 8), t = e & 0x3FF, r = y & 7, bit = 7 - (x & 7);
            const uint8_t *c1 = vram + ((b1 + 32 * t) & 0xFFFF), *c3 = vram + ((b3 + 16 * t) & 0xFFFF);
            int m = ((c1[2 * r] >> bit) & 1) | (((c1[2 * r + 1] >> bit) & 1) << 1)
                  | (((c1[16 + 2 * r] >> bit) & 1) << 2) | (((c1[16 + 2 * r + 1] >> bit) & 1) << 3);
            int l = ((c3[2 * r] >> bit) & 1) | (((c3[2 * r + 1] >> bit) & 1) << 1);
            int k, o;
            uint8_t col[3];
            int b2 = b2_pixel(x, y);
            if (opt_fam) {                               /* BG1 - BG3 (BG3's 0: COLDATA; BG1's 0: the backdrop), then INIDISP */
                const uint8_t *mc = opt_skyline && m == 0 ? fam_bdline[y] : FAM_CG1[m], *sc3 = FAM_CG3[l];
                static const uint8_t ZERO3[3] = { 0, 0, 0 };
                if (opt_skyline && opt_skybg2 && m == 0) sc3 = ZERO3;   /* (-skybg2: no colour math) */
                if (opt_skyscreen && m == 0 && fb_body[y][x]) { mc = fb_bodyc[y][x]; sc3 = ZERO3; }   /* (-skyscreen: a body behind the hole; BG2's, out of the math) */
                if (m != fb_e1[y][x] || l != fb_e3[y][x]) bad++;
                for (k = 0; k < 3; k++) { o = mc[k] - sc3[k]; o = o < 0 ? 0 : o; rgb[(y * SW + x) * 3 + k] = (uint8_t)((o * (fam_bright + 1) / 16) * 255 / 31); }
                continue;
            }
            if (m != fb_m[y][x] || l != fb_l[y][x]) bad++;
            if (b2 != fb_b[y][x] && (m == 0 || fb_b[y][x])) bad++;   /* BG2 read back through VRAM where BG1 lets it show */
            if (fb_o[y][x])                              /* the sprite layer over BG1, the light added (palettes 4-7) */
                for (k = 0; k < 3; k++) { o = PAL1[fb_o[y][x]][k] + ADD3[l][k]; col[k] = (uint8_t)(o > 31 ? 31 : o); }
            else if (m == 0 && b2)                       /* BG2 under a transparent BG1: no colour math */
                for (k = 0; k < 3; k++) col[k] = B2PAL[(b2 >> 4) - 3][b2 & 15][k];
            else if (m == 0) col[0] = col[1] = col[2] = 0;      /* the backdrop, black */
            else
                for (k = 0; k < 3; k++) { o = PAL1[m][k] + ADD3[l][k]; col[k] = (uint8_t)(o > 31 ? 31 : o); }
            for (k = 0; k < 3; k++) rgb[(y * SW + x) * 3 + k] = (uint8_t)(col[k] * 255 / 31);
        }
    return bad;
}

/* CGRAM as the SNES loads it (256 B, colours 0-127, BGR555): colour 0 black
 * (the backdrop and the masked side columns), BG3's palette 2 the light
 * (colours 8-11, 8 transparent), BG1's palette 2 the materials (32-47) */
static void fam_cgram(uint8_t *cg);
static void make_cgram(uint8_t *cg) {
    int i;
    if (opt_fam) { fam_cgram(cg); return; }
    memset(cg, 0, 256);
    for (i = 1; i < 4; i++) {
        int v = ADD3[i][0] | ADD3[i][1] << 5 | ADD3[i][2] << 10;
        cg[2 * (PAL * 4 + i)] = (uint8_t)v; cg[2 * (PAL * 4 + i) + 1] = (uint8_t)(v >> 8);
    }
    for (i = 1; i < 16; i++) {
        int v = PAL1[i][0] | PAL1[i][1] << 5 | PAL1[i][2] << 10;
        cg[2 * (PAL * 16 + i)] = (uint8_t)v; cg[2 * (PAL * 16 + i) + 1] = (uint8_t)(v >> 8);
    }
    if (opt_bg2) {                                       /* BG2's palettes 3-5 (colours 48-95): the sun, the moon's halves */
        int p;
        for (p = 0; p < 3; p++)
            for (i = 1; i < 16; i++) {
                int v = B2PAL[p][i][0] | B2PAL[p][i][1] << 5 | B2PAL[p][i][2] << 10, c = (3 + p) * 16 + i;
                cg[2 * c] = (uint8_t)v; cg[2 * c + 1] = (uint8_t)(v >> 8);
            }
    }
}

static void write_cgram(const char *path) {
    uint8_t cg[256];
    FILE *f;
    make_cgram(cg);
    f = fopen(path, "wb");
    if (!f) { fprintf(stderr, "can't write %s\n", path); exit(1); }
    fwrite(cg, 1, sizeof cg, f);
    fclose(f);
}

/* ============================================================ PNG, stored blocks */
static uint32_t crc_tab[256];
static uint32_t crc(uint32_t c, const uint8_t *b, size_t n) {
    size_t i;
    c ^= 0xFFFFFFFFu;
    for (i = 0; i < n; i++) c = crc_tab[(c ^ b[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}
static void be32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static void chunk(FILE *f, const char *ty, const uint8_t *d, uint32_t n) {
    uint8_t h[8], c[4];
    uint32_t k;
    be32(h, n); memcpy(h + 4, ty, 4);
    fwrite(h, 1, 8, f);
    if (n) fwrite(d, 1, n, f);
    k = crc(0, (const uint8_t *)ty, 4);
    k = crc(k, d, n);
    be32(c, k);
    fwrite(c, 1, 4, f);
}
static void write_png(const char *path, const uint8_t *rgb, int w, int h, int sc) {
    int W = w * sc, H = h * sc, x, y, k;
    size_t raw_n = (size_t)H * (1 + W * 3), nb = (raw_n + 65534) / 65535, zn = 2 + raw_n + nb * 5 + 4, zi = 0, ri;
    uint8_t *raw = (uint8_t *)malloc(raw_n), *z = (uint8_t *)malloc(zn), ihdr[13];
    uint32_t s1 = 1, s2 = 0;
    FILE *f;
    for (y = 0; y < H; y++) {
        uint8_t *row = raw + (size_t)y * (1 + W * 3);
        row[0] = 0;
        for (x = 0; x < W; x++)
            for (k = 0; k < 3; k++) row[1 + x * 3 + k] = rgb[((y / sc) * w + x / sc) * 3 + k];
    }
    z[zi++] = 0x78; z[zi++] = 0x01;
    for (ri = 0; ri < raw_n;) {
        size_t n = raw_n - ri > 65535 ? 65535 : raw_n - ri;
        z[zi++] = (uint8_t)(ri + n == raw_n);
        z[zi++] = (uint8_t)n; z[zi++] = (uint8_t)(n >> 8);
        z[zi++] = (uint8_t)~n; z[zi++] = (uint8_t)(~n >> 8);
        memcpy(z + zi, raw + ri, n);
        zi += n; ri += n;
    }
    for (ri = 0; ri < raw_n; ri++) { s1 = (s1 + raw[ri]) % 65521; s2 = (s2 + s1) % 65521; }
    be32(z + zi, (s2 << 16) | s1); zi += 4;
    be32(ihdr, (uint32_t)W); be32(ihdr + 4, (uint32_t)H);
    ihdr[8] = 8; ihdr[9] = 2; ihdr[10] = 0; ihdr[11] = 0; ihdr[12] = 0;
    f = fopen(path, "wb");
    if (!f) { fprintf(stderr, "can't write %s\n", path); exit(1); }
    fwrite("\x89PNG\r\n\x1a\n", 1, 8, f);
    chunk(f, "IHDR", ihdr, 13);
    chunk(f, "IDAT", z, (uint32_t)zi);
    chunk(f, "IEND", NULL, 0);
    fclose(f);
    free(raw); free(z);
}

/* ============================================================ a frame */
static stats band_st[12];                                /* the last frame's passes */
static int band_mask[12], nbands = 0;
/* -adaptive: the passes chosen each frame from the last frame's bin entries a row: rows in the
   order the SNES needs them, grouped while the prediction (plus ADAPT_MARGIN) fits BIN_CAP. A pass
   that overflows anyway is thrown away after its geometry and its rows done one a pass. */
#define BIN_CAP 4250                                     /* bins sized for one row's worst (3,792) and a margin: 6 M9K */
static double ADAPT_MARGIN = 0.3;                        /* -amargin X */
static int opt_adaptive = 0, row_bins_prev[RTY], row_bins_ok = 0;
static long ad_hist[7], ad_retries = 0, ad_over = 0, ad_maxbins = 0;
static int opt_probeband = 0;                            /* -probeband H: count an H-line band renderer's geometry */
static double probe_geo_clocks(const camera *c, int H, double *lead_lines, int parity);
static int ad_frame_retry;                               /* this frame threw a pass away */
static void band_rows_set(int mask) {
    int r, lo = RTY, hi = -1;
    band_rows = mask;
    for (r = 0; r < RTY; r++) if ((mask >> r) & 1) { if (r < lo) lo = r; if (r > hi) hi = r; }
    band_y0 = mask ? lo * RT : 0; band_y1 = mask ? (hi + 1) * RT : 192;
    if (band_y1 > 192) band_y1 = 192;
}
static void stats_add(stats *a, const stats *b) {
    a->gen += b->gen; a->near += b->near; a->clipped += b->clipped; a->back += b->back; a->off += b->off;
    a->drawn += b->drawn; a->bins += b->bins; a->tested += b->tested; a->inside += b->inside; a->written += b->written;
    a->blocks += b->blocks; a->bculled += b->bculled; a->kept += b->kept; a->sram += b->sram; a->verts += b->verts;
    a->stamps += b->stamps; a->sbins += b->sbins; a->bake += b->bake; a->sptest += b->sptest; a->tcols += b->tcols; a->tcbins += b->tcbins;
    if (b->smade > a->smade) a->smade = b->smade;
    if (b->sbytes > a->sbytes) a->sbytes = b->sbytes;
}
/* -tridump: the RTL's step 3a (docs/3d-core.md). Each frame also writes <prefix>.tri, the frame's set-up
   triangles as the back end (raster, Z, shade, dither, encode) takes them, and <prefix>.prec, the record
   the frame is, in the 192hq player's layout (emu/r3d_back.h, which renders a .tri, must equal it; so
   must the core). The triangles are gathered again in one pass (the bands' are the same triangles in
   the same order, each band's culled). The .tri, little-endian:
     [0]    "R3T1"
     [4]    u16 the triangles that draw, [6] u16 the shadow casters, [8] the parity
     [16]   192 B: the sky's light a row (16ths, 0-47; the gradient, no bodies: -nosky)
     [256]  256 B: CGRAM, colours 0-127
     [512]  the triangles, then the casters, 48 B each:
            0 px0, 1 px1, 2 py0, 3 py1 (pixel bounds); 4-21 x0 y0 x1 y1 x2 y2 (Q4, s24);
            22 iz0 (u16); 24 a16, 28 b16 (s32: the Z plane); 32 mw0 (s16); 34 ma16, 38 mb16 (s32: the blend
            plane, or the opacity plane's al0q, aa16, ab16); 42 m | m2 << 4; 43 f; 44 s; 45 a; 46 pat;
            47 terr | shadow << 2 | fine << 4 | mwplane << 5 | aplane << 6
   What the back end doesn't do yet refuses the dump: a triangle with both planes, the light plane
   (-gouraud), -alpersp, the sprite layer, the hero's silhouette, -seabias, the sky's bodies (-nosky).
   Step 3b's input, <prefix>.vtx: the frame's triangle() calls, before the near clip, the projection and
   the setup, which the core does (emu/r3d_back.h's r3v_setup). The header as the .tri's but "R3V1",
   [4] the calls that draw, [6] the casters', [10] u16 haze_k, [12] u16 the focal length x 16; then 41 B
   a call, those that draw first:
     0 the bands its set-up pieces touch (bit b: band b; 0 none: culled, behind, off); 1 terr | shadow << 2
     | fine << 4 | mwplane << 5 | nohaze << 6 (-flatground's land); 2 m | m2 << 4 (merged); 3 f; 4 s, before
     the haze; 5 a; 6 pat; 7 the kind (measuring only, r3d_cost; the core ignores it); 8 + 11 k, vertex k: cx, cy, cz (s24, camera space), w (s16: mw if mwplane,
     else al).
   The band byte stands in for the block cull (the core skips a call outside its band at one byte read);
   the core must draw the same with it ignored. -vtxlean leaves out the calls with none. */
static int opt_tridump = 0, opt_vtxlean = 0;
#define TRI_B 48
/* the families' tables a frame (R3T2, R3F1: after the 512 B header, 2,624 B; emu/r3d_back.h's R3F_*), laid out as
   the core indexes them:
     0   by variant (0 plain, 1 flat: -flatground's land) x 16 + material: BG1's colour for the dark shades (0-3:
         2 x the family, but -skybg2's gray in red's slot) in the low half, for the bright (2 x the family + 1) in the high
     32  the two waters' shade in half steps (materials 1, 2); 34 u16: the materials that take the flat variant
     36  u16 far snow (-farclean K): a pixel whose 1/z is this or less (65535 / K; 0 off) takes its triangle's larger
         share, no dither
     112 sky_off, 120; 256 the dithered sky's level in 16ths by sky_row's row, 320
     576 the shade in 16ths (0-127) by variant x 1024 + material x 64 + light (0-48) */
#define FAMTAB_B 2624
static void famtab_make(uint8_t *fb2) {
    int v2, m2, s2, fam2, mask = 0, far;
    memset(fb2, 0, FAMTAB_B);
    for (v2 = 0; v2 < 2; v2++)
        for (m2 = 0; m2 < 16; m2++) {
            int dark;
            for (s2 = 0; s2 < 49; s2++) fb2[576 + ((v2 * 16 + m2) << 6) + s2] = (uint8_t)fam_v4m(m2, s2, v2, &fam2);
            dark = opt_skybg2 && fam2 == FA_GRAY ? 2 : opt_skybg2 && fam2 == FA_RED ? 2 * FA_ORANGE : 2 * fam2;   /* (-skybg2: gray's dark in red's slot) */
            fb2[v2 * 16 + m2] = (uint8_t)(dark | (2 * fam2 + 1) << 4);
        }
    for (m2 = 1; m2 <= 2; m2++) { int h = 2 * FAM_MAT[m2].lo - ((256 - day_k) * 4 + 128) / 256; fb2[32 + m2 - 1] = (uint8_t)(h < 0 ? 0 : h); }
    for (m2 = 0; m2 < 16; m2++) if (fam_flat_ok(m2)) mask |= 1 << m2;
    fb2[34] = (uint8_t)mask; fb2[35] = (uint8_t)(mask >> 8);
    far = (opt_skybd || opt_skyld) && opt_farclean > 0 ? 65535 / opt_farclean : 0;   /* (1/z x K < 65536) */
    fb2[36] = (uint8_t)far; fb2[37] = (uint8_t)(far >> 8);
    memcpy(fb2 + 112, sky_off, 120);
    for (s2 = 0; s2 < 320; s2++) fb2[256 + s2] = fam_dithU[sky_row[s2] > 48 ? 48 : sky_row[s2]];
}
static void put_le(uint8_t *p, i64 v, int n) { int i; for (i = 0; i < n; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static int fits(i64 v, int bits) { return v >= -((i64)1 << (bits - 1)) && v < ((i64)1 << (bits - 1)); }
/* a screen tile's bytes in a player record: BG1 (32 B) and BG3 (16 B) */
static void prec_at(int parity, int p, int *o1, int *o3) {
    int shared = parity ? p < NSHARE : p >= 512, k = parity ? p - NSHARE : p, s = parity ? p : p - 512;
    if (shared) { *o1 = 24576 + 32 * s; *o3 = 31232 + 16 * s; }
    else if (k < 256) { *o1 = 4096 + 32 * k; *o3 = 16 * k; }
    else { *o1 = 16384 + 32 * (k - 256); *o3 = 12288 + 16 * (k - 256); }
}
static void tridump(const camera *c, int parity, const char *prefix) {
    static uint8_t prec[34816], hd[512];
    stats st;
    char path[512];
    int i, y, p, pass, n[2] = { 0, 0 };
    FILE *f;
    if (opt_sky) { fprintf(stderr, "-tridump: the sky's bodies aren't the back end's yet: add -nosky\n"); exit(1); }
    if (sil_pal >= 0 && sil_mask) { fprintf(stderr, "-tridump: the hero's silhouette isn't the back end's yet\n"); exit(1); }
    if (opt_fam && (!opt_skytab || !opt_noflowpat || !opt_skydith || !opt_nodusk || opt_solid || opt_farlight || opt_skyscreen || opt_sky3 || opt_skyld || opt_split || opt_solidsky)) {
        fprintf(stderr, "-tridump: the colour families in the back end: -fam -skydith -nodusk -skytab -noflowpat (no -solid, -split, -skybd ...)\n"); exit(1);
    }
    if (opt_dither != 1 || opt_dither2 != 1 || !opt_water4 || opt_swf != 4 || opt_swb != 3) {
        fprintf(stderr, "-tridump: the back end has the default dither and shadow window only\n"); exit(1);
    }
    /* the record first: the frame as drawn */
    for (p = 0; p < NTILE; p++) {
        int o1, o3;
        prec_at(parity, p, &o1, &o3);
        memcpy(prec + o1, chr1[p], 32); memcpy(prec + o3, chr3[p], 16);
    }
    make_cgram(prec + 34560);
    snprintf(path, sizeof path, "%s.prec", prefix);
    f = fopen(path, "wb");
    if (!f) { fprintf(stderr, "can't write %s\n", path); exit(1); }
    fwrite(prec, 1, sizeof prec, f);
    fclose(f);
    /* the triangles, gathered again in one pass */
    memset(&st, 0, sizeof st);
    band_rows_set(0); vset_clear(); ntri = 0;
    for (i = 0; i < RTX * RTY; i++) nbin[i] = 0;
    vd_n = 0; vd_on = 1;
    gather(c, &st);
    vd_on = 0;
    {
    /* the .vtx: the same header (R3V1, haze_k at 10, f16 at 12), the triangle() calls, those that
       draw first. The families: R3F1, the tables after the header, the bands 16 lines (bytes 0 and 7) */
    memset(hd, 0, sizeof hd);
    memcpy(hd, opt_fam ? "R3F1" : "R3V1", 4);
    hd[8] = (uint8_t)parity;
    put_le(hd + 10, haze_k, 2); put_le(hd + 12, (i64)opt_focal * 16, 2);
    for (y = 0; y < SH; y++) { int s = sky_shade(y); hd[16 + y] = (uint8_t)(s > 47 ? 47 : s); }
    make_cgram(hd + 256);
    snprintf(path, sizeof path, "%s.vtx", prefix);
    f = fopen(path, "wb");
    if (!f) { fprintf(stderr, "can't write %s\n", path); exit(1); }
    fwrite(hd, 1, sizeof hd, f);
    if (opt_fam) { uint8_t fb2[FAMTAB_B]; famtab_make(fb2); fwrite(fb2, 1, sizeof fb2, f); }
    for (pass = 0; pass < 2; pass++)
        for (i = 0; i < vd_n; i++) {
            const uint8_t *r = vd_buf + (size_t)i * VTX_B;
            if (!((r[1] >> 2) & 3) != !pass) continue;
            if (opt_vtxlean && !r[0] && !(opt_fam && (r[7] & 15))) continue;
            fwrite(r, 1, VTX_B, f);
            n[pass]++;
        }
    fseek(f, 4, SEEK_SET);
    put_le(hd + 4, n[0], 2); put_le(hd + 6, n[1], 2);
    fwrite(hd + 4, 1, 4, f);
    fclose(f);
    }
    n[0] = n[1] = 0;
    memset(hd, 0, sizeof hd);
    memcpy(hd, opt_fam ? "R3T2" : "R3T1", 4);
    hd[8] = (uint8_t)parity;
    for (y = 0; y < SH; y++) { int s = sky_shade(y); hd[16 + y] = (uint8_t)(s > 47 ? 47 : s); }
    make_cgram(hd + 256);
    snprintf(path, sizeof path, "%s.tri", prefix);
    f = fopen(path, "wb");
    if (!f) { fprintf(stderr, "can't write %s\n", path); exit(1); }
    fwrite(hd, 1, sizeof hd, f);
    if (opt_fam) {
        uint8_t fb2[FAMTAB_B];
        famtab_make(fb2);
        fwrite(fb2, 1, sizeof fb2, f);
    }
    for (pass = 0; pass < 2; pass++)
        for (i = 0; i < ntri; i++) {
            const tri *t = &tris[i];
            uint8_t b[TRI_B];
            int k;
            if (!t->shadow != !pass) continue;
            if ((t->aplane && (t->mwplane || opt_alpersp)) || t->gplane || t->m >= 16 || t->m2 >= 16 || (t->sea && opt_seabias)) {
                fprintf(stderr, "-tridump: triangle %d has what the back end doesn't do yet (aplane %d gplane %d m %d sea %d)\n",
                        i, t->aplane, t->gplane, t->m, t->sea && opt_seabias);
                exit(1);
            }
            for (k = 0; k < 3; k++)
                if (!fits(t->x[k], 24) || !fits(t->y[k], 24)) { fprintf(stderr, "-tridump: a vertex past 24 bits\n"); exit(1); }
            if (!fits(t->a16, 32) || !fits(t->b16, 32) || !fits(t->ma16, 32) || !fits(t->mb16, 32) || !fits(t->mw0, 16)
                || t->iz0 < 0 || t->iz0 > 65535) {
                fprintf(stderr, "-tridump: triangle %d's planes past their fields (a16 %lld b16 %lld mw0 %d ma16 %lld mb16 %lld iz0 %d)\n",
                        i, (long long)t->a16, (long long)t->b16, t->mw0, (long long)t->ma16, (long long)t->mb16, t->iz0);
                exit(1);
            }
            memset(b, 0, sizeof b);
            b[0] = (uint8_t)t->px0; b[1] = (uint8_t)t->px1; b[2] = (uint8_t)t->py0; b[3] = (uint8_t)t->py1;
            for (k = 0; k < 3; k++) { put_le(b + 4 + 6 * k, t->x[k], 3); put_le(b + 7 + 6 * k, t->y[k], 3); }
            put_le(b + 22, t->iz0, 2); put_le(b + 24, t->a16, 4); put_le(b + 28, t->b16, 4);
            if (t->aplane && (!fits(t->al0q, 16) || !fits(t->aa16, 32) || !fits(t->ab16, 32))) {
                fprintf(stderr, "-tridump: triangle %d's opacity plane past its fields\n", i); exit(1);
            }
            /* the blend plane, or the opacity plane in its place (never both) */
            put_le(b + 32, t->mwplane ? t->mw0 : t->aplane ? t->al0q : 0, 2);
            put_le(b + 34, t->mwplane ? t->ma16 : t->aplane ? t->aa16 : 0, 4);
            put_le(b + 38, t->mwplane ? t->mb16 : t->aplane ? t->ab16 : 0, 4);
            b[42] = (uint8_t)(t->m | t->m2 << 4); b[43] = t->f; b[44] = t->s; b[45] = t->a; b[46] = t->pat;
            b[47] = (uint8_t)(t->terr | t->shadow << 2 | t->fine << 4 | t->mwplane << 5 | t->aplane << 6);
            fwrite(b, 1, sizeof b, f);
            n[pass]++;
        }
    fseek(f, 4, SEEK_SET);
    put_le(hd + 4, n[0], 2); put_le(hd + 6, n[1], 2);
    fwrite(hd + 4, 1, 4, f);
    fclose(f);
}

/* ---- weather: the 3D core obeys the 65816's commands and nothing else: no zones, no storms of its own. The lever is a
 * kind (0 clear, 1 snow, 2 sand, 3 marble dust) and an intensity (0-16), held until the game sets them again (weather_set,
 * the command block's op 1). Snow: flakes, and a haze over the far ground that grows with the intensity. Sand: dust
 * toward the ground, and streaks. Marble dust: puffs at the walker's feet while the camera moves; its intensity is only
 * on or off. The sky's colour, sun, moon and star globe come from the 65816 (ops 4-7). weather_status() reports the lever for the game; the
 * region is -1 (zones are the 65816's now). -weather K I sets the lever at the start, for tests. Costs: a few hundred
 * pixel writes; the haze and the dust, a hash and a compare a pixel. */
static uint32_t wx_rng = 1;
static uint32_t wx_next(void) { wx_rng ^= wx_rng << 13; wx_rng ^= wx_rng >> 17; wx_rng ^= wx_rng << 5; return wx_rng; }
static int wx_range(int lo, int hi) { return lo + (int)(wx_next() % (uint32_t)(hi - lo + 1)); }
static long wx_frames;
static int wx_kind, wx_I;                        /* the lever: the kind, and the intensity (0-16) */

void weather_set(int kind, int intensity) {      /* the game's lever (op 1): the kind 0-3 (others: clear), the intensity 0-16 */
    wx_kind = kind >= 0 && kind <= 3 ? kind : 0;
    wx_I = intensity < 0 ? 0 : intensity > 16 ? 16 : intensity;
    if (!wx_I) wx_kind = 0;
}

void sky_colour_set(int c15) {                 /* the sky's base colour (op 4): the SNES's BGR555 */
    cmd_sky_rgb[0] = c15 & 31; cmd_sky_rgb[1] = (c15 >> 5) & 31; cmd_sky_rgb[2] = (c15 >> 10) & 31;
    cmd_sky_set = 1;
}
static void cmd_body(double *out, int az, int el) {   /* azimuth (the yaw's convention, 1024ths) and elevation (+ up, 1024ths, to 90) as a world direction */
    double a = az * 2 * M_PI / 1024, e = (el < -256 ? -256 : el > 256 ? 256 : el) * 2 * M_PI / 1024;
    out[0] = sin(a) * cos(e); out[1] = sin(e); out[2] = cos(a) * cos(e);
}
void sun_set(int az, int el) { cmd_body(cmd_sun, az, el); cmd_sun_az = az & 1023; cmd_sun_el = el < -256 ? -256 : el > 256 ? 256 : el; cmd_sun_on = 1; }    /* op 5 */
void moon_set(int az, int el) { cmd_body(cmd_moon, az, el); cmd_moon_az = az & 1023; cmd_moon_el = el < -256 ? -256 : el > 256 ? 256 : el; cmd_moon_on = 1; }  /* op 6 */
void star_set(int ang) { cmd_star_rot = ang & 1023; cmd_star_on = 1; }          /* op 7: the globe's angle, 1024ths */

void weather_status(int *region, int *kind, int *intensity) {
    if (region) *region = -1;
    if (kind) *kind = wx_kind;
    if (intensity) *intensity = wx_I;
}


static void wx_log(const char *what) {
    if (getenv("HX422_WEATHERLOG"))
        fprintf(stderr, "weather: %s (frame %ld)\n", what, wx_frames);
}

/* marble dust (Aegea, kind 3): puffs come up from the ground at the walker's feet, the hero's place on the screen, while
 * the camera moves (a step of 0.1 to 1.2 cells a frame: the hero walks at 0.47 and runs at 0.7, at 20 frames a second;
 * the airship flies at 1.5 and up, so flight is past the window). Each puff rises and
 * spreads, fades over 12-24 frames, and is white (the snow colour, a shade down as it ages). 48 puffs at most. */
#define DUST_N 48
static struct { float x, y, vx, vy; int age, life; } dust[DUST_N];
static double wx_lx, wx_lz;
static int wx_lhave;

static void wx_dust(const camera *c) {
    double cx = c->x / 256.0, cz = c->z / 256.0, dx, dz, sp;
    int i, k, n = 0;
    if (!wx_lhave) { wx_lx = cx; wx_lz = cz; wx_lhave = 1; }
    dx = cx - wx_lx; dz = cz - wx_lz; wx_lx = cx; wx_lz = cz;
    sp = sqrt(dx * dx + dz * dz);
    if (sp > 0.1 && sp < 1.2) { n = (int)(sp * 40) + 1; if (n > 4) n = 4; }
    for (k = 0; k < n; k++) {
        for (i = 0; i < DUST_N && dust[i].life; i++) ;
        if (i == DUST_N) break;
        dust[i].x = SW / 2.0 + wx_range(-6, 6);
        dust[i].y = SH * 0.68;
        dust[i].vx = wx_range(-4, 4) * 0.1f;
        dust[i].vy = -(0.4f + wx_range(0, 6) * 0.1f);
        dust[i].age = 0;
        dust[i].life = wx_range(12, 24);
    }
    for (i = 0; i < DUST_N; i++) {
        int px, py;
        if (!dust[i].life) continue;
        dust[i].x += dust[i].vx; dust[i].y += dust[i].vy;
        dust[i].vx *= 0.96f; dust[i].vy *= 0.97f;
        dust[i].age++;
        if (dust[i].age >= dust[i].life) { dust[i].life = 0; continue; }
        px = (int)dust[i].x; py = (int)dust[i].y;
        if (px < 0 || px + 1 >= SW || py < 0 || py >= SH) { dust[i].life = 0; continue; }
        fb_m[py][px] = 12; fb_l[py][px] = dust[i].age * 2 < dust[i].life ? 3 : 2;
        fb_m[py][px + 1] = 12; fb_l[py][px + 1] = fb_l[py][px];
    }
}

/* the snow: flakes fall in the view around the hero (the picture's centre, a box SNOW_R cells either side and up from
 * the hero's place on the screen). Each falls until the first terrain pixel it meets (in screen space: where the land is
 * seen under it), lies there SNOW_LAND frames and fades out in the fixed dither. A pool of SNOW_N flakes; the storm's
 * count of them falling. Flakes that leave the view are free again. The haze: the far ground, see below. */
#define SNOW_N    160
#define SNOW_LAND 14
#define SNOW_R    56
static struct { double x, y, vy; int st, age; } snowf[SNOW_N];   /* st: 0 free, 1 falling, 2 lying */

static void snow_clear(void) { memset(snowf, 0, sizeof snowf); }

static void wx_snow(int I) {
    int i, x, y, falling = 0, want = 24 + 72 * I / 16, spawned = 0;
    for (i = 0; i < SNOW_N; i++) if (snowf[i].st == 1) falling++;
    for (i = 0; i < SNOW_N && falling < want && spawned < 6; i++)   /* new flakes, at random in the box round the hero */
        if (!snowf[i].st) {
            snowf[i].x = SW / 2.0 + wx_range(-SNOW_R, SNOW_R);
            snowf[i].y = SH * 0.62 - wx_range(0, SNOW_R);
            snowf[i].vy = 0.7 + 0.1 * wx_range(0, 6);
            snowf[i].st = 1; snowf[i].age = 0;
            falling++; spawned++;
        }
    for (i = 0; i < SNOW_N; i++) {
        int xi, yi;
        if (!snowf[i].st) continue;
        xi = (int)lrint(snowf[i].x); yi = (int)snowf[i].y;
        if (snowf[i].st == 2) {                          /* lying: a few frames, fading out in the dither */
            int lv;
            if (++snowf[i].age >= SNOW_LAND) { snowf[i].st = 0; continue; }
            lv = (SNOW_LAND - snowf[i].age) * 16 / SNOW_LAND;
            if (xi >= 0 && xi + 1 < SW && yi >= 0 && yi < SH && BAYER[yi & 3][xi & 3] < lv) {
                fb_m[yi][xi] = 12; fb_l[yi][xi] = 3; fb_m[yi][xi + 1] = 12; fb_l[yi][xi + 1] = 3;
            }
            continue;
        }
        /* falling: down, and a slight drift */
        snowf[i].y += snowf[i].vy;
        snowf[i].x += 0.3 * sin((wx_frames + i) * 0.07);
        xi = (int)lrint(snowf[i].x); yi = (int)snowf[i].y;
        if (xi < 0 || xi + 1 >= SW || yi >= SH) { snowf[i].st = 0; continue; }
        if (yi >= 0 && fb_m[yi][xi] != SKY) {            /* the land: it lies here */
            snowf[i].st = 2; snowf[i].age = 0; snowf[i].y = yi;
            fb_m[yi][xi] = 12; fb_l[yi][xi] = 3; fb_m[yi][xi + 1] = 12; fb_l[yi][xi + 1] = 3;
            continue;
        }
        if (yi >= 0) { fb_m[yi][xi] = 12; fb_l[yi][xi] = 3; fb_m[yi][xi + 1] = 12; fb_l[yi][xi + 1] = 3; }
    }
    /* the haze: the far ground, past 60 cells, whitened by the fixed ordered dither (BAYER). It thickens with the distance
     * and with the storm, and it does not move: a random pattern redrawn each frame crawls like noise, and this settles
     * into fog. */
    for (y = 0; y < SH; y++)
        for (x = 0; x < SW; x++) {
            int d, lv;
            if (fb_m[y][x] == SKY || !fb_iz[y][x]) continue;
            d = 65536 / fb_iz[y][x];
            if (d <= 60) continue;
            lv = (d - 60) * I / 50;                     /* 0 at 60 cells, the whole ground white at 110 in a full storm */
            if (lv > 16) lv = 16;
            if (BAYER[y & 3][x & 3] < lv) { fb_m[y][x] = 12; fb_l[y][x] = 2; }
        }
}

static void wx_sand(int I) {
    int x, y, s, n = 12 + 40 * I / 16;
    /* the dust near the ground: a fixed ordered dither (BAYER), denser toward the bottom, with gusts that roll across it to
     * the right. The dither does not move; the gusts and the streaks do, so the dust reads as wind, not noise. */
    for (y = SH / 3; y < SH; y++) {
        int base = (y - SH / 3) * 16 / (SH - SH / 3);   /* 0 at the top of the band, 15 at the bottom */
        for (x = 0; x < SW; x++) {
            int gust = (int)lrint(4.0 * sin(x * 0.04 - wx_frames * 0.12));   /* -4..4 */
            int lv = (base + gust) * I / 16;
            if (lv > 0 && BAYER[y & 3][x & 3] < lv && fb_m[y][x] != SKY) { fb_m[y][x] = 3; fb_l[y][x] = 3; }
        }
    }
    /* the streaks: dust blown along the wind, left to right: a fixed set of short runs, each moving 2 or 3 pixels a frame */
    for (s = 0; s < n; s++) {
        uint32_t h = (uint32_t)s * 2654435761u + 4242u;
        int y0 = SH / 3 + (int)((h >> 3) % (2 * SH / 3)), len = 24 + (int)((h >> 12) % 40), row;
        int x0 = (int)((h >> 20) % SW) + (int)(wx_frames * (2 + (int)((h >> 26) & 1)));
        int k;
        for (row = y0; row <= y0 + 1 && row < SH; row++)   /* two rows thick: a streak reads at the game's size */
            for (k = 0; k < len; k++) {
                int xx = (x0 + k) % SW;
                if (fb_m[row][xx] != SKY) { fb_m[row][xx] = 3; fb_l[row][xx] = 3; }
            }
    }
}

/* the 3D lines: the 65816 streams a list of segments through the command block: op 10 begins the list in buffer 0 or 1,
 * op 9 pushes a byte into it, op 11 commits it as the list to draw. A segment is 7 bytes: its start (x, z: cells from the
 * camera's cell, signed; h: cells above the ground there), its end (the same), and its colour: the scene's material in
 * bits 0-3, its light (0-3) in bits 4-5. The committed list is drawn every frame until the next commit, each segment where
 * the land does not hide it (the depth buffer). Lightning is such a list, prepared by the 65816 ahead of the strike. */
#define LINE_BYTES 1024
#define LINE_SEG   7
static uint8_t lbuf[2][LINE_BYTES];
static int lpush_to, lpush_n, lact = -1, lact_n;

void line_begin(int b) { lpush_to = b & 1; lpush_n = 0; }
void line_push(int v) { if (lpush_n < LINE_BYTES) lbuf[lpush_to][lpush_n++] = (uint8_t)v; }
void line_commit(void) { lact = lpush_to; lact_n = lpush_n; }

static void line_seg(int x0, int z0, int h0, int x1, int z1, int h1, int col) {   /* (a test's helper: seven pushes) */
    line_push(x0); line_push(z0); line_push(h0); line_push(x1); line_push(z1); line_push(h1); line_push(col);
}

/* a world point on the screen: 0 when it is not in front of the camera; else its pixel and its depth (iz, as the land's) */
static int bolt_screen(const camera *c, double x, double z, i64 h8, int *sx, int *sy, int *iz) {
    vtx v = transform_q(c, (i64)lrint(x * 256.0), (i64)lrint(z * 256.0), h8);
    if (v.cz < ZNEAR) return 0;
    project(&v);
    *sx = (int)(v.x >> 4); *sy = (int)(v.y >> 4); *iz = v.iz;
    return 1;
}

static void bolt_put(int x, int y, int iz, int mat, int lt) {   /* one pixel, unless the land is nearer */
    if (x < 0 || x >= SW || y < 0 || y >= SH) return;
    if (fb_iz[y][x] && iz < (int)fb_iz[y][x]) return;
    fb_m[y][x] = (uint8_t)mat; fb_l[y][x] = (uint8_t)lt;
}

static void line_draw(int x0, int y0, int x1, int y1, int iz0, int iz1, int mat, int lt) {   /* 2 pixels across */
    int k, steps = abs(x1 - x0) > abs(y1 - y0) ? abs(x1 - x0) : abs(y1 - y0);
    if (steps < 1) steps = 1;
    for (k = 0; k <= steps; k++) {
        double t = (double)k / steps;
        int x = (int)lrint(x0 + (x1 - x0) * t), y = (int)lrint(y0 + (y1 - y0) * t), iz = (int)lrint(iz0 + (iz1 - iz0) * t);
        bolt_put(x, y, iz, mat, lt);
        bolt_put(x + 1, y, iz, mat, lt);
    }
}

static void lines_frame(const camera *c) {          /* the committed list: each segment drawn where it is in front */
    int i, n = lact >= 0 ? lact_n / LINE_SEG : 0;
    int cx = (int)floor(c->x / 256.0), cz = (int)floor(c->z / 256.0);
    for (i = 0; i < n; i++) {
        const uint8_t *s = lbuf[lact] + i * LINE_SEG;
        double x0 = cx + (int8_t)s[0] + 0.5, z0 = cz + (int8_t)s[1] + 0.5, x1 = cx + (int8_t)s[3] + 0.5, z1 = cz + (int8_t)s[4] + 0.5;
        i64 h0 = ground8((i64)lrint(x0 * 256.0), (i64)lrint(z0 * 256.0)) + (i64)(s[2] * 256.0 * 256.0 / HS);
        i64 h1 = ground8((i64)lrint(x1 * 256.0), (i64)lrint(z1 * 256.0)) + (i64)(s[5] * 256.0 * 256.0 / HS);
        int sx0, sy0, iz0, sx1, sy1, iz1;
        if (!bolt_screen(c, x0, z0, h0, &sx0, &sy0, &iz0)) continue;
        if (!bolt_screen(c, x1, z1, h1, &sx1, &sy1, &iz1)) continue;
        line_draw(sx0, sy0, sx1, sy1, iz0, iz1, s[6] & 15, (s[6] >> 4) & 3);
    }
}

/* -linetest: a four-point bolt and its ground cross, relative to the camera (a test of the list) */
static void line_test(void) {
    line_begin(0);
    line_seg(12, 7, 60, 11, 9, 45, 0x3C);
    line_seg(11, 9, 45, 9, 9, 30, 0x3C);
    line_seg(9, 9, 30, 11, 12, 15, 0x3C);
    line_seg(11, 12, 15, 10, 10, 0, 0x3C);
    line_seg(8, 10, 0, 12, 10, 0, 0x3C);
    line_seg(10, 8, 0, 10, 12, 0, 0x3C);
    line_commit();
}

static void weather_apply(const camera *c) {        /* the frame's weather, as the game set it */
    wx_frames++;
    if (wx_kind == 1) wx_snow(wx_I);
    else {
        snow_clear();                                  /* no snow: the flakes go */
        if (wx_kind == 2) wx_sand(wx_I);
        else if (wx_kind == 3) wx_dust(c);
    }
    lines_frame(c);
}

/* ---- the palette block: the palette state the per-pixel stage reads, as set_palette and fam_palette leave it, for one
 * time of day (3,763 bytes). The 65816 streams one (or the emulator's -palblock loads one): the frame then skips the palette
 * computation, the pair search included (its result, fam_skyA/B/T, is in the block; fam_O, the search's scratch, is not).
 * -palkeys FILE N writes N of them, the times 1024 * k / N. The skyline, skytile and split options are not in the block. */
#define PALB_BYTES 3763
static int pal_block_on = 0;
static uint8_t pal_block[PALB_BYTES];
static void palb_put(uint8_t **p, const void *src, size_t n) { memcpy(*p, src, n); *p += n; }
static void palb_put_int(uint8_t **p, int v) { (*p)[0] = (uint8_t)(v & 255); (*p)[1] = (uint8_t)((v >> 8) & 255); *p += 2; }
static int palb_get_int(const uint8_t **p) { int v = (*p)[0] | ((*p)[1] << 8); if (v & 0x8000) v -= 0x10000; *p += 2; return v; }
static void palb_pack(uint8_t *buf) {
    uint8_t *p = buf;
    palb_put(&p, PAL1, sizeof PAL1); palb_put(&p, ADD3, sizeof ADD3);
    palb_put(&p, FAM_CG1, sizeof FAM_CG1); palb_put(&p, FAM_CG3, sizeof FAM_CG3);
    palb_put_int(&p, fam_bright); palb_put_int(&p, fam_sky); palb_put_int(&p, fam_skyhi);
    palb_put(&p, fam_skyA, sizeof fam_skyA); palb_put(&p, fam_skyB, sizeof fam_skyB); palb_put(&p, fam_skyT, sizeof fam_skyT);
    palb_put(&p, fam_dithU, sizeof fam_dithU);
    palb_put(&p, fam_scrA, sizeof fam_scrA); palb_put(&p, &fam_scrB, 1); palb_put(&p, fam_scrT, sizeof fam_scrT);
    palb_put_int(&p, fam_sky3j); palb_put_int(&p, fam_b2vofs); palb_put(&p, fam_b2col, sizeof fam_b2col);
    palb_put(&p, fam_dA, sizeof fam_dA); palb_put(&p, fam_dB, sizeof fam_dB); palb_put(&p, fam_dT, sizeof fam_dT); palb_put(&p, fam_dok, sizeof fam_dok);
    palb_put_int(&p, day_k); palb_put_int(&p, haze_k); palb_put_int(&p, sun_gain); palb_put_int(&p, sun_warm);
    if (p - buf != PALB_BYTES) { fprintf(stderr, "palette block: %d bytes, not %d\n", (int)(p - buf), PALB_BYTES); exit(1); }
}
static void palb_apply(void) {                       /* the block into the palette state: the frame's palette */
    const uint8_t *p = pal_block;
    memcpy(PAL1, p, sizeof PAL1); p += sizeof PAL1;
    memcpy(ADD3, p, sizeof ADD3); p += sizeof ADD3;
    memcpy(FAM_CG1, p, sizeof FAM_CG1); p += sizeof FAM_CG1;
    memcpy(FAM_CG3, p, sizeof FAM_CG3); p += sizeof FAM_CG3;
    fam_bright = palb_get_int(&p); fam_sky = palb_get_int(&p); fam_skyhi = palb_get_int(&p);
    memcpy(fam_skyA, p, sizeof fam_skyA); p += sizeof fam_skyA;
    memcpy(fam_skyB, p, sizeof fam_skyB); p += sizeof fam_skyB;
    memcpy(fam_skyT, p, sizeof fam_skyT); p += sizeof fam_skyT;
    memcpy(fam_dithU, p, sizeof fam_dithU); p += sizeof fam_dithU;
    memcpy(fam_scrA, p, sizeof fam_scrA); p += sizeof fam_scrA;
    fam_scrB = p[0]; p += 1;
    memcpy(fam_scrT, p, sizeof fam_scrT); p += sizeof fam_scrT;
    fam_sky3j = palb_get_int(&p); fam_b2vofs = palb_get_int(&p);
    memcpy(fam_b2col, p, sizeof fam_b2col); p += sizeof fam_b2col;
    memcpy(fam_dA, p, sizeof fam_dA); p += sizeof fam_dA;
    memcpy(fam_dB, p, sizeof fam_dB); p += sizeof fam_dB;
    memcpy(fam_dT, p, sizeof fam_dT); p += sizeof fam_dT;
    memcpy(fam_dok, p, sizeof fam_dok); p += sizeof fam_dok;
    day_k = palb_get_int(&p); haze_k = palb_get_int(&p); sun_gain = palb_get_int(&p); sun_warm = palb_get_int(&p);
}
static void palkeys_write(const char *path, int n) {  /* N blocks, the times 1024 * k / N (the palette computed for each) */
    FILE *f = fopen(path, "wb");
    uint8_t buf[PALB_BYTES];
    int k, saved_tod = sun_tod, saved_sun = opt_sun, saved_frac = sun_frac;
    if (!f) { fprintf(stderr, "can't write %s\n", path); exit(1); }
    opt_sun = 1;
    for (k = 0; k < n; k++) {
        sun_tod = (int)((long)k * 1024 / n); sun_frac = 0;
        set_palette(0);
        fam_palette();
        palb_pack(buf);
        fwrite(buf, 1, PALB_BYTES, f);
    }
    sun_tod = saved_tod; sun_frac = saved_frac; opt_sun = saved_sun;
    fclose(f);
}
static int palblock_load(const char *path, int k) {   /* keyframe k of a file written by -palkeys (-palblock FILE K) */
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    if (fseek(f, (long)k * PALB_BYTES, SEEK_SET) != 0 || fread(pal_block, 1, PALB_BYTES, f) != PALB_BYTES) { fclose(f); return 0; }
    fclose(f);
    pal_block_on = 1;
    return 1;
}
/* the frame's palette, after the gather's: the family palette computed, unless a block gave it */
static void palette_now(void) {
    if (!opt_fam) return;
    if (!pal_block_on) fam_palette();
    fam_resolve();
}

static stats frame(const camera *c, int parity, int prev_parity, const char *prefix) {
    static uint8_t rec[REC_BYTES], rgb[SW * SH * 3];
    stats st;
    char path[512];
    int i, n, bad;
    FILE *f;
    memset(&st, 0, sizeof st);
    if (opt_bands) {
        /* the bands in the order the SNES takes them: even frames rows 0-2 (TV frame 1), 3-4 (2), 5
           (3's window); odd frames 1-3, 4-5, 0 */
        /* -bands: 3 (the delivery's thirds) or -bands6: one a render row, in the order needed */
        static const int MASK3[2][3] = { { 0x07, 0x18, 0x20 }, { 0x0E, 0x30, 0x01 } };
        static const int MASK6[2][6] = { { 0x01, 0x02, 0x04, 0x08, 0x10, 0x20 }, { 0x02, 0x04, 0x08, 0x10, 0x20, 0x01 } };
        int k, groups[6], ng = 0;
        ad_frame_retry = 0;
        memset(tile_tested, 0, sizeof tile_tested);
        if (opt_adaptive) {                                /* group the rows by the last frame's counts */
            int j, acc = 0, cur = 0;
            for (j = 0; j < 6; j++) {
                int row = parity & 1 ? (j + 1) % 6 : j, pred = row_bins_ok ? row_bins_prev[row] : BIN_CAP;
                int brk = (parity & 1) && row == 0;      /* (odd: row 0 is last and apart, not joined to 5) */
                if (cur && (brk || (acc + pred) * (1 + ADAPT_MARGIN) > BIN_CAP)) { groups[ng++] = cur; cur = 0; acc = 0; }
                cur |= 1 << row; acc += pred;
            }
            if (cur) groups[ng++] = cur;
        } else {
            ng = opt_bands;
            for (k = 0; k < ng; k++) groups[k] = ng == 6 ? MASK6[parity & 1][k] : MASK3[parity & 1][k];
        }
        nbands = 0;
        for (k = 0; k < ng; k++) {
            forest_reads = (k == 0);                 /* the frame's first pass reads the forest; the others share it */
            int tries[8], nt = 0, t, r;
            tries[nt++] = groups[k];
            for (t = 0; t < nt; t++) {
                stats *b = &band_st[nbands];
                long nb_sum = 0;
                memset(b, 0, sizeof *b);
                band_rows_set(tries[t]);
                vset_clear();
                ntri = 0;
                for (i = 0; i < RTX * RTY; i++) nbin[i] = 0;
                gather(c, b);
                for (i = 0; i < RTX * RTY; i++) nb_sum += nbin[i];
                if (opt_adaptive && nb_sum > BIN_CAP) {
                    int single = !(tries[t] & (tries[t] - 1));
                    if (!single) {
                        /* overflowed: the pass stops when the bins fill (about BIN_CAP / its entries of the
                           way through its geometry), then its rows go one a pass */
                        double fr = (double)BIN_CAP / nb_sum;
                        b->gen = (long)(b->gen * fr); b->drawn = (long)(b->drawn * fr); b->blocks = (long)(b->blocks * fr);
                        b->sram = (long)(b->sram * fr); b->bins = BIN_CAP; b->kept = 0; b->tested = 0;
                        band_mask[nbands++] = 0;
                        stats_add(&st, b); ad_retries++; ad_frame_retry = 1;
                        for (r = 0; r < RTY; r++) if ((tries[t] >> r) & 1) tries[nt++] = 1 << r;
                        if ((parity & 1) && (tries[t] & 1)) {   /* keep the need order: row 0 last on odd frames */
                            int q, z0 = -1;
                            for (q = t + 1; q < nt; q++) if (tries[q] == 1) z0 = q;
                            if (z0 >= 0) { for (q = z0; q < nt - 1; q++) tries[q] = tries[q + 1]; tries[nt - 1] = 1; }
                        }
                        continue;
                    }
                    ad_over++;                           /* one row past the cap: the core would drop triangles */
                }
                if (nb_sum > ad_maxbins) ad_maxbins = nb_sum;
                for (r = 0; r < RTY; r++) {
                    long rb = 0;
                    if (!((tries[t] >> r) & 1)) continue;
                    for (i = r * RTX; i < r * RTX + RTX; i++) rb += nbin[i];
                    row_bins_prev[r] = (int)rb;
                }
                raster(b);
                band_mask[nbands++] = tries[t];
                stats_add(&st, b);
            }
        }
        forest_reads = 1;
        row_bins_ok = 1;
        if (opt_adaptive) { int np = 0; for (k = 0; k < nbands; k++) np += band_mask[k] != 0; ad_hist[np > 6 ? 6 : np]++; }
        band_rows_set(0);
    } else {
        vset_clear();
        ntri = 0;
        for (i = 0; i < RTX * RTY; i++) nbin[i] = 0;
        gather(c, &st);
        raster(&st);
    }
    silhouette();
    {   /* holes, a crack's signature: sky with ground both sides and ground above
           it in its column (a one-pixel notch in the skyline has only sky above) */
        int x, y, k, ground_above;
        for (y = 1; y < SH - 1; y++)
            for (x = 1; x < SW - 1; x++)
                /* a crack: sky with the ground (not scenery: the notch between two pines' tips on a far
                   skyline is no crack) both sides */
                if (!fb_cov[y][x] && (((fb_cov[y][x - 1] & 1) && (fb_cov[y][x + 1] & 1)) || ((fb_cov[y - 1][x] & 1) && (fb_cov[y + 1][x] & 1)))) {
                    for (k = 0, ground_above = 0; k < y; k++) ground_above |= (fb_cov[k][x] & 1) != 0;
                    st.holes += ground_above;
                }
        if (getenv("HOLEDIR") && st.holes) {             /* (diagnosis) the picture, the holes magenta */
            static uint8_t img[SW * SH * 3];
            char p[600];
            const char *base = strrchr(prefix, '/');
            for (y = 0; y < SH; y++)
                for (x = 0; x < SW; x++)
                    for (k = 0; k < 3; k++) {
                        int hole = !fb_cov[y][x] && y > 0 && y < SH - 1 && x > 0 && x < SW - 1 &&
                                   (((fb_cov[y][x - 1] & 1) && (fb_cov[y][x + 1] & 1)) || ((fb_cov[y - 1][x] & 1) && (fb_cov[y + 1][x] & 1)));
                        int o = PAL1[fb_m[y][x]][k] + ADD3[fb_l[y][x]][k];
                        img[(y * SW + x) * 3 + k] = hole ? (k == 1 ? 0 : 255) : (uint8_t)((o > 31 ? 31 : o) * 255 / 31);
                    }
            snprintf(p, sizeof p, "%s/hole_%s.png", getenv("HOLEDIR"), base ? base + 1 : prefix);
            write_png(p, img, SW, SH, 3);
        }
    }
    sky_fill();
    weather_apply(c);                                 /* snow storms and sandstorms, in the map's weather regions */
    palette_now();
    encode();
    n = record(parity, rec, prev_parity);
    bad = preview(parity, rgb);
    if (n != REC_BYTES || bad) { fprintf(stderr, "layout round trip: %d bytes, %d pixels differ\n", n, bad); exit(1); }
    if (opt_split) split_rgb(rgb);                       /* (the preview as the SNES shows -split) */
    snprintf(path, sizeof path, "%s.rec", prefix);
    f = fopen(path, "wb");
    if (!f) { fprintf(stderr, "can't write %s\n", path); exit(1); }
    fwrite(rec, 1, (size_t)n, f);
    fclose(f);
    if (opt_skytiles) {                                  /* -skytiles: what BG2 shows by row, and its VOFS */
        uint8_t bd[2 * SH + 2];
        int yy;
        for (yy = 0; yy < SH; yy++) {
            int v = fam_bdline[yy][0] | fam_bdline[yy][1] << 5 | fam_bdline[yy][2] << 10;
            bd[2 * yy] = (uint8_t)v; bd[2 * yy + 1] = (uint8_t)(v >> 8);
        }
        bd[2 * SH] = (uint8_t)fam_b2vofs; bd[2 * SH + 1] = 0;
        snprintf(path, sizeof path, "%s.b2r", prefix);
        f = fopen(path, "wb");
        if (!f) { fprintf(stderr, "can't write %s\n", path); exit(1); }
        fwrite(bd, 1, sizeof bd, f);
        fclose(f);
    }
    else if (opt_skyline) {                              /* -skyline: the backdrop's line table */
        uint8_t bd[2 * SH];
        int yy;
        for (yy = 0; yy < SH; yy++) {
            int v = fam_bdline[yy][0] | fam_bdline[yy][1] << 5 | fam_bdline[yy][2] << 10;
            bd[2 * yy] = (uint8_t)v; bd[2 * yy + 1] = (uint8_t)(v >> 8);
        }
        snprintf(path, sizeof path, "%s.bd", prefix);
        f = fopen(path, "wb");
        if (!f) { fprintf(stderr, "can't write %s\n", path); exit(1); }
        fwrite(bd, 1, sizeof bd, f);
        fclose(f);
    }
    snprintf(path, sizeof path, "%s.png", prefix);
    write_png(path, rgb, SW, SH, opt_scale);
    if (opt_tridump) tridump(c, parity, prefix);
    if (opt_frontdump) tin_front_dump(c, prefix);
    return st;
}

/* the FPGA's clocks for a frame, by the doc's estimate: setup 16 a
 * triangle, a pixel tested a clock, 3 bytes a vertex fetched at 5 clocks,
 * the record written at 5 clocks a byte */
static long clocks(const stats *s) { return 16 * s->drawn + s->tested + 5 * 3 * (s->gen / 2 + s->gen / 4) + 5L * REC_BYTES + 12 * s->blocks + 5 * s->sram + 31 * s->stamps + 16 * s->sbins + s->bake + 46 * s->tcols + 16 * s->tcbins; }   /* (a trunk column: two vertices, a set-up) */   /* (a stamp: one vertex, a set-up; its bin entries; its pixels in tested) */
/* the second bus a frame: the renderer's reads (3 B a vertex, about 3/4 of a vertex a triangle generated,
   and the extra) and its writes (the frame record) */
static long sram_read(const stats *s) { return 3L * (s->gen / 2 + s->gen / 4) + s->sram; }

/* ---- when the frame is needed: the delivery's timeline ----
 * In lines from the first shown line of the cycle's first TV frame (63.56
 * us a line, 262 a TV frame: 192 shown, then the ~70-line blanked window).
 * The runs, in order: S0 (siphon, frame 1's shown lines, 24 B a line), V1
 * (the window after, ~165 B a line), S1, V2, S2 (empty), V0 (the window
 * after frame 3: the shared slots, BG1 then BG3), the flip at line 786. A
 * render tile (4 x 4 SNES tiles) is needed when the first byte of any of
 * its SNES tiles is read, less MARGIN_LINES (the port reads ahead). How
 * long before line 0 the camera must be in, for two orders of work:
 *   whole: transform and bin, every tile, then the frame is ready;
 *   ordered: transform and bin, then the tiles in the order they're needed.
 * The work: transform, setup and the blocks first (geometry), then a tile
 * is its pixels tested and its 16 SNES tiles encoded (48 B at 5 clocks). */
#define LINE_US 63.556
#define MARGIN_LINES 4
static void sched(const stats *s, int parity, double *lead_whole, double *lead_ordered) {
    double need[RTX * RTY], cost[RTX * RTY], geo, total, t, clk_line = LINE_US * 96.0, mn = 1e9, worst = -1e9;
    int n, i, j, ord[RTX * RTY];
    for (i = 0; i < RTX * RTY; i++) need[i] = 1e9;
    for (n = 0; n < NTILE; n++) {
        int shared = parity ? n < NSHARE : n >= 512, b = ((n / TCOL) / 4) * RTX + (n % TCOL) / 4;
        double l1, l3, l;
        if (shared) {
            int k = parity ? n : n - 512;
            l1 = 716 + k * 32 / 165.0;
            l3 = 716 + NSHARE * 32 / 165.0 + k * 16 / 165.0;
        } else {
            int k = parity ? n - NSHARE : n;
            if (k < 256) { l3 = k * 16 / 24.0; l1 = 192 + k * 32 / 165.0; }
            else { l3 = 262 + (k - 256) * 16 / 24.0; l1 = 454 + (k - 256) * 32 / 165.0; }
        }
        l = (l1 < l3 ? l1 : l3) - MARGIN_LINES;
        if (l < need[b]) need[b] = l;
    }
    geo = 16.0 * s->drawn + 15.0 * (s->gen / 2 + s->gen / 4) + 12.0 * s->blocks + 5.0 * s->sram;
    total = geo;
    for (i = 0; i < RTX * RTY; i++) {
        cost[i] = tile_tested[i] + (i % RTX == RTX - 1 ? 8 : 16) * 48 * 5.0;   /* the last column is half a tile */
        total += cost[i];
        if (need[i] < mn) mn = need[i];
        ord[i] = i;
    }
    *lead_whole = total / clk_line - mn;
    for (i = 1; i < RTX * RTY; i++)                       /* by need */
        for (j = i; j > 0 && need[ord[j]] < need[ord[j - 1]]; j--) { int x = ord[j]; ord[j] = ord[j - 1]; ord[j - 1] = x; }
    t = geo;
    for (i = 0; i < RTX * RTY; i++) {
        t += cost[ord[i]];
        if (t / clk_line - need[ord[i]] > worst) worst = t / clk_line - need[ord[i]];
    }
    *lead_ordered = worst;
}
/* the bands' timing: band k is done when the passes so far are (each its geometry again, then its
   tiles); the camera must arrive early enough that every band is done by the first moment any of its
   tiles is needed. The lead, in lines before line 0, is the worst of the three. */
static double sched_bands(int parity) {
    double need[RTX * RTY], cum = 0, worst = -1e9, clk_line = LINE_US * 96.0;
    int n, k, i;
    for (i = 0; i < RTX * RTY; i++) need[i] = 1e9;
    for (n = 0; n < NTILE; n++) {                        /* (as sched) */
        int shared = parity ? n < NSHARE : n >= 512, b = ((n / TCOL) / 4) * RTX + (n % TCOL) / 4;
        double l1, l3, l;
        if (shared) {
            int kk = parity ? n : n - 512;
            l1 = 716 + kk * 32 / 165.0;
            l3 = 716 + NSHARE * 32 / 165.0 + kk * 16 / 165.0;
        } else {
            int kk = parity ? n - NSHARE : n;
            if (kk < 256) { l3 = kk * 16 / 24.0; l1 = 192 + kk * 32 / 165.0; }
            else { l3 = 262 + (kk - 256) * 16 / 24.0; l1 = 454 + (kk - 256) * 32 / 165.0; }
        }
        l = (l1 < l3 ? l1 : l3) - MARGIN_LINES;
        if (l < need[b]) need[b] = l;
    }
    for (k = 0; k < nbands; k++) {                       /* a band: its geometry, then its tiles in the order needed */
        const stats *s = &band_st[k];
        int ord[RTX * RTY], no = 0, j;
        cum += 16.0 * s->drawn + 15.0 * (s->gen / 2 + s->gen / 4) + 12.0 * s->blocks + 5.0 * s->sram;
        for (i = 0; i < RTX * RTY; i++) if ((band_mask[k] >> (i / RTX)) & 1) ord[no++] = i;
        for (i = 1; i < no; i++)
            for (j = i; j > 0 && need[ord[j]] < need[ord[j - 1]]; j--) { int x = ord[j]; ord[j] = ord[j - 1]; ord[j - 1] = x; }
        if (opt_bandr)                                   /* the band renderer: every pixel of the band drawn before a tile is final */
            for (i = 0; i < no; i++) cum += tile_tested[ord[i]];
        for (i = 0; i < no; i++) {
            cum += (opt_bandr ? 0 : tile_tested[ord[i]]) + (ord[i] % RTX == RTX - 1 ? 8 : 16) * 48 * 5.0;
            if (cum / clk_line - need[ord[i]] > worst) worst = cum / clk_line - need[ord[i]];
        }
    }
    return worst;
}
/* A band renderer: a Z and colour buffer for H lines on chip, no bins and no triangle or vertex
   store; each band a pass that streams the geometry (culled to its lines) and rasters each triangle
   as it comes, then encodes its tiles. Here only its geometry is counted (gather into a scratch
   pass, nothing kept); its pixels are the frame's, a band's share of tile_tested. The lead: the
   bands in the order the SNES needs them (the render rows' order, top half first), each done when
   all the passes before it are; it must be done by its first tile's need. */
static double probe_geo_clocks(const camera *c, int H, double *lead_lines, int parity) {
    int nbnd = 192 / H, k, i, save_rows = band_rows, save_y0 = band_y0, save_y1 = band_y1;
    double total = 0, cum = 0, worst = -1e9, clk_line = LINE_US * 96.0, need[RTX * RTY];
    static long save_tt[RTX * RTY];
    int order[12], no = 0;
    memcpy(save_tt, tile_tested, sizeof save_tt);
    for (i = 0; i < RTX * RTY; i++) need[i] = 1e9;
    {   /* the tiles' needs, as sched */
        int n;
        for (n = 0; n < NTILE; n++) {
            int shared = parity ? n < NSHARE : n >= 512, b = ((n / TCOL) / 4) * RTX + (n % TCOL) / 4;
            double l1, l3, l;
            if (shared) {
                int kk = parity ? n : n - 512;
                l1 = 716 + kk * 32 / 165.0;
                l3 = 716 + NSHARE * 32 / 165.0 + kk * 16 / 165.0;
            } else {
                int kk = parity ? n - NSHARE : n;
                if (kk < 256) { l3 = kk * 16 / 24.0; l1 = 192 + kk * 32 / 165.0; }
                else { l3 = 262 + (kk - 256) * 16 / 24.0; l1 = 454 + (kk - 256) * 32 / 165.0; }
            }
            l = (l1 < l3 ? l1 : l3) - MARGIN_LINES;
            if (l < need[b]) need[b] = l;
        }
    }
    for (k = 0; k < nbnd; k++) {                         /* the bands in need order: rows' order, within a row top first */
        int row = (k * H) / RT, j;
        (void)j;
        order[no++] = k;
        (void)row;
    }
    if (parity & 1) {                                    /* odd: row 0's bands go last */
        int per = RT / H < 1 ? 1 : RT / H, m;
        int tmp[12], nt = 0;
        for (m = per; m < nbnd; m++) tmp[nt++] = m;
        for (m = 0; m < per; m++) tmp[nt++] = m;
        for (m = 0; m < nbnd; m++) order[m] = tmp[m];
    }
    for (k = 0; k < nbnd; k++) {
        stats b;
        int bi = order[k], y0 = bi * H, y1 = y0 + H, row = y0 / RT, t;
        double geo, mn = 1e9;
        memset(&b, 0, sizeof b);
        band_rows = 1 << row; band_y0 = y0; band_y1 = y1;
        vset_clear();
        ntri = 0;
        for (i = 0; i < RTX * RTY; i++) nbin[i] = 0;
        gather(c, &b);
        geo = 16.0 * b.drawn + 15.0 * (b.gen / 2 + b.gen / 4) + 12.0 * b.blocks + 5.0 * b.sram;
        total += geo;
        cum += geo;
        for (t = row * RTX; t < row * RTX + RTX; t++) {   /* its pixels: its share of the row's, then its tiles encoded */
            cum += save_tt[t] * (double)H / RT + (t % RTX == RTX - 1 ? 8 : 16) * 48 * 5.0 * H / RT;
            if (need[t] < mn) mn = need[t];
        }
        if (cum / clk_line - mn > worst) worst = cum / clk_line - mn;
    }
    band_rows = save_rows; band_y0 = save_y0; band_y1 = save_y1;
    memcpy(tile_tested, save_tt, sizeof save_tt);
    *lead_lines = worst;
    return total;
}
/* (a block's test: 2 bytes fetched, 8 corners through the pipelined rotation, the compares: ~12) */

static void report(const char *what, const stats *s) {
    long c = clocks(s);
    printf("%s: %ld triangles, %ld drawn (%ld clipped; %ld behind, %ld back, %ld off), %ld bin entries, "
           "%ld pixels tested, %ld inside, %ld written (%.2fx overdraw), %ld holes; ~%ld clocks, %.2f ms at 96 MHz\n",
           what, s->gen, s->drawn, s->clipped, s->near, s->back, s->off, s->bins, s->tested, s->inside, s->written,
           (double)s->written / (SW * SH), s->holes, c, c / 96000.0);
    if (opt_trunkcol) printf("  trunk columns: %ld, %ld bin entries\n", s->tcols, s->tcbins);
    if (opt_treestamp > 0 && getenv("R3D_STAMPHIST")) {   /* (measuring: the pines a stamp each key, so far) */
        FILE *hf = fopen(getenv("R3D_STAMPHIST"), "w");
        int h, ai, ti, ei;
        for (h = 0; hf && h <= ST_H; h++) for (ai = 0; ai < ST_NA; ai++) for (ti = 0; ti < ST_NT; ti++) for (ei = 0; ei < ST_NE; ei++)
            if (stamps_hist[h][ai][ti][ei]) fprintf(hf, "%d %d %d %d %ld\n", h, ai, ti, ei, stamps_hist[h][ai][ti][ei]);
        if (hf) fclose(hf);
    }
    if (opt_treestamp > 0)
        printf("  stamps: %ld pines as stamps, %ld bin entries, %ld pixels drawn over; the set %ld stamps (%ld bytes; used so far %ld, %ld bytes)\n", s->stamps, s->sbins, s->sptest, s->smade, s->sbytes, stamps_used, stamps_ubytes);
    if (opt_treesmall > 0)
        printf("  small pictures so far (-treesmall %d): %ld pines; by their rows 1-8: %ld %ld %ld %ld %ld %ld %ld %ld\n", opt_treesmall, small_trees,
               small_hist[1], small_hist[2], small_hist[3], small_hist[4], small_hist[5], small_hist[6], small_hist[7], small_hist[8]);
}

static void init(void) {
    int i;
    uint32_t k, c;
    for (i = 0; i < 1024; i++) SIN[i] = (int16_t)lrint(sin(i * 2 * M_PI / 1024) * 16384);
    for (i = 0; i < 512; i++) RTAB[i] = (uint16_t)((1u << 20) / (512u + (unsigned)i));
    for (i = 0; i < 1024; i++) NRM[i] = (uint16_t)lrint(16384.0 / sqrt(1.0 + i / 16.0));
    if (opt_merge) {                                      /* dark forest (2,6,3) and dark rock (8,8,8): one dark moss */
        static const uint8_t DARK[3] = { 4, 7, 4 };
        memcpy(PAL1_DAY[8], DARK, 3);
    }
    if (opt_canopy) {                                     /* the forests' green: deeper and bluer than the grass's */
        static const uint8_t CANOPY[3] = { 2, 8, 6 };
        memcpy(PAL1_DAY[7], CANOPY, 3);
    }
    sun_tod = opt_time;
    set_palette(0);
    for (k = 0; k < 256; k++) { c = k; for (i = 0; i < 8; i++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1; crc_tab[k] = c; }
    bake();
    despeckle();
    matedit_load();
    patch_apply_pending();
    if (opt_cliffadd) { cliff_parse(opt_cliffadd); cliff_tiles(); if (opt_cliffraise > 0) cliff_raise(&cliffs[ncliff - 1], opt_cliffraise, opt_cliffw); }
    flow_bake_all();                                     /* where the water and the lava run */
    if (getenv("FLOWDBG")) { flow_dbg = 1; atexit(flow_dir_print); }
    lod_maps();
    cull_maps();
    nudge_classes();
    mix_maps();
    nudge_bake();
    if (opt_nudge) nudge_bounds();
    if (opt_tin) tin_build();
    cloud_map();
    build_meshes();
    tilemap();
}

/* ---- test: clipping against a ray-cast ground truth ----
 * Random triangles in camera space, each across the near plane, through
 * the model's clip, setup and raster into a mask; and, per pixel, a ray in
 * doubles through the unclipped triangle, covered if it hits at z >= ZNEAR.
 * The masks may differ only by edge rounding. Both windings are tried
 * (one is culled), so facing doesn't matter. */
static int ray_hit(const vtx *a, const vtx *b, const vtx *c, double dx, double dy) {
    double e1[3] = { (double)(b->cx - a->cx), (double)(b->cy - a->cy), (double)(b->cz - a->cz) };
    double e2[3] = { (double)(c->cx - a->cx), (double)(c->cy - a->cy), (double)(c->cz - a->cz) };
    double d[3] = { dx, dy, 1.0 }, o[3] = { -(double)a->cx, -(double)a->cy, -(double)a->cz };
    double pv[3], qv[3], det, u, v, t;
    pv[0] = d[1] * e2[2] - d[2] * e2[1]; pv[1] = d[2] * e2[0] - d[0] * e2[2]; pv[2] = d[0] * e2[1] - d[1] * e2[0];
    det = e1[0] * pv[0] + e1[1] * pv[1] + e1[2] * pv[2];
    if (fabs(det) < 1e-9) return 0;
    u = (o[0] * pv[0] + o[1] * pv[1] + o[2] * pv[2]) / det;
    if (u < 0 || u > 1) return 0;
    qv[0] = o[1] * e1[2] - o[2] * e1[1]; qv[1] = o[2] * e1[0] - o[0] * e1[2]; qv[2] = o[0] * e1[1] - o[1] * e1[0];
    v = (d[0] * qv[0] + d[1] * qv[1] + d[2] * qv[2]) / det;
    if (v < 0 || u + v > 1) return 0;
    t = (e2[0] * qv[0] + e2[1] * qv[1] + e2[2] * qv[2]) / det;
    return t >= ZNEAR;                                   /* the hit's z is t: d has z = 1 */
}

static int test_clip(int n) {
    static uint8_t got[SH][SW];
    long ref_px = 0, diff = 0, worst = 0, k;
    uint32_t r = 12345;
    stats st;
    int i, x, y, w;
#define RND(lo, hi) ((r = r * 1103515245u + 12345u), (lo) + (int)((r >> 8) % (uint32_t)((hi) - (lo) + 1)))
    for (i = 0; i < n; i++) {
        vtx v[3];
        long tri_diff = 0, tri_ref = 0;
        int in;
        do {
            for (k = 0; k < 3; k++) {
                v[k].cz = RND(-600, 2400); v[k].al = 4096;
                v[k].cx = (i64)RND(-1000, 1000) * (v[k].cz > 300 ? v[k].cz : 300) / 900;
                v[k].cy = (i64)RND(-800, 800) * (v[k].cz > 300 ? v[k].cz : 300) / 900;
            }
            in = (v[0].cz >= ZNEAR) + (v[1].cz >= ZNEAR) + (v[2].cz >= ZNEAR);
        } while (in == 0 || in == 3);
        memset(got, 0, sizeof got);
        memset(&st, 0, sizeof st);
        for (w = 0; w < 2; w++) {
            int t0 = ntri, t;
            if (w == 0) triangle(&v[0], &v[1], &v[2], 1, 0, &st);
            else        triangle(&v[0], &v[2], &v[1], 1, 0, &st);
            for (t = t0; t < ntri; t++)
                for (y = tris[t].py0; y <= tris[t].py1; y++)
                    for (x = tris[t].px0; x <= tris[t].px1; x++)
                        if (inside(&tris[t], (i64)x * 16 + 8, (i64)y * 16 + 8)) got[y][x] = 1;
            ntri = t0;                                   /* the bins aren't used here */
        }
        for (y = 0; y < SH; y++)
            for (x = 0; x < SW; x++) {
                double dx = (x + 0.5 - 120) / opt_focal, dy = (96 - (y + 0.5)) / opt_focal;
                int ref = ray_hit(&v[0], &v[1], &v[2], dx, dy);
                tri_ref += ref;
                tri_diff += ref != got[y][x];
            }
        ref_px += tri_ref;
        diff += tri_diff;
        if (tri_diff > worst) worst = tri_diff;
    }
#undef RND
    for (i = 0; i < RTX * RTY; i++) nbin[i] = 0;
    printf("test clip: %d triangles across the near plane, %ld pixels covered by the ray cast, "
           "%ld differ (%.2f%%), worst triangle %ld\n", n, ref_px, diff, ref_px ? 100.0 * diff / ref_px : 0.0, worst);
    if (ref_px == 0 || diff * 100 > ref_px * 2) { printf("FAIL clipping: more than 2%% of the covered pixels differ\n"); return 1; }
    printf("PASS clipping\n");
    return 0;
}

#include "w3d.c"   /* the world engine: the live tables, the 60 Hz step, the snapshot */

static int usage(void) {
    fprintf(stderr, "usage: r3d_ref [opts] shot <prefix> <x> <z> <alt> <yaw> <pitch>\n"
                    "       r3d_ref [opts] fly <dir> <frames>\n"
                    "       r3d_ref [opts] test       (clipping against a ray cast)\n"
                    "       r3d_ref [opts] pops <n>   (the rings' pop: colour change when they move a step)\n"
                    "       r3d_ref [opts] cull <n>   (block culling: n random cameras, culled == unculled)\n"
                    "opts: -seed N -nodither -noclip -nolodmat -notri -nowater -nomix -nocull -cullbreak\n"
                    "      -rings A,B -rings3 (the old three rings to 128 cells; 4 by default, to 256) -snap N -curv K -curvc (K from -worldc: a true sphere's) -haze K -focal F -scale S\n"
                    "      -sun (light by the sun, a palette by the time of day) -time T (1024ths of a day,\n"
                    "      0 = noon at x = 0) -days D (fly: days over the flight, 1) -tilt T (the sun off the zenith at noon)\n"
                    "      -nomorph (no geomorphing) -fall K -fallr R (the fall past the horizon from R cells; K 0: off)\n"
                    "      -noshadow -soft H -noexpose (shadows, their soft edge, exposure)\n"
                    "      -clouds (puffs, mist, their shadows) -nomist -wind W (Q8 cells a frame) -fpitch P (fly's pitch)\n"
                    "      -sprites (mesh sprites: towns, walkers, the airship) -nosshadow -notilebin\n"
                    "       r3d_ref [opts] sshadows   (the models' shadows against a ray cast)\n"
                    "       r3d_ref [opts] world      (the world engine: walls, the pass, solids, contacts, the layout)\n"
                    "       r3d_ref [opts] wfly <dir> <n>  (the pad-driven flight: 60 Hz steps, 20 Hz snapshots)\n"
                    "       r3d_ref [opts] fogcheck   (ground fog against the fog's top crossed by each pixel's ray)\n"
                    "      -fogbreak 1 (inverted fog opacity) -alpersp (opacity blended in perspective)\n"
                    "      -nomatblend (the quad mix, not the per-vertex material blend, the default) -halfmix (the quad mix per half)\n"
                    "      -mbswitch (the blend switches at halfway in the slide, the old way)\n"
                    "      -nodither2 (the 4 x 4 everywhere; the default: nothing coarser than 2 x 2, the light in 7 shades,\n"
                    "      blends and opacity in quarters, the water's light still 4 x 4)\n"
                    "      -dither2q (the light in 2 x 2 quarters, 13 shades) -gouraud (the light per vertex, a plane)\n"
                    "      -nowater4 (under -dither2, the water too in 2 x 2; by default it keeps the 4 x 4)\n"
                    "      -near R (half-cell detail R cells round a walking camera) -nearfine (its ground's light 4 x 4)\n"
                    "      -globe (latitude: z pole to pole) -zeq Z (the equator's z) -sky (sun, moon and stars)\n"
                    "      -noglobe -nosky (both on by default) -worldc C (the world's circumference in cells, 8192; pole to pole C / 2)\n"
                    "      -skyk K (the stars turn at K of the true rate as you travel, 0.125; 1 a true planet)\n"
                    "      -sunk K (the sun's hour answers travel east at K of the true rate, 1)\n"
                    "      -volcano [X,Z,A] (a volcano: a crater's lava lake leaking down its side toward A degrees; 220,40,219)\n"
                    "      -flatmap L (a flat map wrapping both ways, C x C/2; latitude a sine band by z to L degrees; 0 the globe)\n"
                    "      -skyrows (the sky's shade by screen row, not elevation) -moon E (the moon's elongation, 1024ths, 475)\n"
                    "      -fam (the pixel as a colour family and a shade: 8 families x 8 shades, BG3 subtracted; docs/3d-core.md)\n"
                    "      -moondays D (a lunar month in days, 8)\n"
                    "       r3d_ref [opts] mooncheck (the moon's phases and clock; -moonbreak fails it)\n"
                    "       r3d_ref [opts] animcheck (mesh sprite animation against a tick-by-tick reference; -worldbreak 4 fails it)\n"
                    "       r3d_ref [opts] objmock dir (hero, airship, landmarks on the SNES sprite layer: pictures, OAM grids, VRAM)\n"
                    "       r3d_ref [opts] skywalk dir n pace heading (a straight walk under the night sky; the stars' drift)\n"
                    "       r3d_ref [opts] globecheck (the globe's sun and stars against the sky's rules; -globebreak fails it)\n"
                    "       (pops/mpops/kpops/fly: POPALT=cells puts the camera that high over the ground: walking)\n"
                    "       (mpops/kpops: WATERDIR=dir pictures of the water's light-only changes)\n"
                    "       r3d_ref [opts] kpops <n>  (the slide moved 1/8 cell, the camera still: switches; POPDIR=dir pictures)\n"
                    "       r3d_ref [opts] mpops <n>  (the camera moved 1/8 cell)\n"
                    "      -worldbreak K (1 walkers ignore WALK, 2 flyers the block height, 3 boxes turned wrong)\n"
                    "       r3d_ref [opts] shadows    (the shadow sweep against a ray march)\n");
    return 2;
}

#ifdef R3D_LIVE
static int live_main(int argc, char **argv);
#endif
/* ---- patches: a change to the terrain made in the story (an island where the sea was). A patch is "p<id> x z height"
 * lines, one per cell, all its cells' new heights. It starts off; patch_set(id, 1) puts the new heights in (the old
 * kept), makes the cells and their neighbours again, and rebuilds the mesh over them (tin_rebuild, the editor's live
 * path); patch_set(id, 0) puts the old back. -patchon ID / -patchoff ID set the start, for tests. */
#define PATCH_MAX 65536
static struct { int id, x, z, h, old, on; } pch[PATCH_MAX];
static int npch;
static int pch_pend[16], pch_pend_on[16], npch_pend;

static void patch_parse(const char *ln) {
    int id, x, z, h;
    if (npch >= PATCH_MAX) return;
    if (sscanf(ln, "%d %d %d %d", &id, &x, &z, &h) != 4) return;
    pch[npch].id = id; pch[npch].x = x; pch[npch].z = z; pch[npch].h = h; pch[npch].old = 0; pch[npch].on = 0;
    npch++;
}

void patch_set(int id, int on) {
    int i, x0 = 1 << 30, z0 = 1 << 30, x1 = -(1 << 30), z1 = -(1 << 30), any = 0;
    for (i = 0; i < npch; i++) {
        if (pch[i].id != id || pch[i].on == on) continue;
        if (on) { pch[i].old = CELL(hraw, pch[i].x, pch[i].z); height_set(pch[i].x, pch[i].z, pch[i].h); }
        else height_set(pch[i].x, pch[i].z, pch[i].old);
        pch[i].on = on; any = 1;
        if (pch[i].x < x0) x0 = pch[i].x;
        if (pch[i].x > x1) x1 = pch[i].x;
        if (pch[i].z < z0) z0 = pch[i].z;
        if (pch[i].z > z1) z1 = pch[i].z;
    }
    if (!any) return;
    for (i = 0; i < npch; i++)
        if (pch[i].id == id) {                           /* the cells and their neighbours: their slopes, their light; the cell's own material */
            int a, b;
            for (b = -1; b <= 1; b++)
                for (a = -1; a <= 1; a++) cell_rebake(pch[i].x + a, pch[i].z + b, a == 0 && b == 0);
        }
    tin_rebuild(x0 - 4, z0 - 4, x1 + 4, z1 + 4);
}

static void patch_apply_pending(void) {
    int k;
    for (k = 0; k < npch_pend; k++) patch_set(pch_pend[k], pch_pend_on[k]);
}

int main(int argc, char **argv) {
    int a = 1;
    while (a < argc && argv[a][0] == '-') {
        if (!strcmp(argv[a], "-nodither")) { opt_dither = 0; a++; continue; }
        if (!strcmp(argv[a], "-noclip")) { opt_clip = 0; a++; continue; }
        if (!strcmp(argv[a], "-nolodmat")) { opt_lodmat = 0; a++; continue; }
        if (!strcmp(argv[a], "-notri")) { opt_tri = 0; a++; continue; }
        if (!strcmp(argv[a], "-nowater")) { opt_water = 0; a++; continue; }
        if (!strcmp(argv[a], "-nomix")) { opt_mix = 0; a++; continue; }
        if (!strcmp(argv[a], "-qlight")) { opt_qlight = 1; a++; continue; }
        if (!strcmp(argv[a], "-nocull")) { opt_cull = 0; a++; continue; }
        if (!strcmp(argv[a], "-cullbreak")) { opt_cullbreak = 1; a++; continue; }
        if (!strcmp(argv[a], "-sun")) { opt_sun = 1; a++; continue; }
        if (!strcmp(argv[a], "-nomorph")) { opt_morph = 0; a++; continue; }
        if (!strcmp(argv[a], "-rings3")) { nrings = 3; FALL_R0 = 112; opt_fall = 1800; a++; continue; }   /* the old three rings, to 128 cells */
        if (!strcmp(argv[a], "-notilebin")) { opt_tilebin = 0; a++; continue; }
        if (!strcmp(argv[a], "-alpersp")) { opt_alpersp = 1; a++; continue; }
        if (!strcmp(argv[a], "-halfmix")) { opt_halfmix = 1; a++; continue; }
        if (!strcmp(argv[a], "-matblend")) { opt_matblend = 1; a++; continue; }
        if (!strcmp(argv[a], "-dither2")) { opt_dither2 = 1; a++; continue; }
        if (!strcmp(argv[a], "-dither2q")) { opt_dither2 = 2; a++; continue; }
        if (!strcmp(argv[a], "-nowater4")) { opt_water4 = 0; a++; continue; }
        if (!strcmp(argv[a], "-nodither2")) { opt_dither2 = 0; a++; continue; }
        if (!strcmp(argv[a], "-nomatblend")) { opt_matblend = 0; a++; continue; }
        if (!strcmp(argv[a], "-nearfine")) { opt_nearfine = 1; a++; continue; }
        if (!strcmp(argv[a], "-curvc")) { opt_curvc = 1; a++; continue; }
        if (!strcmp(argv[a], "-pinesquare")) { opt_pinesquare = 1; a++; continue; }
        if (!strcmp(argv[a], "-flatground")) { opt_flatground = 1; a++; continue; }
        if (!strcmp(argv[a], "-graymtn")) { opt_graymtn = 1; a++; continue; }
        if (!strcmp(argv[a], "-grassbake")) { opt_grassbake = 1; a++; continue; }
        if (!strcmp(argv[a], "-mbsoft") && a + 1 < argc) { opt_mbsoft = atoi(argv[a + 1]); a += 2; continue; }
        if (!strcmp(argv[a], "-mbfam")) { opt_mbfam = 1; a++; continue; }
        if (!strcmp(argv[a], "-nudge")) { opt_nudge = 1; a++; continue; }
        if (!strcmp(argv[a], "-tin")) { opt_tin = 1; a++; continue; }
        if (!strcmp(argv[a], "-weather") && a + 2 < argc) { weather_set(atoi(argv[a + 1]), atoi(argv[a + 2])); a += 3; continue; }
        if (!strcmp(argv[a], "-skycol") && a + 3 < argc) { sky_colour_set(atoi(argv[a + 1]) | atoi(argv[a + 2]) << 5 | atoi(argv[a + 3]) << 10); a += 4; continue; }
        if (!strcmp(argv[a], "-skysun") && a + 2 < argc) { sun_set(atoi(argv[a + 1]), atoi(argv[a + 2])); a += 3; continue; }
        if (!strcmp(argv[a], "-skymoon") && a + 2 < argc) { moon_set(atoi(argv[a + 1]), atoi(argv[a + 2])); a += 3; continue; }
        if (!strcmp(argv[a], "-skystar") && a + 1 < argc) { star_set(atoi(argv[a + 1])); a += 2; continue; }
        if (!strcmp(argv[a], "-linetest")) { line_test(); a++; continue; }
        if (!strcmp(argv[a], "-oldsky")) { opt_oldsky = 1; a++; continue; }
        if (!strcmp(argv[a], "-skyscr") && a + 2 < argc) { sun_scr_set(atoi(argv[a + 1]), atoi(argv[a + 2]), 0); a += 3; continue; }   /* (a test: the sun at a screen position, as op 12) */
        if (!strcmp(argv[a], "-projtest") && a + 1 < argc) { init(); trig_make(); projtest(atoi(argv[a + 1])); return 0; }
        if (!strcmp(argv[a], "-palkeys") && a + 2 < argc) { palkeys_write(argv[a + 1], atoi(argv[a + 2])); a += 3; continue; }
        if (!strcmp(argv[a], "-palblock") && a + 2 < argc) { if (!palblock_load(argv[a + 1], atoi(argv[a + 2]))) { fprintf(stderr, "no block\n"); return 1; } a += 3; continue; }
        if ((!strcmp(argv[a], "-patchon") || !strcmp(argv[a], "-patchoff")) && a + 1 < argc && npch_pend < 16) {
            pch_pend[npch_pend] = atoi(argv[a + 1]); pch_pend_on[npch_pend] = argv[a][7] == 'n'; npch_pend++; a += 2; continue;
        }
        if (!strcmp(argv[a], "-cloudy") && a + 1 < argc) { opt_cloudy = atof(argv[a + 1]); a += 2; continue; }
        if (!strcmp(argv[a], "-cloudfade") && a + 1 < argc) { opt_cloudfade = atof(argv[a + 1]); a += 2; continue; }
        if (!strcmp(argv[a], "-cloudr") && a + 1 < argc) { opt_cloudr = atof(argv[a + 1]); a += 2; continue; }
        if (!strcmp(argv[a], "-tinnomorph")) { opt_tinmorph = 0; a++; continue; }   /* (-tin: the level switches at once, the old way) */
        if (!strcmp(argv[a], "-tinnoskirt")) { opt_tinskirt = 0; a++; continue; }   /* (-tin: no skirts) */
        if (!strcmp(argv[a], "-tindither")) { opt_tindither = 1; a++; continue; }
        if (!strcmp(argv[a], "-tinsandblend") && a + 1 < argc) { TIN_SR = atoi(argv[a + 1]); a += 2; continue; }   /* (-tin: the grass and sand's band, cells; 0 off) */
        if (!strcmp(argv[a], "-tingblur") && a + 1 < argc) { TIN_GR = atoi(argv[a + 1]); a += 2; continue; }   /* (-tin: the grass shade's smoothing, cells) */
        if (!strcmp(argv[a], "-tinr") && a + 1 < argc) {   /* -tinr R0,R1,R2,W0,W1,W2: the levels' switches (a tile's centre) and slides (cells) */
            sscanf(argv[a + 1], "%d,%d,%d,%d,%d,%d", &TIN_R[0], &TIN_R[1], &TIN_R[2], &TIN_W[0], &TIN_W[1], &TIN_W[2]); a += 2; continue;
        }   /* (-tin: the corners' dither to the next level's materials in the slide; tin.c) */
        if (!strcmp(argv[a], "-despeckle") && a + 1 < argc) { opt_despeckle = atoi(argv[a + 1]); a += 2; continue; }
        if (!strcmp(argv[a], "-morphw") && a + 1 < argc) {   /* -morphw A,B,C: the slides' widths, rings 0-2 (cells; a ring's slide must start past the ring inside it) */
            sscanf(argv[a + 1], "%d,%d,%d", &MORPH_W[0], &MORPH_W[1], &MORPH_W[2]); a += 2; continue;
        }
        if (!strcmp(argv[a], "-matedit") && a + 1 < argc) { opt_matedit = argv[a + 1]; a += 2; continue; }
        if (!strcmp(argv[a], "-tall")) { opt_tall = 1; hs_unit = 40; a++; continue; }
        if (!strcmp(argv[a], "-dry") && a + 1 < argc) { opt_dry = atof(argv[a + 1]); a += 2; continue; }
        if (!strcmp(argv[a], "-forestr") && a + 1 < argc) {
            if (sscanf(argv[a + 1], "%lf,%lf", &opt_forest_r, &opt_forest_rise) < 2) opt_forest_rise = FOREST_RISE;
            a += 2; continue;
        }
        if (!strcmp(argv[a], "-volcano")) {              /* -volcano, or -volcano X,Z,A (cells, cells, the flow's heading in degrees) */
            opt_volcano = 1;
            if (a + 1 < argc && sscanf(argv[a + 1], "%d,%d,%lf", &vo_x, &vo_z, &vo_ang) == 3) a += 2;
            else a++;
            continue;
        }
        if (!strcmp(argv[a], "-flatmap") && a + 1 < argc) { opt_flatmap = atof(argv[a + 1]); a += 2; continue; }
        if (!strcmp(argv[a], "-skylat") && a + 1 < argc) { opt_skylat = atof(argv[a + 1]); a += 2; continue; }   /* (the stars by the latitude: 1 true) */
        if (!strcmp(argv[a], "-sunk") && a + 1 < argc) { opt_sunk = atof(argv[a + 1]); a += 2; continue; }
        if (!strcmp(argv[a], "-globe")) { opt_globe = 1; a++; continue; }
        if (!strcmp(argv[a], "-sky")) { opt_sky = 1; a++; continue; }
        if (!strcmp(argv[a], "-noglobe")) { opt_globe = 0; a++; continue; }
        if (!strcmp(argv[a], "-nosky")) { opt_sky = 0; a++; continue; }
        if (!strcmp(argv[a], "-tridump")) { opt_tridump = 1; a++; continue; }
        if (!strcmp(argv[a], "-fam")) { opt_fam = 1; a++; continue; }
        if (!strcmp(argv[a], "-vtxlean")) { opt_vtxlean = 1; a++; continue; }
        if (!strcmp(argv[a], "-skyrows")) { opt_skyrows = 1; a++; continue; }
        if (!strcmp(argv[a], "-moonbreak")) { opt_moonbreak = 1; a++; continue; }
        if (!strcmp(argv[a], "-nobg2")) { opt_bg2 = 0; a++; continue; }
        if (!strcmp(argv[a], "-bg2")) { opt_bg2 = 1; a++; continue; }
        if (!strcmp(argv[a], "-nomerge")) { opt_merge = 0; a++; continue; }
        if (!strcmp(argv[a], "-nocanopy")) { opt_canopy = 0; a++; continue; }
        if (!strcmp(argv[a], "-notrees")) { opt_trees = 0; a++; continue; }
        if (!strcmp(argv[a], "-flod0")) { opt_flod = 0; a++; continue; }
        if (!strcmp(argv[a], "-nobulge")) { opt_nobulge = 1; a++; continue; }
        if (!strcmp(argv[a], "-cellforest")) { opt_cellforest = 1; a++; continue; }
        if (!strcmp(argv[a], "-forestpath")) { opt_forestpath = 1; a++; continue; }
        if (!strcmp(argv[a], "-probeband") && a + 1 < argc) { opt_probeband = atoi(argv[a + 1]); a += 2; continue; }
        if (!strcmp(argv[a], "-onepass")) { opt_bands = 0; opt_adaptive = 0; opt_bandr = 0; a++; continue; }
        if (!strcmp(argv[a], "-bands")) { opt_bands = 3; opt_adaptive = 0; opt_bandr = 0; a++; continue; }
        if (!strcmp(argv[a], "-bands6")) { opt_bands = 6; opt_adaptive = 0; opt_bandr = 0; a++; continue; }
        if (!strcmp(argv[a], "-adaptive")) { opt_bands = 6; opt_adaptive = 1; opt_bandr = 0; a++; continue; }
        if (!strcmp(argv[a], "-amargin") && a + 1 < argc) { ADAPT_MARGIN = atof(argv[a + 1]); a += 2; continue; }
        if (!strcmp(argv[a], "-flod1")) { opt_flod = 1; a++; continue; }
        if (!strcmp(argv[a], "-nosil")) { opt_nosil = 1; a++; continue; }
        if (!strcmp(argv[a], "-globebreak")) { opt_globebreak = 1; a++; continue; }
        if (!strcmp(argv[a], "-gouraud")) { opt_gouraud = 1; a++; continue; }
        if (!strcmp(argv[a], "-mbswitch")) { opt_mbswitch = 1; a++; continue; }
        if (!strcmp(argv[a], "-noshadow")) { opt_shadow = 0; a++; continue; }
        if (!strcmp(argv[a], "-noexpose")) { opt_expose = 0; a++; continue; }
        if (!strcmp(argv[a], "-fixedlight")) { opt_fixedlight = 1; a++; continue; }
        if (!strcmp(argv[a], "-solid")) { opt_solid = opt_solidsky = 1; a++; continue; }
        if (!strcmp(argv[a], "-solidsky")) { opt_solidsky = 1; a++; continue; }
        if (!strcmp(argv[a], "-skybd")) { opt_skybd = 1; a++; continue; }
        if (!strcmp(argv[a], "-nodusk")) { opt_nodusk = 1; a++; continue; }
        if (!strcmp(argv[a], "-skyscreen") && a + 1 < argc) { opt_skyscreen = atoi(argv[a + 1]); opt_skybg2 = 1; a += 2; continue; }
        if (!strcmp(argv[a], "-skycurve")) { opt_skycurve = 1; a++; continue; }
        if (!strcmp(argv[a], "-skyhorizon")) { opt_skyhz = 1; a++; continue; }
        if (!strcmp(argv[a], "-skydith")) { opt_skydith = opt_skybd = opt_skybg2 = 1; a++; continue; }
        if (!strcmp(argv[a], "-sky3")) { opt_sky3 = opt_skybd = opt_skybg2 = 1; a++; continue; }
        if (!strcmp(argv[a], "-skytiles")) { opt_skytiles = opt_skyline = opt_skybg2 = opt_skybd = 1; a++; continue; }
        if (!strcmp(argv[a], "-skybands")) { opt_skybd = opt_skybg2 = 1; a++; continue; }   /* (John, 2026-11-09: "banded for now"): -skybd's 4 bands on the backdrop, gray's dark in red's slot */
        if (!strcmp(argv[a], "-skyramp")) { opt_skyld = 2; opt_skybg2 = 1; a++; continue; }
        if (!strcmp(argv[a], "-skyld")) { opt_skyld = opt_skybg2 = 1; a++; continue; }
        if (!strcmp(argv[a], "-skybg2")) { opt_skybd = opt_skyline = opt_skybg2 = 1; a++; continue; }
        if (!strcmp(argv[a], "-splitmtn")) {             /* -fam: the mountains as -split had them (John, 2026-11-09: "r3d_split */
            FAM_MAT[10].lo = 0; FAM_MAT[10].hi = 3;      /*   fixed that"): rock in the gray's dark slot, which -skybg2 makes */
            FAM_MAT[12].lo = 5;                          /*   -split's stone (21, 17, 12), apart from the snow; the snow white */
            opt_splitmtn = 1; a++; continue;             /*   (its top three shades). (Orange's browns were too rusty) */
        }
        if (!strcmp(argv[a], "-skyline")) { opt_skybd = opt_skyline = 1; a++; continue; }
        if (!strcmp(argv[a], "-skyflat")) { opt_skybd = opt_skyflat = 1; a++; continue; }
        if (!strcmp(argv[a], "-split")) { opt_split = opt_fam = opt_fixedlight = 1; a++; continue; }
        if (!strcmp(argv[a], "-farclean") && a + 1 < argc) { opt_farclean = atoi(argv[a + 1]); a += 2; continue; }
        if (!strcmp(argv[a], "-farlight")) { opt_farlight = 1; a++; continue; }
        if (!strcmp(argv[a], "-treetip")) { opt_treetip = 1; a++; continue; }   /* (the rule now: a scaled stamp's other two points from its tip) */
        if (!strcmp(argv[a], "-treethree")) { opt_treetip = 0; a++; continue; }   /* (a scaled stamp's three points each transformed, as before 2026-11-13: for comparing) */
        if (!strcmp(argv[a], "-treesmall") && a + 1 < argc) { opt_treesmall = atoi(argv[a + 1]); a += 2; continue; }   /* (with -treescale: a pine of N rows or under a small picture, a texel a pixel; a prototype) */
        if (!strcmp(argv[a], "-masterdump") && a + 1 < argc) { opt_masterdump = argv[a + 1]; a += 2; continue; }   /* (with -treescale: the masters as emu/r3d_masters.h) */
        if (!strcmp(argv[a], "-treescale") && a + 1 < argc) { opt_treescale = atof(argv[a + 1]); opt_treestamp = 100000; a += 2; continue; }   /* (pines past D cells: a master stamp scaled; a prototype) */
        if (!strcmp(argv[a], "-treestamp") && a + 1 < argc) { opt_treestamp = atof(argv[a + 1]); a += 2; continue; }   /* (far pines as stamps past D cells; 0 off) */
        if (!strcmp(argv[a], "-stampband") && a + 1 < argc) { opt_stampband = atof(argv[a + 1]); a += 2; continue; }
        if (!strcmp(argv[a], "-pinedense") && a + 1 < argc) { opt_pinedense = atof(argv[a + 1]); a += 2; continue; }   /* (every cell a pine within R; past it thinned) */
        if (!strcmp(argv[a], "-pineedge") && a + 1 < argc) { opt_pineedge = atof(argv[a + 1]); a += 2; continue; }     /* (a forest's edge pines keep their trunks to R) */
        if (!strcmp(argv[a], "-stamprot") && a + 1 < argc) { opt_stamprot = atoi(argv[a + 1]); a += 2; continue; }
        if (!strcmp(argv[a], "-stampelev") && a + 1 < argc) { opt_stampelev = atoi(argv[a + 1]); a += 2; continue; }
        if (!strcmp(argv[a], "-trunkcol")) { opt_trunkcol = 1; a++; continue; }
        if (!strcmp(argv[a], "-lavadither")) { opt_lavadither = 1; a++; continue; }
        if (!strcmp(argv[a], "-lavafringe")) { opt_lavafringe = 1; a++; continue; }
        if (!strcmp(argv[a], "-noflowpat")) { opt_noflowpat = 1; a++; continue; }
        if (!strcmp(argv[a], "-skytab")) { opt_skytab = 1; a++; continue; }   /* (the mesh: the ground by the lava scorched, a dither thinning out) */
        if (!strcmp(argv[a], "-fallvol")) { opt_fallvol = 1; a++; continue; }
        if (!strcmp(argv[a], "-fvdim") && a + 3 < argc) { opt_fvwater = atof(argv[a + 1]); opt_fvreach = atof(argv[a + 2]); opt_fvlava = atof(argv[a + 3]); a += 4; continue; }
        if (!strcmp(argv[a], "-tinbig")) { opt_tinbig = 1; a++; continue; }   /* (-tin: the last level on 64-cell tiles) */
        if (!strcmp(argv[a], "-tinalt")) { opt_tinalt = 1; a++; continue; }
        if (!strcmp(argv[a], "-frontdump")) { opt_frontdump = 1; a++; continue; }   /* (-tinpack: each frame's camera and its ground's calls, <frame>.fin: the front end's check, r3d_frontcheck) */
        if (!strcmp(argv[a], "-woodpines")) { opt_woodpines = 1; a++; continue; }
        if (!strcmp(argv[a], "-tinerr") && a + 1 < argc) { sscanf(argv[a + 1], "%lf,%lf,%lf,%lf", &TIN_E[0], &TIN_E[1], &TIN_E[2], &TIN_E[3]); a += 2; continue; }   /* (-tin: the levels' height errors, units: 2,4,8,16; the first look's: 1,2.5,6,14) */   /* (-tin: the reach and the levels by the camera's height) */
        if (!strcmp(argv[a], "-tinpack")) { opt_tinpack = 1; a++; continue; }   /* (-tin: the tiles packed for the cart and unpacked in place: the pictures are the packed world's; its sizes) */
        if (!strcmp(argv[a], "-tinpackfile") && a + 1 < argc) { opt_tinpack = 1; opt_tinpackfile = argv[a + 1]; a += 2; continue; }   /* (and the world's file) */
        if (!strcmp(argv[a], "-tinlowmerge")) { opt_lowmerge = 1; a++; continue; }   /* (-tin: the low ground's borders no edges, the beach's kept) */   /* (-tin: the lava's crust and glow one class, dithered by the vertices) */
        if (!strcmp(argv[a], "-cliff") && a + 1 < argc) { opt_cliffadd = argv[a + 1]; a += 2; continue; }   /* (a cliff: "0 x z x z ...", the edits line's) */
        if (!strcmp(argv[a], "-cliffraise") && a + 2 < argc) { opt_cliffraise = atof(argv[a + 1]); opt_cliffw = atof(argv[a + 2]); a += 3; continue; }   /* (testing: its left side's cells up D, over W cells) */
        if (!strcmp(argv[a], "-cliffmat") && a + 1 < argc) { CL_MAT = atoi(argv[a + 1]); a += 2; continue; }
        if (!strcmp(argv[a], "-cloudstamp")) { opt_cloudstamp = 1; a++; continue; }   /* (the far puffs as one scaled stamp) */
        if (!strcmp(argv[a], "-cstampe") && a + 1 < argc) { opt_cstampe = atoi(argv[a + 1]) >= 3 ? 3 : 1; a += 2; continue; }   /* (its views down: 1 or 3) */
        if (!strcmp(argv[a], "-clusters")) { opt_clusters = 1; a++; continue; }   /* (the pines read from clusters) */   /* (the pines' trunks as columns) */
        if (!strcmp(argv[a], "-piner") && a + 1 < argc) { opt_piner = atoi(argv[a + 1]); a += 2; continue; }
        if (!strcmp(argv[a], "-hdark") && a + 1 < argc) { opt_hdark = atoi(argv[a + 1]); a += 2; continue; }
        if (!strcmp(argv[a], "-noskygrad")) { opt_skygrad = 0; a++; continue; }
        if (!strcmp(argv[a], "-nobg2sky")) { opt_bg2sky = 0; a++; continue; }
        if (!strcmp(argv[a], "-noskylines")) { opt_skylines = 0; a++; continue; }
        if (!strcmp(argv[a], "-noskytv")) { opt_skytv = 0; a++; continue; }
        if (!strcmp(argv[a], "-skyhsv")) { opt_skyhsv = 1; a++; continue; }
        if (!strcmp(argv[a], "-skyshow") && a + 1 < argc) { opt_skyshow = atoi(argv[a + 1]); a += 2; continue; }
        if (!strcmp(argv[a], "-clouds")) { opt_clouds = 1; a++; continue; }
        if (!strcmp(argv[a], "-nomist")) { opt_mist = 0; a++; continue; }
        if (!strcmp(argv[a], "-mistmin") && a + 1 < argc) { opt_mistmin = atoi(argv[a + 1]); a += 2; continue; }
        if (!strcmp(argv[a], "-mists") && a + 1 < argc) { opt_mists = atoi(argv[a + 1]); a += 2; continue; }
        if (!strcmp(argv[a], "-sprites")) { opt_sprites = 1; a++; continue; }
        if (!strcmp(argv[a], "-nosshadow")) { opt_sshadow = 0; a++; continue; }
        if (!strcmp(argv[a], "-sshadowbreak")) { opt_sshadowbreak = 1; a++; continue; }
        if (!strcmp(argv[a], "-sshadow1")) { opt_sshadowfix = 0; a++; continue; }
        if (!strcmp(argv[a], "-sshadowrefine")) { opt_sshadowfix = 1; a++; continue; }
        if (!strcmp(argv[a], "-shadowbreak")) { opt_shadowbreak = 1; a++; continue; }
        if (a + 1 >= argc) return usage();
        if (!strcmp(argv[a], "-seed")) opt_seed = atoi(argv[a + 1]);
        else if (!strcmp(argv[a], "-curv")) opt_curv = atoi(argv[a + 1]);
        else if (!strcmp(argv[a], "-haze")) opt_haze = atoi(argv[a + 1]);
        else if (!strcmp(argv[a], "-focal")) opt_focal = atoi(argv[a + 1]);
        else if (!strcmp(argv[a], "-scale")) opt_scale = atoi(argv[a + 1]);
        else if (!strcmp(argv[a], "-snap")) opt_snap = atoi(argv[a + 1]);
        else if (!strcmp(argv[a], "-time")) { opt_time = atoi(argv[a + 1]) & 1023; opt_sun = 1; }
        else if (!strcmp(argv[a], "-days")) { opt_days = atoi(argv[a + 1]); opt_sun = 1; }
        else if (!strcmp(argv[a], "-tilt")) opt_tilt = atoi(argv[a + 1]);
        else if (!strcmp(argv[a], "-flatlevel")) opt_flatlevel = atoi(argv[a + 1]);
        else if (!strcmp(argv[a], "-fall")) opt_fall = atoi(argv[a + 1]);
        else if (!strcmp(argv[a], "-fallr")) FALL_R0 = atoi(argv[a + 1]);
        else if (!strcmp(argv[a], "-tinfar")) { opt_tinfar = atoi(argv[a + 1]); if (opt_tinfar < 256) opt_tinfar = 256; if (opt_tinfar > GN / 2 - 64) opt_tinfar = GN / 2 - 64; FALL_R0 = opt_tinfar - 64; }
        else if (!strcmp(argv[a], "-soft")) opt_soft = atoi(argv[a + 1]);
        else if (!strcmp(argv[a], "-wind")) opt_wind = atoi(argv[a + 1]);
        else if (!strcmp(argv[a], "-swf")) opt_swf = atoi(argv[a + 1]);
        else if (!strcmp(argv[a], "-swb")) opt_swb = atoi(argv[a + 1]);
        else if (!strcmp(argv[a], "-ssplit")) opt_ssplit = atoi(argv[a + 1]);
        else if (!strcmp(argv[a], "-worldbreak")) opt_worldbreak = atoi(argv[a + 1]);
        else if (!strcmp(argv[a], "-fogbreak")) opt_fogbreak = atoi(argv[a + 1]);
        else if (!strcmp(argv[a], "-seabias")) opt_seabias = atoi(argv[a + 1]);
        else if (!strcmp(argv[a], "-expmax")) opt_expmax = atoi(argv[a + 1]);
        else if (!strcmp(argv[a], "-zeq")) opt_zeq = atoi(argv[a + 1]);
        else if (!strcmp(argv[a], "-worldc")) opt_worldc = atoi(argv[a + 1]);
        else if (!strcmp(argv[a], "-hblur")) opt_hblur = atof(argv[a + 1]);
        else if (!strcmp(argv[a], "-skyk")) opt_skyk = atof(argv[a + 1]);
        else if (!strcmp(argv[a], "-moon")) opt_moon = atof(argv[a + 1]);
        else if (!strcmp(argv[a], "-moondays")) opt_moondays = atof(argv[a + 1]);
        else if (!strcmp(argv[a], "-near")) { opt_near = atoi(argv[a + 1]) & ~3; RING_IN[0] = opt_near; }   /* (a multiple of 4: the rings' step) */
        else if (!strcmp(argv[a], "-fpitch")) opt_fpitch = atoi(argv[a + 1]);
        else if (!strcmp(argv[a], "-rings")) {   /* -rings A,B: step 1 to A cells, step 2 to B, step 4 to 128 */
            if (sscanf(argv[a + 1], "%d,%d", &RING_OUT[0], &RING_OUT[1]) != 2) return usage();
            RING_IN[1] = RING_OUT[0]; RING_IN[2] = RING_OUT[1];
        }   /* the rings moved, cells (a multiple of 4) */
        else return usage();
        a += 2;
    }
    if (a >= argc) return usage();
    if (opt_curvc) opt_curv = CURV_K(opt_worldc);       /* the true sphere's curve for this world */
    init();
#ifdef R3D_LIVE
    if (!strcmp(argv[a], "live")) return live_main(argc - a, argv + a);   /* r3d_live.c: walk it in a window */
#endif
#ifdef R3D_EMU
    if (!strcmp(argv[a], "emu")) return 0;              /* emu/r3d.c: the options set and the world baked; it drives the rest */
#endif
    if (!strcmp(argv[a], "test")) return test_clip(2000);
    if (!strcmp(argv[a], "skywalk") && argc - a == 5) {
        /* a walk under the night sky: the camera at walking height goes straight along a heading at a
           pace (cells a second, 20 frames a second), looking up, never turning, the clock held (-time);
           frames as `fly` writes them, and how far the stars move on the screen a frame against the
           prediction (a sky turning 360 degrees a circumference: focal x 2 pi / C pixels a cell walked) */
        const char *dir = argv[a + 1];
        int n = atoi(argv[a + 2]), heading = atoi(argv[a + 4]) & 1023, f, i;
        double pace = atof(argv[a + 3]) / 20.0, prevx[NSTARS], prevy[NSTARS], move = 0;
        int prevok[NSTARS] = { 0 }, nmove = 0;
        char cgp[512];
        opt_sky = 1; opt_globe = 1; opt_sun = 1;
        snprintf(cgp, sizeof cgp, "%s/cgram.bin", dir);
        write_cgram(cgp);
        for (f = 0; f < n; f++) {
            camera c;
            stats s;
            char pre[512], cgf[520];
            double dist = f * pace;
            c.x = (i64)((128 + dist * sin(heading * 2 * M_PI / 1024)) * 256);
            c.z = (i64)((128 + dist * cos(heading * 2 * M_PI / 1024)) * 256);
            c.y = rground8(c.x, c.z) * HS / 256 + 384;   /* 1.5 cells over the ground (a forest's canopy) */
            c.yaw = heading; c.pitch = (-90) & 1023;     /* looking up 32 degrees */
            snprintf(pre, sizeof pre, "%s/f%03d", dir, f);
            s = frame(&c, f & 1, f ? (f - 1) & 1 : -1, pre);
            snprintf(cgf, sizeof cgf, "%s.cg", pre);
            write_cgram(cgf);
            (void)s;
            {   /* the stars' motion on the screen since the last frame */
                double sv[3], px, py;
                stars_scatter();
                for (i = 0; i < nstar; i++) {
                    int ok = 0;
                    sky_k = opt_skyk;
                    sky_dir(star_hour(c.x) - star_ra[i], star_dec[i], sv);
                    sky_k = 1.0;
                    if (sv[1] > 0 && sky_project(sv, &px, &py) && px >= 0 && px < SW && py >= 0 && py < SH) ok = 1;
                    if (ok && prevok[i]) { move += hypot(px - prevx[i], py - prevy[i]); nmove++; }
                    prevok[i] = ok; prevx[i] = px; prevy[i] = py;
                }
            }
        }
        printf("skywalk: %d frames at %.1f cells a second (heading %d), world %d cells round: the stars move %.3f px a frame "
               "(%.2f px a second); predicted %.3f px a frame at the equator going east\n",
               n, pace * 20, heading, opt_worldc, nmove ? move / nmove : 0.0, nmove ? move / nmove * 20 : 0.0,
               opt_focal * 2 * M_PI / opt_worldc * pace);
        return 0;
    }
    if (!strcmp(argv[a], "mooncheck")) {
        /* the moon's phases: elongations round the month, times round the day, latitudes; with the moon
           up, the camera aimed at it, a dark sky: the lit share of the disc against (1 + cos phase angle) / 2,
           and the lit side's centre toward the sun on the screen (a crescent or quarter's, where it shows).
           Then its clock: a day later it has moved 1024 / moondays east of the sun. -moonbreak fails it. */
        static uint8_t skym[SH][SW];
        int fails = 0, n = 0, wrongside = 0, sided = 0, ei, ti, la;
        double worst = 0;
        memset(skym, 1, sizeof skym);
        opt_sky = 1; sky_cam_ok = 1;
        for (la = -60; la <= 60; la += 30)
            for (ei = 0; ei < 1024; ei += 37)
                for (ti = 0; ti < 1024; ti += 64) {
                    double m[3], s[3], dot, want, lit = 0, all = 0, cx = 0, cy = 0, px, py, qx, qy, el;
                    int x, y;
                    opt_moon = ei; moon_elapsed = 0; sun_tod = ti; sun_frac = 0;
                    cam_zq = (i64)((opt_zeq - la * (opt_worldc / 4.0) / 90) * 256);
                    el = moon_el();
                    sky_dir(cam_hour(128 * 256) - el, opt_tilt * cos(el * 2 * M_PI / 1024), m);
                    sky_dir(cam_hour(128 * 256), opt_tilt, s);
                    if (m[1] < 0.1) continue;
                    sky_camv.x = 128 * 256; sky_camv.z = cam_zq; sky_camv.y = 0;
                    sky_camv.yaw = (int)lrint(atan2(m[0], m[2]) * 512 / M_PI) & 1023;
                    sky_camv.pitch = (int)lrint(-asin(m[1]) * 512 / M_PI);
                    if (sky_camv.pitch < -200) continue;     /* the camera's pitch limit */
                    sky_camv.pitch &= 1023;
                    day_k = 0;
                    for (y = 0; y < SH; y++) for (x = 0; x < SW; x++) { fb_m[y][x] = SKY; fb_l[y][x] = 0; }
                    moon_draw(skym, cam_hour(128 * 256));
                    if (!sky_project(m, &px, &py)) continue;
                    for (y = 0; y < SH; y++)
                        for (x = 0; x < SW; x++) {
                            double dx = x + 0.5 - px, dy = y + 0.5 - py;
                            if (dx * dx + dy * dy > moon_r * moon_r) continue;
                            all++;
                            if (opt_merge ? fb_m[y][x] == 14 || fb_m[y][x] == 12 : fb_m[y][x] == SUNC) { lit++; cx += dx; cy += dy; }   /* the lit side: the stars' colour with the merge, its maria snow's */
                        }
                    dot = s[0] * m[0] + s[1] * m[1] + s[2] * m[2];
                    want = (1 - dot) / 2;
                    worst = fmax(worst, fabs(lit / all - want));
                    n++;
                    if (lit > 0 && want < 0.75 && want > 0.1) {   /* a sided phase: which side */
                        double q[3] = { m[0] + 0.01 * (s[0] - dot * m[0]), m[1] + 0.01 * (s[1] - dot * m[1]), m[2] + 0.01 * (s[2] - dot * m[2]) };
                        if (sky_project(q, &qx, &qy)) { sided++; if (cx * (qx - px) + cy * (qy - py) <= 0) wrongside++; }
                    }
                }
        printf("moon: %d views, the lit share of the disc within %.3f of (1 + cos phase) / 2; the lit side away from the sun in %d of %d crescents and quarters\n",
               n, worst, wrongside, sided);
        if (n < 50 || worst > 0.2 || wrongside || sided < 20) fails++;
        {   /* its clock: a day on, the elongation 1024 / moondays more (it rises later each day) */
            double e0, e1;
            opt_moon = 100; moon_elapsed = 0; e0 = moon_el(); moon_elapsed = 1024; e1 = moon_el();
            printf("moon: a day later it is %.1f / 1024 further east of the sun (%.0f days a month: %.1f)\n", e1 - e0, opt_moondays, 1024 / opt_moondays);
            if (fabs(e1 - e0 - 1024 / opt_moondays) > 1e-9) fails++;
        }
        printf("%s moon\n", fails ? "FAIL" : "PASS");
        return fails ? 1 : 0;
    }
    if (!strcmp(argv[a], "bodycheck") && argc - a == 2) {
        /* -bg2's moon: (1) its buckets against the sphere for every phase, both sides: pixels lit
           differently, and the lit share against (1 + cos phase) / 2; (2) the static block read back
           as the PPU reads it (map, palettes 4 / 5, 12 tiles and the blank corners) against the art,
           the corner tiles empty, the picture's map rows untouched, everything inside rows 24-31 bar
           the blank tile; (3) scenes through `frame` (whose preview reads BG2 back out of VRAM every
           frame), each also with -nobg2, to dir: sunset over the hills, morning sun, the full moon, a
           crescent at dusk, the day moon (sun behind the camera), the sun and a young moon together.
           -moonbreak fails (1). */
        const char *dir = argv[a + 1];
        int fails = 0, worst_px = 0, x, y, sc, mare = 0, disc = 0;
        double worst_share = 0;
        {   /* (1) */
            int ph, sgn;
            b2_art();
            for (y = 0; y < 32; y++) for (x = 0; x < 32; x++) if (b2m[y][x]) { disc++; mare += b2m[y][x] > B2_NB; }
            for (sgn = -1; sgn <= 1; sgn += 2)
                for (ph = 0; ph <= 64; ph++) {
                    double psi = ph * M_PI / 64, cpsi = cos(psi), spsi = sin(psi), lit = 0, all = 0;
                    int bad = 0;
                    for (y = 0; y < 32; y++)
                        for (x = 0; x < 32; x++) {
                            int v = b2m[y][x], s = x < 16 ? -1 : 1, bl, ex;
                            double dx = (x + 0.5 - 16) / B2_MOONR, dy = (y + 0.5 - 16) / B2_MOONR, r2 = dx * dx + dy * dy;
                            if (!v) { if (r2 <= 1 - 1e-9) bad++; continue; }
                            bl = b2_lit(b2_bucket(v), s, opt_moonbreak ? -sgn : sgn, cpsi, spsi);
                            ex = sgn * dx * spsi + sqrt(fmax(0, 1 - r2)) * cpsi > 0;
                            all++; lit += bl; bad += bl != ex;
                        }
                    if (bad > worst_px) worst_px = bad;
                    worst_share = fmax(worst_share, fabs(lit / all - (1 + cpsi) / 2));
                }
            printf("bg2 moon: %d pixels, %d of them maria; 7 buckets a half, every phase both ways: at most %d lit differently from the "
                   "sphere (the buckets' step, ~2 pixels a row), the lit share within %.3f of (1 + cos phase) / 2; corner tiles %s\n",
                   disc, mare, worst_px, worst_share, b2_corner_bad ? "NOT EMPTY" : "empty");
            if (worst_px > 4 * (int)B2_MOONR + 2 || worst_share > 0.05 || b2_corner_bad || mare < disc / 6 || mare > disc / 2) fails++;
        }
        {   /* (2) */
            int bad = 0, p, k, tmin = 1024, tmax = -1, blank = 0;
            static uint8_t before[65536];
            memset(vram, 0, sizeof vram);
            memset(vram + B2_BLANK, 0xA5, 32);           /* (the sprite pool's: b2_vram must clear it) */
            memcpy(before, vram, sizeof vram);
            tilemap();
            for (p = 0; p < NTILE; p++) {
                int ad = MAP + 2 * ((p / TCOL) * 32 + (p % TCOL));
                if ((vram[ad] | vram[ad + 1] << 8) != (p | PAL << 10)) bad++;
            }
            for (k = 0; k < 65536; k++)                  /* BG2's writes stay in rows 24-31 and the blank tile */
                if (vram[k] != before[k] && !(k >= MAP && k < MAP + 2048) && !(k >= B2_BLANK && k < B2_BLANK + 32)) bad++;
            for (k = 0; k < 32; k++) blank |= vram[B2_BLANK + k];
            b2_body = 1; b2_bx = 0; b2_by = 0; b2_y0 = 0; b2_y1 = 31;
            for (y = 0; y < 32; y++)
                for (x = 0; x < 32; x++) {
                    int v = b2m[y][x], want = v ? (x < 16 ? 4 : 5) * 16 + v : 0;
                    if (b2_pixel(x, y) != want) bad++;
                }
            for (y = 0; y < 4; y++)
                for (x = 0; x < 4; x++) {
                    int ad = MAP + 2 * ((24 + y) * 32 + x), t = (vram[ad] | vram[ad + 1] << 8) & 0x3FF;
                    if ((y == 0 || y == 3) && (x == 0 || x == 3)) continue;
                    if (t < tmin) tmin = t;
                    if (t > tmax) tmax = t;
                }
            b2_body = -1;
            printf("bg2 block: the map rows 0-23 intact, the moon read back through its map and palettes as drawn (%d wrong); "
                   "tiles %d-%d in rows 24-31, the corners on blank tile %d ($%04X, %s)\n",
                   bad, tmin, tmax, (B2_BLANK - B2_BASE) / 32, B2_BLANK, blank ? "NOT zero" : "zero");
            if (bad || blank || tmin < 0 || tmax > 1023 || B2_BASE + 32 * tmin < MAP + 24 * 64 || B2_BASE + 32 * tmax + 31 > MAP + 2047) fails++;
        }
        {   /* (3) the scenes */
            static const char *name[6] = { "sunset", "morning", "fullmoon", "crescent", "daymoon", "sun_young_moon" };
            char cgp[512];
            opt_sky = 1; opt_globe = 1; opt_sun = 1;
            snprintf(cgp, sizeof cgp, "%s/cgram.bin", dir);
            write_cgram(cgp);
            for (sc = 0; sc < 6; sc++) {
                camera c;
                double sv[3], mv[3], el, best = 1e9, aim[3];
                int t, bt = -1, pass;
                c.x = 128 * 256; c.z = 128 * 256; cam_zq = c.z;
                c.y = rground8(c.x, c.z) * HS / 256 + 384;
                cam_clear(&c);                               /* over the pines' tips, if it stands in a forest */
                opt_moon = sc == 2 ? 512 : sc == 3 ? 110 : sc == 4 ? 300 : sc == 5 ? 60 : 475;
                moon_elapsed = 0;
                for (t = 0; t < 1024; t++) {                 /* the time that suits the scene */
                    double score, sl;
                    sun_tod = t; sun_frac = 0;
                    el = moon_el();
                    sky_dir(cam_hour(c.x), opt_tilt, sv);
                    sky_dir(cam_hour(c.x) - el, opt_tilt * cos(el * 2 * M_PI / 1024), mv);
                    sun_tod = (t + 4) & 1023;
                    { double s2[3]; sky_dir(cam_hour(c.x), opt_tilt, s2); sl = s2[1] - sv[1]; }
                    switch (sc) {
                    case 0: score = sl < 0 ? fabs(sv[1] - 0.06) : 1e9; break;            /* setting, just over the hills */
                    case 1: score = sl > 0 ? fabs(sv[1] - 0.35) : 1e9; break;            /* morning */
                    case 2: score = sv[1] < -0.3 ? fabs(mv[1] - 0.3) : 1e9; break;       /* full moon, dark */
                    case 3: score = sv[1] < -0.12 && sv[1] > -0.25 && mv[1] > 0.08 ? -mv[1] : 1e9; break;   /* dusk crescent */
                    case 4: score = sv[1] > 0.4 ? fabs(mv[1] - 0.35) : 1e9; break;       /* the day moon */
                    default: score = sv[1] > 0.02 && sv[1] < 0.15 && mv[1] > 0.02 ? -mv[1] : 1e9; break;   /* both low in the west */
                    }
                    if (score < best) { best = score; bt = t; }
                }
                if (bt < 0) { printf("bg2 %s: no time suits it\n", name[sc]); fails++; continue; }
                sun_tod = bt; sun_frac = 0; el = moon_el();
                sky_dir(cam_hour(c.x), opt_tilt, sv);
                sky_dir(cam_hour(c.x) - el, opt_tilt * cos(el * 2 * M_PI / 1024), mv);
                for (x = 0; x < 3; x++) aim[x] = sc == 0 || sc == 1 ? sv[x] : sc == 5 ? (sv[x] + mv[x]) / 2 : mv[x];
                c.yaw = (int)lrint(atan2(aim[0], aim[2]) * 512 / M_PI) & 1023;
                c.pitch = (int)lrint(-asin(aim[1]) * 512 / M_PI) + (sc == 0 || sc == 5 ? 24 : 0);
                if (c.pitch < -200) c.pitch = -200;
                c.pitch &= 1023;
                for (pass = 0; pass < 2; pass++) {
                    char pre[600];
                    int shown = 0, hid = 0;
                    opt_bg2 = !pass;
                    snprintf(pre, sizeof pre, "%s/%s%s", dir, name[sc], pass ? "" : "_bg2");   /* (the BG1 moon, the default, plain) */
                    frame(&c, 0, -1, pre);
                    if (pass) continue;
                    for (y = 0; y < SH; y++)
                        for (x = 0; x < SW; x++) {
                            int b = b2_pixel(x, y);
                            if (b && fb_b[y][x]) shown++;
                            else if (b) hid++;
                        }
                    printf("bg2 %-14s time %4d, moon %3.0f: BG2 %s, band lines %d-%d, %d pixels shown, %d under BG1 (ground, clouds, the day moon's dark side)\n",
                           name[sc], bt, opt_moon, b2_body == 1 ? "the moon" : "unused  ", b2_y0, b2_y1, shown, hid);
                    if (b2_body != 1 && sc >= 2 && sc <= 4) fails++;   /* the moon scenes */
                    {   char cgf[620]; snprintf(cgf, sizeof cgf, "%s.cg", pre); write_cgram(cgf); }
                }
                opt_bg2 = 0;
            }
        }
        {   /* (4) the BG1 moon (the default): every phase both ways, the lit share against the sphere's
               (1 + cos phase) / 2 and each pixel against the sphere (exact: 0 different); the maria a
               sixth to a half of the disc */
            int ph, sgn, n = 0, nm = 0, worst = 0;
            double ws = 0, R = B2_MOONR;
            for (y = -12; y <= 12; y++)
                for (x = -12; x <= 12; x++) {
                    double dx = (x + 0.5) / R, dy = (y + 0.5) / R;
                    if (dx * dx + dy * dy > 1) continue;
                    n++; nm += moon_mare(dx, dy, x, y);
                }
            for (sgn = -1; sgn <= 1; sgn += 2)
                for (ph = 0; ph <= 64; ph++) {
                    double psi = ph * M_PI / 64, cpsi = cos(psi), spsi = sin(psi), lit = 0, all = 0;
                    int bad = 0;
                    for (y = -12; y <= 12; y++)
                        for (x = -12; x <= 12; x++) {
                            double dx = (x + 0.5) / R, dy = (y + 0.5) / R, r2 = dx * dx + dy * dy;
                            int bl, ex;
                            if (r2 > 1) continue;
                            bl = moon_lit(dx, dy, sgn, 0, cpsi, spsi);
                            ex = sgn * dx * spsi + sqrt(1 - r2) * cpsi > 0;
                            all++; lit += bl; bad += bl != ex;
                        }
                    if (bad > worst) worst = bad;
                    ws = fmax(ws, fabs(lit / all - (1 + cpsi) / 2));
                }
            printf("bg1 moon: %d pixels, %d of them maria; every phase both ways: %d lit differently from the sphere, the lit share within %.3f of (1 + cos phase) / 2\n",
                   n, nm, worst, ws);
            if (worst || ws > 0.05 || nm < n / 6 || nm > n / 2) fails++;
        }
        printf("%s bodycheck\n", fails ? "FAIL" : "PASS");
        return fails ? 1 : 0;
    }
    if (!strcmp(argv[a], "forestwalk") && argc - a == 2) {
        /* pictures: the hero (OBJ, walking) from a flat cell outside into the deepest part of a low
           forest, then of the tallest, the walk camera behind it: dir/walk_NNN.png */
        const char *dir = argv[a + 1];
        int k, lo = 0, hi = 0, leg, f = 0;
        for (k = 1; k <= nforest; k++) {
            if (fheight[k] <= 13 && (!lo || fdeep[k] > fdeep[lo])) lo = k;
            if (fheight[k] >= 17 && (!hi || fheight[k] > fheight[hi] || (fheight[k] == fheight[hi] && fdeep[k] > fdeep[hi]))) hi = k;
        }
        if (!lo || !hi) { printf("no low or tall forest\n"); return 1; }
        opt_sprites = 1; opt_sun = 1; sun_tod = 0; sun_frac = 0; sil_pal = 0;
        for (leg = 0; leg < 2; leg++) {
            int fo = leg ? hi : lo, x, z, best = 1 << 30, ox = -1, oz = -1, n = 56, i;
            for (z = 0; z < GN; z++)                     /* a flat cell outside, nearest its deepest */
                for (x = 0; x < GN; x++) {
                    int dd = (x - fcx[fo]) * (x - fcx[fo]) + (z - fcz[fo]) * (z - fcz[fo]), u, v, flat = 1;
                    if (CELL(fmask, x, z) || CELL(hraw, x, z) < SEA + 4 || dd >= best) continue;
                    for (v = -2; v <= 2; v++) for (u = -2; u <= 2; u++) if (CELL(fmask, x + u, z + v) || abs(CELL(hgtg, x + u, z + v) - CELL(hgtg, x, z)) > 6) flat = 0;
                    if (flat) { best = dd; ox = x; oz = z; }
                }
            if (ox < 0) continue;
            {
                double dx = fcx[fo] - ox, dz = fcz[fo] - oz, len = hypot(dx, dz);
                int yaw = (int)lrint(atan2(-dz, dx) * 512 / M_PI) & 1023;
                printf("walk %d: from (%d, %d) into the %s forest's deepest cell (%d, %d), %.1f cells\n", leg, ox, oz, leg ? "tall" : "low", fcx[fo], fcz[fo], len);
                for (i = 0; i < n; i++, f++) {
                    camera c;
                    char pre[600];
                    double t = i < n - 8 ? (double)i / (n - 8) : 1;   /* then it stands a moment */
                    i64 hx = (i64)((ox + 0.5 + dx * t) * 256), hz = (i64)((oz + 0.5 + dz * t) * 256);
                    nmoam = 1;
                    moam[0] = (msprite){ (uint8_t)(i < n - 8 ? 8 + (i / 2) % 4 : 7), MS_SHOW | MS_SHADOW | MS_GROUND, (int32_t)hx, (int32_t)hz, 0,
                                         (uint16_t)yaw, 0, 0, 16, 0, 0, 0, 0, 0, 4 };
                    objmock_cam(&c, hx, hz, ground8(hx, hz), OMDIST, OMELEV, (yaw + 512) & 1023);
                    cam_clear(&c);
                    snprintf(pre, sizeof pre, "%s/walk_%03d", dir, f);
                    frame(&c, f & 1, f ? (f - 1) & 1 : -1, pre);
                }
            }
        }
        sil_pal = -1; nmoam = 0;
        printf("forestwalk: %d frames\n", f);
        return 0;
    }
    if (!strcmp(argv[a], "forestcheck") && argc - a == 2) {
        /* the forests: their count and heights, then the hero (an OBJ sprite, palette 4) from the
           walk camera (18 cells back, 36 degrees up) outside a forest, at a low forest's edge, deep in
           a low forest, deep in a tall one: pixels of the hero in all, showing, and silhouette drawn.
           Outside: it all shows. Deep in a low forest: only its top (the head pokes out), no
           silhouette. Deep in a tall forest: under a tenth shows, and the silhouette is drawn.
           -nocanopy and -nosil each fail it. Pictures to dir. */
        const char *dir = argv[a + 1];
        static const char *name[4] = { "outside", "low_edge", "low_deep", "tall_deep" };
        int fails = 0, k, cls[3] = { 0, 0, 0 }, ccells[3] = { 0, 0, 0 }, lo = 0, hi = 0, sc;
        int px[4], pz[4];
        for (k = 1; k <= nforest; k++) {
            int c = fheight[k] <= 13 ? 0 : fheight[k] == 17 ? 1 : 2;
            cls[c]++; ccells[c] += fsize[k];
            if (fheight[k] <= 13 && (!lo || fdeep[k] > fdeep[lo])) lo = k;
            if (fheight[k] >= 17 && (!hi || fheight[k] > fheight[hi] || (fheight[k] == fheight[hi] && fdeep[k] > fdeep[hi]))) hi = k;
        }
        printf("forests: %d (low, 13 units, crowns 13-14: %d, %d cells; middling, 17: %d, %d cells; tall, 26: %d, %d cells); the hero's hair tops out at ~15\n",
               nforest, cls[0], ccells[0], cls[1], ccells[1], cls[2], ccells[2]);
        if (!opt_canopy || !lo || !hi) { printf("no %s forest to stand in\n", !lo ? "low" : "tall"); fails++; }
        else {
            px[2] = fcx[lo]; pz[2] = fcz[lo];
            px[3] = fcx[hi]; pz[3] = fcz[hi];
            px[1] = px[0] = -1;
            {   /* the low forest's edge (a cell of it beside one outside), and a flat cell outside near it */
                int x, z, best = 1 << 30;
                for (z = 0; z < GN; z++)
                    for (x = 0; x < GN; x++) {
                        int dd = (x - px[2]) * (x - px[2]) + (z - pz[2]) * (z - pz[2]);
                        if (CELL(fid, x, z) == lo && dd < best && (!CELL(fmask, x + 1, z) || !CELL(fmask, x - 1, z) || !CELL(fmask, x, z + 1) || !CELL(fmask, x, z - 1))) {
                            best = dd; px[1] = x; pz[1] = z;
                        }
                    }
                best = 1 << 30;
                for (z = 0; z < GN; z++)
                    for (x = 0; x < GN; x++) {
                        int dd = (x - px[2]) * (x - px[2]) + (z - pz[2]) * (z - pz[2]), i, j, flat = 1;
                        if (CELL(fmask, x, z) || CELL(hraw, x, z) < SEA + 4 || dd >= best) continue;
                        for (j = -2; j <= 2; j++) for (i = -2; i <= 2; i++) if (CELL(fmask, x + i, z + j) || abs(CELL(hgtg, x + i, z + j) - CELL(hgtg, x, z)) > 6) flat = 0;
                        if (flat) { best = dd; px[0] = x; pz[0] = z; }
                    }
            }
            opt_sprites = 1; opt_sun = 1; sun_tod = 0; sun_frac = 0;
            for (sc = 0; sc < 4; sc++) {
                camera c;
                char pre[600];
                int x, y, top = SH, bot = -1, vbot = -1;
                i64 hx, hz;
                if (px[sc] < 0) { printf("forest %s: no such cell\n", name[sc]); fails++; continue; }
                hx = (i64)px[sc] * 256 + 128; hz = (i64)pz[sc] * 256 + 128;
                nmoam = 1;
                moam[0] = (msprite){ 7, MS_SHOW | MS_SHADOW | MS_GROUND, (int32_t)hx, (int32_t)hz, 0, 256, 0, 0, 16, 0, 0, 0, 0, 0, 4 };
                sil_pal = 0;
                {   /* the first bearing with a clear view: the camera over the drawn surface, nothing between */
                    int az, clear = 0;
                    for (az = 0; az < 1024 && !clear; az += 32) {
                        int t;
                        objmock_cam(&c, hx, hz, ground8(hx, hz), OMDIST, OMELEV, az);
                        clear = 1;
                        for (t = 0; t <= 16 && clear; t++) {             /* camera to the hero's head (~1.4 cells up) */
                            double f = t / 20.0;
                            i64 qx = c.x + (i64)((hx - c.x) * f), qz = c.z + (i64)((hz - c.z) * f);
                            double qy = c.y + ((ground8(hx, hz) * HS / 256.0 + 360) - c.y) * f;
                            if (qy < rground8(qx, qz) * HS / 256.0 + 64) clear = 0;
                        }
                    }
                }
                snprintf(pre, sizeof pre, "%s/forest_%s", dir, name[sc]);
                frame(&c, 0, -1, pre);
                for (y = 0; y < SH; y++)
                    for (x = 0; x < SW; x++) {
                        if (!fb_hm[y][x]) continue;
                        if (y < top) top = y;
                        if (y > bot) bot = y;
                        if (fb_o[y][x] && fb_o[y][x] != 16 + 15 && y > vbot) vbot = y;
                    }
                printf("forest %-9s cell (%3d, %3d), body %2d units over the ground: the hero %3d pixels, %3d showing%s, silhouette %3d drawn\n",
                       name[sc], px[sc], pz[sc], CELL(fid, px[sc], pz[sc]) && !FPINE(CELL(fid, px[sc], pz[sc])) ? ffloor[CELL(fid, px[sc], pz[sc])] : 0, sil_mask, sil_vis,
                       sil_vis && bot > top ? (vbot - top) * 100 / (bot - top) <= 45 ? " (its top only)" : "" : "", sil_drawn);
                if (!sil_mask) fails++;
                else if (sc == 0 && (sil_vis * 10 < sil_mask * 9 || sil_drawn)) fails++;
                /* (the pixel share's bound was 45% while the models were drawn inside out; drawn right, the
                   big head's near faces show 37 of 79 pixels, 47%: 50% now. Its top only is the height test) */
                else if (sc == 2 && (!sil_vis || sil_vis * 100 > sil_mask * 50 || (vbot - top) * 100 > (bot - top) * 45 || sil_drawn)) fails++;
                else if (sc == 3 && (sil_vis * 10 >= sil_mask || !sil_drawn)) fails++;
            }
            sil_pal = -1; nmoam = 0;
        }
        printf("%s forest\n", fails ? "FAIL" : "PASS");
        return fails ? 1 : 0;
    }
    if (!strcmp(argv[a], "globecheck")) {
        /* the globe's sun against the sky's rules: at the equator the flat world's sun; at the north
           pole a constant height, the declination; at noon 90 - |latitude - declination| up; and the
           sun due south at noon north of the declination (in -z... +z is south). -globebreak: the
           latitude's sign flipped, must fail */
        int fails = 0, h, la;
        double d = opt_tilt * 360.0 / 1024, worst = 0;
        opt_globe = 1;
        for (h = 0; h < 1024; h += 8) {                  /* the equator */
            double sv[3], a = h * 2 * M_PI / 1024, t = opt_tilt * 2 * M_PI / 1024;
            sun_at(h, opt_zeq, sv);
            worst = fmax(worst, fabs(sv[0] + sin(a) * cos(t)) + fabs(sv[1] - cos(a) * cos(t)) + fabs(sv[2] + sin(t)));
        }
        printf("globe: the equator's sun differs from the flat world's by %.2g at most\n", worst);
        if (worst > 1e-9) fails++;
        worst = 0;
        for (h = 0; h < 1024; h += 8) {                  /* the north pole: -z is north, latitude +90 at z = zeq - 512 */
            double sv[3];
            sun_at(h, opt_zeq - opt_worldc / 4.0, sv);
            worst = fmax(worst, fabs(asin(sv[1]) * 180 / M_PI - d));
        }
        printf("globe: at the north pole the sun's height is the declination (%.1f deg) within %.2g deg all day\n", d, worst);
        if (worst > 1e-6) fails++;
        worst = 0;
        for (la = -80; la <= 80; la += 10) {             /* noon: 90 - |latitude - declination| */
            double sv[3], z = opt_zeq - la * (opt_worldc / 4.0) / 90;
            sun_at(0, z, sv);
            worst = fmax(worst, fabs(asin(sv[1]) * 180 / M_PI - (90 - fabs(la - d))));
        }
        printf("globe: the noon sun's height is 90 - |latitude - declination| within %.2g deg, 80 S to 80 N\n", worst);
        if (worst > 1e-6) fails++;
        worst = 0;
        for (la = -80; la <= 80; la += 20)               /* the stars: the celestial pole stands at the latitude, all night */
            for (h = 0; h < 1024; h += 64) {
                double sv[3];
                cam_zq = (i64)((opt_zeq - la * (opt_worldc / 4.0) / 90) * 256);
                sky_dir(h, 256, sv);                     /* declination +90: the north celestial pole */
                worst = fmax(worst, fabs(asin(sv[1]) * 180 / M_PI - la));
                if (la > 0) worst = fmax(worst, fabs(sv[0]) + (sv[2] > 1e-9 ? 1 : 0));   /* and due north (-z) */
            }
        printf("globe: the stars' north pole stands at the latitude, due north, at every hour, within %.2g\n", worst);
        if (worst > 0.01) fails++;                       /* (the camera's z in Q8: ~0.0007 deg of latitude) */
        printf(fails ? "FAIL globe\n" : "PASS globe\n");
        return fails ? 1 : 0;
    }
    if (!strcmp(argv[a], "world")) return world_test();
    if (!strcmp(argv[a], "fogcheck")) return fog_test();
    if (!strcmp(argv[a], "animcheck")) return anim_test();
    if (!strcmp(argv[a], "skytest")) {
        /* the constellations by where you stand: each one's best night (its lowest star's height, the highest that
           gets over a day) from the world's northernmost and southernmost latitudes and its equator */
        static const char *site[3] = { "the far north", "the equator", "the far south" };
        int k, q, h, i;
        double zs[3];
        zs[0] = opt_zeq - GN / 4.0; zs[1] = opt_zeq; zs[2] = opt_zeq + GN / 4.0;
        stars_scatter();
        memset(&sky_camv, 0, sizeof sky_camv);
        printf("skytest: %d stars, %d constellations; the stars' latitude rate %.3f\n", nstar, nskycon, opt_skylat >= 0 ? opt_skylat : opt_skyk);
        for (k = 0; k < nskycon; k++) {
            printf("  %-16s", skycons[k].name);
            for (q = 0; q < 3; q++) {
                double best = -9;
                cam_zq = (i64)(zs[q] * 256);
                for (h = 0; h < 1024; h += 4) {
                    double lo = 9, sv[3];
                    sun_tod = h;
                    for (i = 0; i < skycons[k].n; i++) {
                        star_dir(skycons[k].a[i], sv); if (sv[1] < lo) lo = sv[1];
                        star_dir(skycons[k].b[i], sv); if (sv[1] < lo) lo = sv[1];
                    }
                    if (lo > best) best = lo;
                }
                printf("  %s: %s (%.0f deg)", site[q], best > 0.05 ? "all of it up" : best > -0.05 ? "on the horizon" : "never all up", asin(best) * 180 / M_PI);
            }
            printf("\n");
        }
        return 0;
    }
    if (!strcmp(argv[a], "boundtest") && argc - a == 2) return bound_test(argv[a + 1]);
    if (!strcmp(argv[a], "roofgame") && argc - a == 4) {
        /* roofgame dir "x,z x,z ..." expect: the world engine's hero (the game's: 2x, the pad's Y held, its heading set
           toward the next point as the game sets it) along the path, the core's orbit camera as r3d_game has it
           (18 back, 11 up, pitch 59; the floor rule; then w_cam_roof), a picture a third step (20 a second):
           dir/gNNN.png. expect: 1 it must reach the last point, 0 it must be stopped before it. A line a picture
           with ROOFGAMEDBG */
        const char *dir = argv[a + 1], *p = argv[a + 2];
        int expect = atoi(argv[a + 3]), np = 0, used, cur = 1, step, f = 0, reached = 0, onroof = 0, under = 0, maxlow = 0;
        double px[32], pz[32];
        while (np < 32 && sscanf(p, "%lf,%lf%n", &px[np], &pz[np], &used) == 2) { np++; p += used; }
        if (np < 2 || !opt_tin) { printf("roofgame: two points at least, and -tin\n"); return 1; }
        opt_sprites = 1;
        w_reset(); w_choose_pass(); pass_build();
        wlive[0] = (wsprite){ (int32_t)(px[0] * 256), (int32_t)(pz[0] * 256), 0, 0, 0, 0, 32, 7, WF_SHOWN | WF_SITS | WF_MOVES | WF_COLLIDES | WF_PAD, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0 };
        wst[0] = (wastate){ 3, WAC_RUN | WAC_MOTION, 12, 0 };
        wan[3] = (wanim){ 1, 4, 4, WA_LOOP, 0, 0, 0, 6, 1, 16 };
        wreg.cam_mode = 2; wreg.follow = 0; wreg.padslot = 0; wreg.back = 18 * 256; wreg.up = 11 * 256; wreg.pitch = 59;
        for (step = 0; step < 6000 && !reached; step++) {
            double hx = wlive[0].x / 256.0, hz = wlive[0].z / 256.0, dx = px[cur] - hx, dz = pz[cur] - hz;
            int yaw;
            if (hypot(dx, dz) < 0.3) { if (++cur >= np) { reached = 1; break; } dx = px[cur] - hx; dz = pz[cur] - hz; }
            yaw = (int)lrint(atan2(-dz, dx) * 512 / M_PI) & 1023;
            wlive[0].yaw = (uint16_t)yaw;
            if (!step) wreg.yaw = (uint16_t)((yaw + 256) & 1023);
            {   /* the camera's heading eases round behind the hero (the game: L/R; here so the walk is seen) */
                int want = (yaw + 256) & 1023, d = (want - wreg.yaw) & 1023;
                if (d > 512) d -= 1024;
                wreg.yaw = (uint16_t)((wreg.yaw + (d > 6 ? 6 : d < -6 ? -6 : d)) & 1023);
            }
            wreg.pad = PAD_Y;
            w_step();
            if ((wres[0].status & WR_BLOCKED) && step > 30 && hypot(wlive[0].x / 256.0 - hx, wlive[0].z / 256.0 - hz) < 1e-6) {
                static int stuck; if (++stuck > 90) break;
            }
            if (step % 3 == 2) {
                camera c;
                char pre[600];
                int rf;
                i64 g1, g2, fy, floor_y;
                w_snapshot(&c);
                g1 = ground8(wp[0].x, wp[0].z); g2 = ground8(c.x, c.z); fy = wp[0].h8 * HS / 256;   /* (emu/r3d.c's floor: 16 cells over the ground) */
                floor_y = (g1 > g2 ? g1 : g2) * HS / 256 + 16 * 256;
                if (c.y < floor_y) {
                    double a0 = atan2((double)(c.y - fy), (double)wreg.back), a1 = atan2((double)(floor_y - fy), (double)wreg.back);
                    c.y = floor_y; c.pitch = (c.pitch + (int)lrint((a1 - a0) * 512 / M_PI)) & 1023;
                }
                if (!getenv("ROOFGAMENOCAM")) w_cam_roof(&c);
                ring_on = 1; ring_x = wp[0].x; ring_z = wp[0].z;
                w_ground(wp[0].x, wp[0].z, wp[0].h8, &rf);
                {   double t2, u2, l2; int ov = roof_at(wp[0].x / 256.0, wp[0].z / 256.0, &t2, &u2, &l2);
                    onroof += rf; under += ov && !rf; maxlow += wcam_low;
                    if (getenv("ROOFGAMEDBG")) printf("g%03d: hero (%.1f, %.1f) height %.1f %s; camera (%.1f, %.1f) %.1f cells up, pitch %d, tunnel %.2f, boom %.2f\n", f, wp[0].x / 256.0, wp[0].z / 256.0, wp[0].h8 / 256.0,
                                                       rf ? "on a roof" : ov ? "under a roof" : "the ground", c.x / 256.0, c.z / 256.0, (c.y - fy) / 256.0, c.pitch > 512 ? c.pitch - 1024 : c.pitch, wcam_t, wcam_k); }
                anim_t = f;
                snprintf(pre, sizeof pre, "%s/g%03d", dir, f);
                frame(&c, f & 1, f ? (f - 1) & 1 : -1, pre);
                f++;
            }
        }
        printf("roofgame: %d steps, %d pictures; the hero at (%.1f, %.1f), height %.1f: %s the last point; on a roof %d pictures, under one %d, the camera moved %d: %s\n", step, f,
               wlive[0].x / 256.0, wlive[0].z / 256.0, wp[0].h8 / 256.0, reached ? "reached" : "stopped before", onroof, under, maxlow, reached == expect ? "PASS" : "FAIL");
        return reached == expect ? 0 : 1;
    }
    if (!strcmp(argv[a], "objmock") && argc - a == 2) return objmock(argv[a + 1]);
    if (!strcmp(argv[a], "wfly") && argc - a == 3) return world_fly(argv[a + 1], atoi(argv[a + 2]));
    if (!strcmp(argv[a], "sshadows") && argc - a == 1) {
        /* the models' shadows against a ray cast: cameras round each town at
         * several sun heights; each ground pixel is taken back to the world
         * point it shows (its depth, the camera undone, the curve added
         * back) and a ray from there toward the sun is tested against every
         * model face; in shadow if one is hit. Compared with the raster's
         * marks away from the shadow's edges (pixels whose 8 neighbours all
         * agree). -sshadowbreak (the shadow along a mirrored sun) must fail */
        static int8_t truth[SH][SW];
        static const int times[] = { 960, 40, 100, 140, 170 };
        long tp = 0, fn = 0, fp = 0;
        int town, ti, yi, x, y, ntown = 0, tx[8], tz[8];
        opt_sprites = 1; opt_sun = 1;
        fly_sprites_init();
        for (x = 0; x < nmoam; x++) if (moam[x].mesh == 0 && ntown < 8) { tx[ntown] = moam[x].x; tz[ntown] = moam[x].z; ntown++; }
        if (getenv("SSNOSHIP")) moam[ship_slot].flags &= (uint8_t)~MS_SHADOW;   /* (diagnosis: the ship casting nothing) */
        for (town = 0; town < ntown; town++)
            for (ti = 0; ti < (int)(sizeof times / sizeof times[0]); ti++)
                for (yi = 0; yi < 3; yi++) {
                    camera c;
                    stats st;
                    double sun[3], sy, cy, sp, cp;
                    int i, k;
                    c.yaw = (yi * 341 + 100) & 1023; c.pitch = 120;
                    c.x = tx[town] - ((12 * 256 * (i64)SIN[c.yaw]) >> 14);
                    c.z = tz[town] - ((12 * 256 * (i64)SIN[(c.yaw + 256) & 1023]) >> 14);
                    c.y = rground8(c.x, c.z) * HS / 256 + 8 * 256;
                    sun_tod = times[ti];
                    fly_ship(&c, 0);
                    memset(&st, 0, sizeof st);
                    ntri = 0;
                    for (i = 0; i < RTX * RTY; i++) nbin[i] = 0;
                    gather(&c, &st);
                    raster(&st);
                    sun_q14(c.x, sun);
                    if (sun[1] <= 0.14) continue;                /* models cast nothing below ~8 degrees */
                    sy = SIN[c.yaw & 1023] / 16384.0; cy = SIN[(c.yaw + 256) & 1023] / 16384.0;
                    sp = SIN[c.pitch & 1023] / 16384.0; cp = SIN[(c.pitch + 256) & 1023] / 16384.0;
                    for (y = 0; y < SH; y++)
                        for (x = 0; x < SW; x++) {
                            double cz, cxx, cyy, z1, dyy, dxx, dzz, P[3];
                            truth[y][x] = -1;
                            if (!fb_m[y][x] || (fb_tw[y][x] != 1 && fb_tw[y][x] != 3) || !fb_z[y][x]) continue;   /* ground: 1, or 3 a low wood's top (2: scenery) */
                            cz = 16777216.0 / fb_z[y][x];
                            cxx = ((x * 16 + 8) - CX16) * cz / (opt_focal * 16.0);
                            cyy = (CY16 - (y * 16 + 8)) * cz / (opt_focal * 16.0);
                            dyy = cyy * cp - cz * sp; z1 = cyy * sp + cz * cp;
                            dxx = cxx * cy + z1 * sy; dzz = -cxx * sy + z1 * cy;
                            P[0] = (c.x + dxx) / 256.0; P[2] = (c.z + dzz) / 256.0;
                            P[1] = (c.y + dyy + curve_drop((i64)(dxx * dxx + dzz * dzz))) / 256.0;
                            truth[y][x] = 0;
                            {   /* in a forest's own shade (its top between it and the sun): left out, as no
                                   forest casts a shadow yet; the models' shadows stop on the forest's top */
                                double tt;
                                for (tt = 0.3; tt < 12 && truth[y][x] == 0; tt += 0.25) {
                                    double qx = P[0] + sun[0] * tt, qy = P[1] + sun[1] * tt, qz = P[2] + sun[2] * tt;
                                    i64 top = rground8((i64)(qx * 256), (i64)(qz * 256)), gnd = ground8((i64)(qx * 256), (i64)(qz * 256));
                                    if (top > gnd && qy < top * HS / 65536.0) truth[y][x] = -1;
                                }
                                if (truth[y][x] < 0) continue;
                            }
                            for (k = 0; k < nswtri && !truth[y][x]; k++) {
                                const double *A = swtri[k][0], *B = swtri[k][1], *C = swtri[k][2];
                                double e1[3] = { B[0] - A[0], B[1] - A[1], B[2] - A[2] }, e2[3] = { C[0] - A[0], C[1] - A[1], C[2] - A[2] };
                                double d[3] = { sun[0], sun[1], sun[2] }, pv[3], tv[3], qv[3], det, u, v, t;
                                pv[0] = d[1] * e2[2] - d[2] * e2[1]; pv[1] = d[2] * e2[0] - d[0] * e2[2]; pv[2] = d[0] * e2[1] - d[1] * e2[0];
                                det = e1[0] * pv[0] + e1[1] * pv[1] + e1[2] * pv[2];
                                if (fabs(det) < 1e-12) continue;
                                tv[0] = P[0] - A[0]; tv[1] = P[1] - A[1]; tv[2] = P[2] - A[2];
                                u = (tv[0] * pv[0] + tv[1] * pv[1] + tv[2] * pv[2]) / det;
                                if (u < 0 || u > 1) continue;
                                qv[0] = tv[1] * e1[2] - tv[2] * e1[1]; qv[1] = tv[2] * e1[0] - tv[0] * e1[2]; qv[2] = tv[0] * e1[1] - tv[1] * e1[0];
                                v = (d[0] * qv[0] + d[1] * qv[1] + d[2] * qv[2]) / det;
                                if (v < 0 || u + v > 1) continue;
                                t = (e2[0] * qv[0] + e2[1] * qv[1] + e2[2] * qv[2]) / det;
                                if (t > 0.05) truth[y][x] = 1;
                            }
                        }
                    if (getenv("SSDIR")) {   /* SSDIR=dir: the picture, both in shadow dark, the ray cast's only red, the raster's only blue */
                        static uint8_t rgb[SW * SH * 3];
                        char p[512];
                        int kk;
                        for (y = 0; y < SH; y++)
                            for (x = 0; x < SW; x++) {
                                int tr = truth[y][x] == 1, mk = fb_sm[y][x] && truth[y][x] >= 0;
                                for (kk = 0; kk < 3; kk++) {
                                    int o = PAL1[fb_m[y][x]][kk] + ADD3[fb_l[y][x]][kk];
                                    rgb[(y * SW + x) * 3 + kk] = (uint8_t)((o > 31 ? 31 : o) * 255 / 31);
                                }
                                if (tr && mk) { rgb[(y * SW + x) * 3] /= 3; rgb[(y * SW + x) * 3 + 1] /= 3; rgb[(y * SW + x) * 3 + 2] /= 3; }
                                else if (tr) { rgb[(y * SW + x) * 3] = 255; rgb[(y * SW + x) * 3 + 1] = 0; rgb[(y * SW + x) * 3 + 2] = 0; }
                                else if (mk) { rgb[(y * SW + x) * 3] = 0; rgb[(y * SW + x) * 3 + 1] = 64; rgb[(y * SW + x) * 3 + 2] = 255; }
                            }
                        snprintf(p, sizeof p, "%s/ss_%d_%d_%d.png", getenv("SSDIR"), town, times[ti], yi);
                        write_png(p, rgb, SW, SH, 2);
                    }
                    for (y = 2; y < SH - 2; y++)
                        for (x = 2; x < SW - 2; x++) {
                            int j, ii, edge = 0;
                            if (truth[y][x] < 0) continue;
                            for (j = -2; j <= 2; j++) for (ii = -2; ii <= 2; ii++) edge |= truth[y + j][x + ii] != truth[y][x];   /* 2 pixels from an edge: either answer is fair */
                            if (edge) continue;
                            tp += truth[y][x] && fb_sm[y][x]; fn += truth[y][x] && !fb_sm[y][x]; fp += !truth[y][x] && fb_sm[y][x];
                        }
                }
        printf("sshadows: %d towns x %d times x 3 views; 2+ pixels from an edge: %ld pixels in shadow by the ray cast, "
               "the raster marks %.1f%% of them, and %.1f%% of its marks are in shadow\n", ntown, (int)(sizeof times / sizeof times[0]),
               tp + fn, tp + fn ? 100.0 * tp / (tp + fn) : 0.0, tp + fp ? 100.0 * tp / (tp + fp) : 0.0);
        if (tp + fn < 500 || tp * 20 < (tp + fn) * 19 || tp * 20 < (tp + fp) * 19) { printf("FAIL sprite shadows\n"); return 1; }   /* 95% both ways */
        printf("PASS sprite shadows\n");
        return 0;
    }
    if (!strcmp(argv[a], "shadows") && argc - a == 1) {
        /* the sweep against a ray march in doubles: from random vertices
         * toward the sun, in 1/8-cell steps over two laps of the wrapped
         * world, bilinear heights; in shadow if any is above the ray. The
         * sweep's vertex counts as shadowed at 8/16 or more. Several times
         * of day; -shadowbreak (the shadow line falling twice as fast) must fail */
        static const int times[] = { 949, 60, 120, 160, 180, 800, 740 };
        int ti, bad_t = 0;
        uint32_t rs = 4242;
        for (ti = 0; ti < (int)(sizeof times / sizeof times[0]); ti++) {
            int k, agree = 0, shadowed = 0, n = 3000, edge = 0;
            double sx, sy, sz, hl, tanE, ux, uz, hr;
            sun_tod = times[ti];
            shadow_sweep(128 * 256);
            hr = cam_hour(128 * 256) * 2 * M_PI / 1024;  /* the hour at the sweep's longitude (any world size) */
            sx = -sin(hr) * cos(opt_tilt * 2 * M_PI / 1024);
            sy = cos(hr) * cos(opt_tilt * 2 * M_PI / 1024);
            sz = -sin(opt_tilt * 2 * M_PI / 1024);
            if (sy <= 0.02) continue;
            hl = sqrt(sx * sx + sz * sz); tanE = sy / hl; ux = sx / hl; uz = sz / hl;
            for (k = 0; k < n; k++) {
                int x = (int)((rs = rs * 1103515245u + 12345u) >> 8) & (GN - 1);
                int z = (int)((rs = rs * 1103515245u + 12345u) >> 8) & (GN - 1);
                double h0 = CELL(hgt, x, z), d;
                int truth, got = CELL(shad, x, z) >= 8;
                double maxgap = -1e9;
                for (d = 0.5; d < 2 * GN; d += 0.125) {
                    double px = x + ux * d, pz = z + uz * d, fx = floor(px), fz = floor(pz), ax = px - fx, az = pz - fz;
                    int ix = (int)fx, iz = (int)fz;
                    double hh = (1 - ax) * (1 - az) * CELL(hgt, ix, iz) + ax * (1 - az) * CELL(hgt, ix + 1, iz)
                              + (1 - ax) * az * CELL(hgt, ix, iz + 1) + ax * az * CELL(hgt, ix + 1, iz + 1);
                    double ray = h0 + d * tanE * 256.0 / HS, gap = hh - ray;
                    if (gap > maxgap) maxgap = gap;
                    if (ray > 300) break;                /* above every height */
                }
                truth = maxgap > opt_soft / 2.0;                 /* the sweep's 8/16: half the soft edge under */
                if (fabs(maxgap - opt_soft / 2.0) < 2) { edge++; continue; }   /* within 2 height units of that: either answer is fair */
                agree += truth == got; shadowed += truth;
            }
            printf("shadows at time %4d (sun %2.0f deg up): %d clear-cut vertices, %.1f%% in shadow, sweep agrees on %.1f%% (%d grazing skipped)\n",
                   times[ti], asin(sy) * 180 / M_PI, n - edge, 100.0 * shadowed / (n - edge), 100.0 * agree / (n - edge), edge);
            if (edge * 2 > n || agree * 100 < (n - edge) * 97) bad_t++;   /* too few clear cases is a failure too */
        }
        if (bad_t) { printf("FAIL shadows: the sweep disagrees with the ray march at %d times\n", bad_t); return 1; }
        printf("PASS shadows\n");
        return 0;
    }
    if (!strcmp(argv[a], "cull") && argc - a == 2) {
        /* random cameras (low and high, level and steep, any heading):
         * each rendered with block culling and without; the pictures must
         * be identical, and the work saved is reported */
        static uint8_t m0[SH][SW], l0[SH][SW];
        int n = atoi(argv[a + 1]), f, bad = 0, i;
        uint32_t rs = 777;
        double g[2] = { 0 }, d[2] = { 0 }, ck[2] = { 0 }, bl = 0, bc = 0, cmax[2] = { 0 };
#define CRND(k) ((rs = rs * 1103515245u + 12345u), (int)((rs >> 8) % (uint32_t)(k)))
        for (f = 0; f < n; f++) {
            camera c;
            stats s;
            int gx, gz, top = 0, j, pass;
            c.x = (i64)(64 + CRND(128)) * 256 + CRND(256); c.z = (i64)(64 + CRND(128)) * 256 + CRND(256);
            gx = (int)(c.x >> 8); gz = (int)(c.z >> 8);
            for (j = -2; j <= 2; j++) for (i = -2; i <= 2; i++) if (CELL(hgt, gx + i, gz + j) > top) top = CELL(hgt, gx + i, gz + j);
            c.y = (i64)top * HS + 128 + (i64)CRND(f & 1 ? 40 * 256 : 6 * 256);   /* half low, half high */
            c.yaw = CRND(1024); c.pitch = (CRND(240) - 60) & 1023;               /* a little up to steeply down */
            if (opt_sprites) { if (!f) fly_sprites_init(); fly_ship(&c, f); }   /* the sprites too: their boxes and their shadows' */
            for (pass = 0; pass < 2; pass++) {
                memset(&s, 0, sizeof s);
                opt_cull = !pass;
                ntri = 0;
                for (i = 0; i < RTX * RTY; i++) nbin[i] = 0;
                gather(&c, &s);
                raster(&s);
                g[pass] += s.gen; d[pass] += s.drawn; ck[pass] += clocks(&s);
                if (clocks(&s) > cmax[pass]) cmax[pass] = clocks(&s);
                if (!pass) { bl += s.blocks; bc += s.bculled; memcpy(m0, fb_m, sizeof m0); memcpy(l0, fb_l, sizeof l0); continue; }
                if (memcmp(m0, fb_m, sizeof m0) || memcmp(l0, fb_l, sizeof l0)) {
                    int x, y, px = 0;
                    for (y = 0; y < SH; y++) for (x = 0; x < SW; x++) px += m0[y][x] != fb_m[y][x] || l0[y][x] != fb_l[y][x];
                    if (bad < 5) printf("  camera %d differs: %d pixels\n", f, px);
                    bad++;
                }
            }
        }
#undef CRND
        opt_cull = 1;
        printf("cull: %d cameras; blocks %.0f a frame, %.0f%% culled\n", n, bl / n, bl ? 100.0 * bc / bl : 0.0);
        printf("  triangles generated %.0f -> %.0f a frame (%.0f%% fewer), drawn %.0f -> %.0f\n",
               g[1] / n, g[0] / n, 100.0 * (1 - g[0] / g[1]), d[1] / n, d[0] / n);
        printf("  clocks %.2f -> %.2f ms a frame (worst %.2f -> %.2f)\n", ck[1] / n / 96000.0, ck[0] / n / 96000.0, cmax[1] / 96000.0, cmax[0] / 96000.0);
        if (bad) { printf("FAIL culling: %d of %d pictures differ\n", bad, n); return 1; }
        printf("PASS culling: every picture identical\n");
        return 0;
    }
    if ((!strcmp(argv[a], "mpops") || !strcmp(argv[a], "kpops")) && argc - a == 2) {
        int kp = !strcmp(argv[a], "kpops");
        long pxch = 0, ltch = 0, wch = 0, wjump = 0, wlflip = 0;
        int step = getenv("MPSTEP") ? atoi(getenv("MPSTEP")) : 32;   /* kpops: the camera stays; only the slide moves, as if it had (a jump is a switch) */
        /* pops while moving: each camera of the flight's circle and the same camera an
         * eighth of a cell further along its heading; an 8 x 8 area whose mean colour moves 3+
         * between the two is a jump (smooth motion moves an area's mean by a fraction) */
        static uint8_t m0[SH][SW], l0[SH][SW];
        int n = atoi(argv[a + 1]), f, i, pass;
        long bpop = 0;
        for (f = 0; f < n; f++) {
            camera c;
            stats s;
            int ang = f * 1024 / n, gx, gz, top = 0, j;
            double th = ang * 2 * M_PI / 1024;
            c.x = (i64)((128 + 60 * cos(th)) * 256); c.z = (i64)((128 + 60 * sin(th)) * 256);
            gx = (int)(c.x >> 8); gz = (int)(c.z >> 8);
            for (j = -6; j <= 6; j++) for (i = -6; i <= 6; i++) if (CELL(hgt, gx + i, gz + j) > top) top = CELL(hgt, gx + i, gz + j);
            c.y = (i64)top * HS + (i64)((8 + 3 * sin(th * 3)) * 256);
            if (getenv("POPALT")) c.y = rground8(c.x, c.z) * HS / 256 + (i64)(atof(getenv("POPALT")) * 256);   /* walking height, cells over the ground */
            c.yaw = (768 - ang) & 1023; c.pitch = 56;
            for (pass = 0; pass < 2; pass++) {
                if (pass && kp) opt_kshift = -32;
                else if (pass) { c.x += (step * (i64)SIN[c.yaw & 1023]) >> 14; c.z += (step * (i64)SIN[(c.yaw + 256) & 1023]) >> 14; }
                memset(&s, 0, sizeof s);
                ntri = 0;
                for (i = 0; i < RTX * RTY; i++) nbin[i] = 0;
                gather(&c, &s);
                raster(&s);
                sky_fill();
                opt_kshift = 0;
                if (!pass) { memcpy(m0, fb_m, sizeof m0); memcpy(l0, fb_l, sizeof l0); continue; }
                {
                    int px2, py2;
                    long here = 0;
                    for (py2 = 0; py2 < SH; py2++) for (px2 = 0; px2 < SW; px2++) here += m0[py2][px2] != fb_m[py2][px2];
                    pxch += here;
                    for (py2 = 0; py2 < SH; py2++)
                        for (px2 = 0; px2 < SW; px2++) {
                            int w0 = m0[py2][px2] == 1 || m0[py2][px2] == 2, w1 = fb_m[py2][px2] == 1 || fb_m[py2][px2] == 2;
                            wlflip += w0 != w1 && m0[py2][px2] && fb_m[py2][px2];   /* water <-> ground */
                        }
                    if (getenv("CFDIR")) {                   /* (diagnosis) the water<->ground flips, cyan, where there are many */
                        static uint8_t rgb[SW * SH * 3];
                        long nf = 0;
                        int kk;
                        char pth[512];
                        for (py2 = 0; py2 < SH; py2++)
                            for (px2 = 0; px2 < SW; px2++) {
                                int w0 = m0[py2][px2] == 1 || m0[py2][px2] == 2, w1 = fb_m[py2][px2] == 1 || fb_m[py2][px2] == 2;
                                int ch = w0 != w1 && m0[py2][px2] && fb_m[py2][px2];
                                nf += ch;
                                for (kk = 0; kk < 3; kk++) {
                                    int o = PAL1[m0[py2][px2]][kk] + ADD3[l0[py2][px2]][kk];
                                    rgb[(py2 * SW + px2) * 3 + kk] = ch ? (kk == 0 ? 0 : 255) : (uint8_t)((o > 31 ? 31 : o) * 255 / 31);
                                }
                            }
                        if (nf > 40) { snprintf(pth, sizeof pth, "%s/cf%03d_%ld.png", getenv("CFDIR"), f, nf); write_png(pth, rgb, SW, SH, 2); }
                    }
                    for (py2 = 0; py2 < SH; py2++)
                        for (px2 = 0; px2 < SW; px2++)
                            if (m0[py2][px2] == fb_m[py2][px2] && l0[py2][px2] != fb_l[py2][px2]) {
                                ltch++;
                                wch += m0[py2][px2] == 1 || m0[py2][px2] == 2;   /* on water */
                            }
                    {   /* water areas (8 x 8, 48+ water pixels both times) whose mean light level jumps a quarter level or more */
                        int bx2, by2, xx2, yy2;
                        for (by2 = 0; by2 < SH / 8; by2++)
                            for (bx2 = 0; bx2 < SW / 8; bx2++) {
                                int nw0 = 0, nw1 = 0, s0 = 0, s1 = 0;
                                for (yy2 = by2 * 8; yy2 < by2 * 8 + 8; yy2++)
                                    for (xx2 = bx2 * 8; xx2 < bx2 * 8 + 8; xx2++) {
                                        if (m0[yy2][xx2] == 1 || m0[yy2][xx2] == 2) { nw0++; s0 += l0[yy2][xx2]; }
                                        if (fb_m[yy2][xx2] == 1 || fb_m[yy2][xx2] == 2) { nw1++; s1 += fb_l[yy2][xx2]; }
                                    }
                                if (nw0 >= 48 && nw1 >= 48 && fabs((double)s0 / nw0 - (double)s1 / nw1) >= 0.25) wjump++;
                            }
                    }
                    if (getenv("WATERDIR")) {   /* the light-only changes on water, cyan, where there are many */
                        static uint8_t rgb[SW * SH * 3];
                        long wn = 0;
                        int kk;
                        char pth[512];
                        for (py2 = 0; py2 < SH; py2++)
                            for (px2 = 0; px2 < SW; px2++) {
                                int ch = m0[py2][px2] == fb_m[py2][px2] && l0[py2][px2] != fb_l[py2][px2] && (m0[py2][px2] == 1 || m0[py2][px2] == 2);
                                wn += ch;
                                for (kk = 0; kk < 3; kk++) {
                                    int o = PAL1[m0[py2][px2]][kk] + ADD3[l0[py2][px2]][kk];
                                    rgb[(py2 * SW + px2) * 3 + kk] = ch ? (kk == 0 ? 0 : 255) : (uint8_t)((o > 31 ? 31 : o) * 255 / 31);
                                }
                            }
                        if (wn > 150) { snprintf(pth, sizeof pth, "%s/w%03d_%ld.png", getenv("WATERDIR"), f, wn); write_png(pth, rgb, SW, SH, 2); }
                    }
                    if (getenv("POPDIR") && here > 40) {   /* the frames with the most: changed pixels in magenta */
                        static uint8_t rgb[SW * SH * 3];
                        char pth[512];
                        int kk;
                        for (py2 = 0; py2 < SH; py2++)
                            for (px2 = 0; px2 < SW; px2++)
                                for (kk = 0; kk < 3; kk++) {
                                    int o = PAL1[m0[py2][px2]][kk] + ADD3[l0[py2][px2]][kk], ch = m0[py2][px2] != fb_m[py2][px2];
                                    rgb[(py2 * SW + px2) * 3 + kk] = ch ? (kk == 1 ? 0 : 255) : (uint8_t)((o > 31 ? 31 : o) * 255 / 31);
                                }
                        snprintf(pth, sizeof pth, "%s/kpop%03d_%ld.png", getenv("POPDIR"), f, here);
                        write_png(pth, rgb, SW, SH, 2);
                    }
                }
                {
                    int bx, by, k, xx, yy;
                    for (by = 0; by < SH / 8; by++)
                        for (bx = 0; bx < SW / 8; bx++) {
                            long s0[3] = { 0 }, s1[3] = { 0 }, d = 0;
                            for (yy = by * 8; yy < by * 8 + 8; yy++)
                                for (xx = bx * 8; xx < bx * 8 + 8; xx++)
                                    for (k = 0; k < 3; k++) {
                                        int o0 = PAL1[m0[yy][xx]][k] + ADD3[l0[yy][xx]][k], o1 = PAL1[fb_m[yy][xx]][k] + ADD3[fb_l[yy][xx]][k];
                                        s0[k] += o0 > 31 ? 31 : o0; s1[k] += o1 > 31 ? 31 : o1;
                                    }
                            for (k = 0; k < 3; k++) d += labs(s0[k] - s1[k]);
                            if (d >= 3 * 64) bpop++;
                        }
                }
            }
        }
        printf("%s: %d cameras, %s %d/256 cell: 8x8 areas moving 3+: %.2f a frame; material changes %.1f px; light-only %.1f px (%.1f on water); water areas jumping 1/4 level+: %.2f; water<->ground flips %.1f px a frame%c",
               argv[a], n, kp ? "the slide moved" : "moved", kp ? 32 : step, (double)bpop / n, (double)pxch / n, (double)ltch / n, (double)wch / n, (double)wjump / n, (double)wlflip / n, 10);
        return 0;
    }
    if (!strcmp(argv[a], "pops") && argc - a == 2) {
        /* along the flight: render each camera with the rings where they
         * are and one step (4 cells) on, as they jump while flying; the
         * pixels whose colour changes are the pop */
        static uint8_t m0[SH][SW], l0[SH][SW];
        int n = atoi(argv[a + 1]), f, x, y;
        long diff = 0, dist = 0, bpop = 0, bcoast = 0;
        double bsum = 0;
        for (f = 0; f < n; f++) {
            camera c;
            stats s;
            int ang = f * 1024 / n, gx, gz, top = 0, i, j, pass;
            double th = ang * 2 * M_PI / 1024;
            c.x = (i64)((128 + 60 * cos(th)) * 256); c.z = (i64)((128 + 60 * sin(th)) * 256);
            gx = (int)(c.x >> 8); gz = (int)(c.z >> 8);
            for (j = -6; j <= 6; j++) for (i = -6; i <= 6; i++) if (CELL(hgt, gx + i, gz + j) > top) top = CELL(hgt, gx + i, gz + j);
            c.y = (i64)top * HS + (i64)((8 + 3 * sin(th * 3)) * 256);
            if (getenv("POPALT")) c.y = rground8(c.x, c.z) * HS / 256 + (i64)(atof(getenv("POPALT")) * 256);   /* walking height, cells over the ground */
            c.yaw = (768 - ang) & 1023; c.pitch = 56;
            for (pass = 0; pass < 2; pass++) {
                memset(&s, 0, sizeof s);
                opt_snap = pass ? 4 : 0;
                ntri = 0;
                for (i = 0; i < RTX * RTY; i++) nbin[i] = 0;
                gather(&c, &s);
                raster(&s);
                sky_fill();
                if (!pass) { memcpy(m0, fb_m, sizeof m0); memcpy(l0, fb_l, sizeof l0); continue; }
                if (getenv("POPDIR") && f % (n / 8 > 0 ? n / 8 : 1) == 0) {   /* POPDIR=dir: pictures, the changed pixels in magenta */
                    static uint8_t rgb[SW * SH * 3];
                    char p[512];
                    int k;
                    for (y = 0; y < SH; y++)
                        for (x = 0; x < SW; x++)
                            for (k = 0; k < 3; k++) {
                                int o = PAL1[m0[y][x]][k] + ADD3[l0[y][x]][k], ch = m0[y][x] != fb_m[y][x] || l0[y][x] != fb_l[y][x];
                                rgb[(y * SW + x) * 3 + k] = ch ? (k == 1 ? 0 : 255) : (uint8_t)((o > 31 ? 31 : o) * 255 / 31);
                            }
                    snprintf(p, sizeof p, "%s/pop%02d.png", getenv("POPDIR"), f);
                    write_png(p, rgb, SW, SH, 2);
                }
                {   /* what the eye calls a pop: an 8 x 8 area whose mean colour moves */
                    int bx, by, k, xx, yy;
                    for (by = 0; by < SH / 8; by++)
                        for (bx = 0; bx < SW / 8; bx++) {
                            long s0[3] = { 0 }, s1[3] = { 0 }, d = 0;
                            for (yy = by * 8; yy < by * 8 + 8; yy++)
                                for (xx = bx * 8; xx < bx * 8 + 8; xx++)
                                    for (k = 0; k < 3; k++) {
                                        int o0 = PAL1[m0[yy][xx]][k] + ADD3[l0[yy][xx]][k], o1 = PAL1[fb_m[yy][xx]][k] + ADD3[fb_l[yy][xx]][k];
                                        s0[k] += o0 > 31 ? 31 : o0; s1[k] += o1 > 31 ? 31 : o1;
                                    }
                            for (k = 0; k < 3; k++) d += labs(s0[k] - s1[k]);
                            bsum += d / 64.0;
                            if (d >= 3 * 64) {
                                int wat = 0, lnd = 0;   /* coastal: water and land both in the area */
                                for (yy = by * 8; yy < by * 8 + 8; yy++)
                                    for (xx = bx * 8; xx < bx * 8 + 8; xx++) { int mm = m0[yy][xx]; wat |= mm == 1 || mm == 2; lnd |= mm > 2 && mm != 15; }
                                bpop++; bcoast += wat && lnd;
                            }
                        }
                }
                for (y = 0; y < SH; y++)
                    for (x = 0; x < SW; x++)
                        if (m0[y][x] != fb_m[y][x] || l0[y][x] != fb_l[y][x]) {
                            int k, d = 0, o0, o1;
                            diff++;
                            for (k = 0; k < 3; k++) {
                                o0 = PAL1[m0[y][x]][k] + ADD3[l0[y][x]][k]; o1 = PAL1[fb_m[y][x]][k] + ADD3[fb_l[y][x]][k];
                                if (o0 > 31) o0 = 31;
                                if (o1 > 31) o1 = 31;
                                d += abs(o0 - o1);
                            }
                            dist += d;
                        }
            }
        }
        opt_snap = 0;
        printf("pops: %d cameras, %.2f%% of pixels change when the rings step, mean change %.2f (sum of 5-bit RGB) where they do, %.3f per pixel\n",
               n, 100.0 * diff / ((double)n * SW * SH), diff ? (double)dist / diff : 0.0, (double)dist / ((double)n * SW * SH));
        printf("pops: 8x8 areas whose mean colour moves 3+ (sum of RGB): %.2f a frame of 720 (%.2f coastal); mean move %.3f\n",
               (double)bpop / n, (double)bcoast / n, bsum / ((double)n * 720));
        return 0;
    }
    if (!strcmp(argv[a], "profile") && argc - a == 5) {   /* the stored heights along a line: profile x|z from to at (a row along x at z, or a column along z at x) */
        int i, from = atoi(argv[a + 2]), to = atoi(argv[a + 3]), at = atoi(argv[a + 4]);
        for (i = from; i <= to; i++) printf("%d ", argv[a + 1][0] == 'x' ? CELL(hraw, i, at) : CELL(hraw, at, i));
        printf("\n");
        return 0;
    }
    if (!strcmp(argv[a], "scan") && argc - a == 1) {      /* the world's coasts and flat ground, spread out: poses for the tests */
        int x, z, nc = 0, np = 0;
        for (z = 40; z < GN - 40 && (nc < 6 || np < 6); z += 61)
            for (x = 40; x < GN - 40; x += 61) {
                int h = CELL(hraw, x, z), dx, dz, mn = 255, mx = 0, sea_near = 0;
                for (dz = -8; dz <= 8; dz++)
                    for (dx = -8; dx <= 8; dx++) {
                        int v = CELL(hraw, x + dx, z + dz);
                        if (v < mn) mn = v;
                        if (v > mx) mx = v;
                        if (v < SEA && dz >= -4 && dz <= 4 && dx >= -4 && dx <= 4) sea_near = 1;
                    }
                if (nc < 6 && h >= SEA && h <= SEA + 12 && sea_near) { printf("coast %d %d height %d relief %d\n", x, z, h, mx - mn); nc++; }
                if (np < 6 && h >= SEA + 8 && h <= SEA + 60 && mx - mn <= 10 && !sea_near) { printf("plain %d %d height %d relief %d\n", x, z, h, mx - mn); np++; }
            }
        {   /* ravines: a land at least 4 above the sea, with banks 8 or more higher 6 cells off across x or z (a bridge's place) */
            int rx[4], rz[4], nr = 0, k, ok, dir;
            for (z = 40; z < GN - 40 && nr < 4; z += 2)
                for (x = 40; x < GN - 40 && nr < 4; x += 2) {
                    int h = CELL(hraw, x, z);
                    if (h < SEA + 4) continue;
                    for (dir = 0; dir < 2 && nr < 4; dir++) {
                        int ax = dir == 0 ? 6 : 0, az = dir == 0 ? 0 : 6;
                        if (CELL(hraw, x - ax, z - az) >= h + 8 && CELL(hraw, x + ax, z + az) >= h + 8) {
                            ok = 1;
                            for (k = 0; k < nr; k++) if (abs(rx[k] - x) + abs(rz[k] - z) < 150) ok = 0;
                            if (ok) {
                                rx[nr] = x; rz[nr] = z; nr++;
                                printf("ravine across %s at %d %d: floor %d, banks %d and %d\n", dir ? "z" : "x", x, z, h,
                                       CELL(hraw, x - ax, z - az), CELL(hraw, x + ax, z + az));
                            }
                        }
                    }
                }
        }
        printf("roofs in the world (bridges and tunnels, from the edits file): %d\n", nroof);
        return 0;
    }
    if (!strcmp(argv[a], "shot") && argc - a == 7) {
        camera c;
        stats s;
        c.x = (i64)(atof(argv[a + 2]) * 256); c.z = (i64)(atof(argv[a + 3]) * 256);
        c.y = (i64)(atof(argv[a + 4]) * 256);
        if (argv[a + 4][0] == '+') {                       /* +N: N cells above the ground there */
            int gx = (int)(c.x >> 8), gz = (int)(c.z >> 8), top = 0, i, j;
            for (j = -1; j <= 1; j++)
                for (i = -1; i <= 1; i++) if (CELL(hgt, gx + i, gz + j) > top) top = CELL(hgt, gx + i, gz + j);
            c.y += (i64)top * HS;
        }
        c.yaw = atoi(argv[a + 5]); c.pitch = atoi(argv[a + 6]);
        if (opt_sprites) {                                 /* the flight's towns and walkers, and the ship ahead */
            int i;
            fly_sprites_init();
            fly_ship(&c, 0);
            for (i = 0; i < nmoam; i++) if (moam[i].mesh == 0) fprintf(stderr, "town at %d, %d\n", moam[i].x >> 8, moam[i].z >> 8);
        }
        s = frame(&c, 0, -1, argv[a + 1]);
        report(argv[a + 1], &s);
        return 0;
    }
    if (!strcmp(argv[a], "fly") && argc - a == 3) {
        int n = atoi(argv[a + 2]), f;
        long cmax = 0, csum = 0, holes = 0;
        double lw_sum = 0, lo_sum = 0, lw_max = -1e9, lo_max = -1e9, lb_sum = 0, lb_max = -1e9;
        long bmax[12] = { 0 }, kmax[12] = { 0 }, fbins_max = 0, fkept_max = 0, rd_max = 0;
        double rd_sum = 0, lb_clean = -1e9;
        long pk_max = 0, pv_max = 0, pb_max = 0, pkv_k = 0, pkv_v = 0;
        double pr_sum = 0, pr_max = 0, pl_sum = 0, pl_max = -1e9;
        char cgp[512];
        snprintf(cgp, sizeof cgp, "%s/cgram.bin", argv[a + 1]);
        write_cgram(cgp);
        for (f = 0; f < n; f++) {
            camera c;
            stats s;
            char pre[512], what[32];
            double angf = (double)f * 1024 / (n > 0 ? n : 1);   /* (exact: the position and the heading move evenly) */
            int ang = (int)floor(angf);
            double th = angf * 2 * M_PI / 1024;
            int gx, gz, top = 0, i, j;
            c.x = (i64)((128 + 60 * cos(th)) * 256);
            c.z = (i64)((128 + 60 * sin(th)) * 256);
            gx = (int)(c.x >> 8); gz = (int)(c.z >> 8);
            for (j = -6; j <= 6; j++)                     /* clear the ground around */
                for (i = -6; i <= 6; i++) if (CELL(hgt, gx + i, gz + j) > top) top = CELL(hgt, gx + i, gz + j);
            c.y = (i64)top * HS + (i64)((8 + 3 * sin(th * 3)) * 256);
            if (getenv("POPALT")) c.y = rground8(c.x, c.z) * HS / 256 + (i64)(atof(getenv("POPALT")) * 256);   /* (walking height) */
            c.yaw = ((int)floor(768 - angf)) & 1023;       /* along the circle */
            cam_yf = (int)((768 - angf - floor(768 - angf)) * 64);
            c.pitch = opt_fpitch;
            if (opt_forestpath) forest_route(&c, f, n);   /* -forestpath: low over the forests instead */
            if (getenv("FLY_CAM")) {                    /* FLY_CAM=x,z,alt,yaw,pitch[,alt2,pitch2]: the camera held still (a time-lapse; alt in */
                double fx = 0, fz = 0, fa = 8, fa2 = -1; int fyw = 0, fpt = 0, fpt2 = 0;   /* cells over the ground), or going to */
                int fyw2 = 0, nf = sscanf(getenv("FLY_CAM"), "%lf,%lf,%lf,%d,%d,%lf,%d,%d", &fx, &fz, &fa, &fyw, &fpt, &fa2, &fpt2, &fyw2);   /* alt2, pitch2[, yaw2] */
                cam_yf = 0; cam_pf = 0;
                if (nf >= 7) {                            /*   and back over the flight (a climb, a look up and down, a pan) */
                    double u = sin(M_PI * f / (n > 1 ? n - 1 : 1));
                    double pv = fpt + (fpt2 - fpt) * u, yv = fyw + (nf == 8 ? (fyw2 - fyw) * u : 0);
                    fa += (fa2 - fa) * u; fpt = (int)floor(pv); cam_pf = (int)((pv - floor(pv)) * 64);   /* (the pitch's fraction too) */
                    fyw = (int)floor(yv); cam_yf = (int)((yv - floor(yv)) * 64);                       /* (and the yaw's) */
                }
                c.x = (i64)(fx * 256); c.z = (i64)(fz * 256);
                c.y = rground8(c.x, c.z) * HS / 256 + (i64)(fa * 256);
                c.yaw = fyw & 1023; c.pitch = fpt;
            }
            if (getenv("FLY_WALK")) {                   /* FLY_WALK=x,z,yaw,alt,pitch[,step]: a walk in a straight line (step cells a frame, */
                double fx = 0, fz = 0, fa = 4, st = 0.47; int fyw = 0, fpt = 0;   /*   0.47: the hero's 9.4 a second at 20) */
                sscanf(getenv("FLY_WALK"), "%lf,%lf,%d,%lf,%d,%lf", &fx, &fz, &fyw, &fa, &fpt, &st);
                c.x = (i64)((fx + st * f * SIN[fyw & 1023] / 16384.0) * 256);
                c.z = (i64)((fz + st * f * SIN[(fyw + 256) & 1023] / 16384.0) * 256);
                c.y = rground8(c.x, c.z) * HS / 256 + (i64)(fa * 256);
                c.yaw = fyw & 1023; c.pitch = fpt & 1023; cam_yf = 0; cam_pf = 0;
                if (getenv("FLY_HERO")) {                /* FLY_HERO=back: the rings on a hero that far ahead (as emu/r3d.c centres them) */
                    double hb = 18, hs = 0;              /* FLY_HERO=back[,step]: step cells a frame (a still camera, the rings */
                    sscanf(getenv("FLY_HERO"), "%lf,%lf", &hb, &hs);   /*   alone moving: only the LOD's pops change the picture) */
                    hb += hs * f;
                    ring_on = 1;
                    ring_x = c.x + (i64)(hb * 256 * SIN[fyw & 1023] / 16384.0);
                    ring_z = c.z + (i64)(hb * 256 * SIN[(fyw + 256) & 1023] / 16384.0);
                }
            }
            snprintf(pre, sizeof pre, "%s/f%03d", argv[a + 1], f);
            snprintf(what, sizeof what, "f%03d", f);
            if (getenv("FLY_PATH")) {                   /* FLY_PATH="x,z x,z ...": the hero walks the path over the flight, the on-foot camera */
                /* behind it: the walk's rule over two surfaces (the ground, a roof's top: the one nearer its own
                   height), and the camera's under a roof (see roof_cam) */
                static double px[32], pz[32], tot, hy, cd, ce, caz;
                static int np = 0;
                double d, hx = 0, hz = 0, dx = 1, dz = 0, g, rt, ru, rl, td = 0, te = 0, taz, da;
                int k, yaw, under = 0, tunnel = 0;
                if (!np) {
                    const char *p = getenv("FLY_PATH");
                    int used;
                    while (np < 32 && sscanf(p, "%lf,%lf%n", &px[np], &pz[np], &used) == 2) { np++; p += used; }
                    for (k = 0; k + 1 < np; k++) tot += hypot(px[k + 1] - px[k], pz[k + 1] - pz[k]);
                }
                d = tot * f / (n > 1 ? n - 1 : 1);
                for (k = 0; k + 1 < np; k++) {
                    double l = hypot(px[k + 1] - px[k], pz[k + 1] - pz[k]);
                    dx = (px[k + 1] - px[k]) / l; dz = (pz[k + 1] - pz[k]) / l;
                    hx = px[k] + dx * d; hz = pz[k] + dz * d;
                    if (d <= l) break;
                    d -= l; hx = px[k + 1]; hz = pz[k + 1];
                }
                yaw = (int)lrint(atan2(-dz, dx) * 512 / M_PI) & 1023;
                g = tin_h(hx, hz);
                if (!f) hy = g;
                if (roof_at(hx, hz, &rt, &ru, &rl)) {
                    if (fabs(rt - hy) < fabs(g - hy)) hy = rt;         /* on it */
                    else { hy = g; under = 1; tunnel = rl >= ROOF_CAMLEN; }
                } else hy = g;
                taz = (yaw + 512) & 1023;
                if (!f) { cd = OMDIST; ce = OMELEV; caz = taz; }
                da = taz - caz; while (da > 512) da -= 1024; while (da < -512) da += 1024;
                caz += da * ROOF_CAMEASE;
                {   /* the pose: the open one if its boom is clear and no tunnel's mouth is just ahead (see roof_boom) */
                    double at, au, al, ax = hx + dx * ROOF_CAMAHEAD, az2 = hz + dz * ROOF_CAMAHEAD, lim;
                    tunnel = (under && rl >= ROOF_CAMLEN) || roof_boom(hx, hz, hy, caz, OMELEV, OMDIST) < OMDIST - 0.01;
                    if (!tunnel && !under && roof_at(ax, az2, &at, &au, &al) && al >= ROOF_CAMLEN && fabs(at - hy) > fabs(tin_h(ax, az2) - hy)) tunnel = 1;
                    if (getenv("FLY_NOROOFCAM")) tunnel = 0;
                    td = tunnel ? ROOF_CAMD : OMDIST; te = tunnel ? ROOF_CAME : OMELEV;
                    ce += (te - ce) * ROOF_CAMEASE;
                    lim = getenv("FLY_NOROOFCAM") ? td : roof_boom(hx, hz, hy, caz, ce, cd > td ? cd : td);
                    if (lim < ROOF_CAMMIN) lim = ROOF_CAMMIN;
                    cd += ((td < lim ? td : lim) - cd) * ROOF_CAMEASE;
                    if (cd > lim) cd = lim;
                }
                objmock_cam(&c, (i64)(hx * 256), (i64)(hz * 256), (i64)((hy + 256.0 / HS) * 256), cd, ce, (int)lrint(caz) & 1023);   /* (looking at its middle, a cell up) */
                cam_yf = 0; cam_pf = 0;
                nmoam = 1; opt_sprites = 1; sil_pal = 0;
                moam[0] = (msprite){ (uint8_t)(8 + (f / 2) % 4), MS_SHOW, (int32_t)(hx * 256), (int32_t)(hz * 256), (int32_t)(hy * 256), (uint16_t)yaw, 0, 0, 16, 0, 0, 0, 0, 0, 4 };
                ring_on = 1; ring_x = (i64)(hx * 256); ring_z = (i64)(hz * 256);
                if (getenv("FLY_PATHDBG")) fprintf(stderr, "walk %d: (%.1f, %.1f) height %.1f %s%s, camera %.1f cells %.1f deg%c", f, hx, hz, hy, under ? "under a roof" : hy != g ? "on a roof" : "the ground", tunnel ? " (a tunnel)" : "", cd, ce, 10);
            }
            if (getenv("FLY_NOFRAC")) { cam_pf = 0; cam_yf = 0; }   /* (a check: the angles rounded, as before) */
            {   /* the day turns over the flight; FLY_DAYS: a fraction of a day (0: the time held) */
                double days = getenv("FLY_DAYS") ? atof(getenv("FLY_DAYS")) : opt_days;
                if (opt_sun) sun_tod = ((int)floor(opt_time + (double)f * 1024 * days / n) % 1024 + 1024) % 1024;
                moon_elapsed = (double)f * 1024 * days / n;
            }
            wind_x = (i64)f * opt_wind; wind_z = (i64)f * opt_wind / 2;   /* the clouds drift */
            anim_t = f;                                  /* (the flows run) */
            if (opt_sprites && !getenv("FLY_PATH")) {      /* the core steps the sprites; the game places the ship */
                if (!f) fly_sprites_init(); else moam_step();
                fly_ship(&c, f);
            }
            s = frame(&c, f & 1, f ? (f - 1) & 1 : -1, pre);
            if (opt_sun) {                                 /* the frame's own palette: <dir>/fNNN.cg */
                char cgf[520];
                snprintf(cgf, sizeof cgf, "%s.cg", pre);
                write_cgram(cgf);
            }
            if (opt_bg2) {                                 /* the moon for r3d_hxv: <dir>/moonart.bin once, fNNN.b2 */
                char bf[520];
                uint8_t b2r[5];
                FILE *bo;
                if (!f) {
                    snprintf(bf, sizeof bf, "%s/moonart.bin", argv[a + 1]);
                    bo = fopen(bf, "wb");
                    if (!bo) { fprintf(stderr, "can't write %s\n", bf); exit(1); }
                    fwrite(b2m, 1, sizeof b2m, bo);
                    fclose(bo);
                }
                b2r[0] = (uint8_t)(b2_body == 1);
                b2r[1] = (uint8_t)b2_bx; b2r[2] = (uint8_t)(b2_bx >> 8);
                b2r[3] = (uint8_t)b2_by; b2r[4] = (uint8_t)(b2_by >> 8);
                snprintf(bf, sizeof bf, "%s.b2", pre);
                bo = fopen(bf, "wb");
                if (!bo) { fprintf(stderr, "can't write %s\n", bf); exit(1); }
                fwrite(b2r, 1, 5, bo);
                fclose(bo);
            }
            report(what, &s);
            if (opt_tridump && opt_bands && !opt_adaptive) {   /* (r3d_pipe) each pass's front-end stats, in the SNES's order */
                char ff[600];
                FILE *fo;
                int k;
                snprintf(ff, sizeof ff, "%s.fe", pre);
                fo = fopen(ff, "w");
                if (!fo) { fprintf(stderr, "can't write %s\n", ff); exit(1); }
                fprintf(fo, "R3FE1 %d\n", nbands);   /* rows blocks sram_read gen verts kept drawn */
                for (k = 0; k < nbands; k++)
                    fprintf(fo, "%d %ld %ld %ld %ld %ld %ld\n", band_mask[k], band_st[k].blocks, sram_read(&band_st[k]),
                            band_st[k].gen, band_st[k].verts, band_st[k].kept, band_st[k].drawn);
                fclose(fo);
            }
            rd_sum += sram_read(&s); if (sram_read(&s) > rd_max) rd_max = sram_read(&s);
            if (opt_probeband) {
                double ll, g = probe_geo_clocks(&c, opt_probeband, &ll, f & 1), t = g + s.tested + 5.0 * REC_BYTES;
                pr_sum += t; if (t > pr_max) pr_max = t;
                pl_sum += ll; if (ll > pl_max) pl_max = ll;
            }
            if (opt_bands) {
                int k;
                for (k = 0; k < nbands; k++) {
                    if (!band_mask[k]) continue;
                    if (band_st[k].kept > pk_max) { pk_max = band_st[k].kept; pkv_k = band_st[k].verts; }
                    if (band_st[k].verts > pv_max) pv_max = band_st[k].verts;
                    if (band_st[k].bins > pb_max) pb_max = band_st[k].bins;
                }
            } else {
                if (s.kept > pk_max) { pk_max = s.kept; pkv_k = s.verts; }
                if (s.verts > pv_max) pv_max = s.verts;
                if (s.bins > pb_max) pb_max = s.bins;
            }
            (void)pkv_v;
            if (clocks(&s) > cmax) cmax = clocks(&s);
            csum += clocks(&s);
            holes += s.holes;
            {
                double lw, lo;
                sched(&s, f & 1, &lw, &lo);
                lw_sum += lw; lo_sum += lo;
                if (lw > lw_max) lw_max = lw;
                if (lo > lo_max) lo_max = lo;
            }
            if (opt_bands) {
                int k;
                double lb = sched_bands(f & 1);
                lb_sum += lb; if (lb > lb_max) lb_max = lb;
                if (!ad_frame_retry && lb > lb_clean) lb_clean = lb;
                for (k = 0; k < nbands && !opt_adaptive; k++) {
                    if (band_st[k].bins > bmax[k]) bmax[k] = band_st[k].bins;
                    if (band_st[k].kept > kmax[k]) kmax[k] = band_st[k].kept;
                }
            } else {
                if (s.bins > fbins_max) fbins_max = s.bins;
                if (s.kept > fkept_max) fkept_max = s.kept;
            }
        }
        if (n > 0) printf("fly: %d frames, layout round trip OK every frame; clocks avg %.2f ms, worst %.2f ms of 50; %ld holes\n",
                          n, csum / (double)n / 96000.0, cmax / 96000.0, holes);
        if (n > 0) printf("fly: the camera needed before the first shown line: whole frame first %.1f lines avg, %.1f worst (%.2f ms); "
                          "tiles in the order they're sent %.1f avg, %.1f worst (%.2f ms)\n",
                          lw_sum / n, lw_max, lw_max * LINE_US / 1000, lo_sum / n, lo_max, lo_max * LINE_US / 1000);
        if (n > 0 && opt_probeband)
            printf("fly: a band renderer, %d-line bands (%d passes): %.2f ms avg, %.2f ms worst; the camera needed %.1f lines avg, %.1f worst (%.2f ms)\n",
                   opt_probeband, 192 / opt_probeband, pr_sum / n / 96000.0, pr_max / 96000.0, pl_sum / n, pl_max, pl_max * LINE_US / 1000);
        if (n > 0)
            printf("fly: a pass at most: %ld triangles kept (with %ld vertices), %ld distinct vertices, %ld bin entries\n", pk_max, pkv_k, pv_max, pb_max);
        if (n > 0)
            printf("fly: SRAM reads a frame %.0f KB avg, %.0f KB worst (%.2f MB/s at 20 fps worst), plus the record's %d KB written; "
                   "the bus at 5 clocks a byte: %.1f ms of the 50 worst\n",
                   rd_sum / n / 1024, rd_max / 1024.0, rd_max * 20 / 1e6, REC_BYTES / 1024, (rd_max + REC_BYTES) * 5 / 96000.0);
        if (n > 0 && opt_adaptive) {
            int k;
            printf("fly: adaptive (bins %d): frames by passes", BIN_CAP);
            for (k = 1; k <= 6; k++) printf(" %d:%ld", k, ad_hist[k]);
            printf("; passes thrown away %ld, rows past the cap %ld, the most bins a pass %ld; the camera needed %.1f lines avg, %.1f worst (%.2f ms), "
                   "%.1f worst (%.2f ms) of the frames with none thrown away\n",
                   ad_retries, ad_over, ad_maxbins, lb_sum / n, lb_max, lb_max * LINE_US / 1000, lb_clean, lb_clean * LINE_US / 1000);
        }
        if (n > 0 && opt_bandr)
            printf("fly: the band renderer (6 bands of 32 lines, the SNES's order): the camera needed %.1f lines avg, %.1f worst (%.2f ms) before the first shown line\n",
                   lb_sum / n, lb_max, lb_max * LINE_US / 1000);
        if (n > 0 && opt_bands && !opt_adaptive && !opt_bandr) {
            int k;
            long w = 0;
            printf("fly: in %d bands (the SNES's order): the most bin entries a band", nbands);
            for (k = 0; k < nbands; k++) { printf(" %ld", bmax[k]); if (bmax[k] > w) w = bmax[k]; }
            printf(" (the worst %ld, of ~8,500); triangles kept", w);
            for (k = 0; k < nbands; k++) printf(" %ld", kmax[k]);
            printf("; the camera needed %.1f lines avg, %.1f worst (%.2f ms) before the first shown line\n", lb_sum / n, lb_max, lb_max * LINE_US / 1000);
        }
        if (n > 0 && !opt_bands)
            printf("fly: in one pass: the most bin entries %ld (of ~8,500), triangles kept %ld\n", fbins_max, fkept_max);
        return 0;
    }
    return usage();
}
