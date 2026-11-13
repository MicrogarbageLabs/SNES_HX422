/* ============================================================
 *  r3d_front.h -- the 3D core's front end, as specified: from the world's
 *  image in PSRAM ("R3W2": fpga/hx422_3d/ref/tinpack.c has the format) and a
 *  frame's camera, the ground's triangle calls, as the geometry engine
 *  takes them (the .vtx's 41 B records, emu/r3d_back.h: camera space).
 *
 *  Step 3a (docs/3d-core.md): the ground, the baked pieces and the low
 *  woods' bodies; every tile in reach, or, a band's rows given, those whose
 *  boxes may reach them. Whole numbers throughout; the model draws from the pack by the
 *  same rules (tin.c: tin_frame, tin_kq, tin_qhot, tin_qlow, tin_gather),
 *  and r3d_frontcheck holds the two together, call for call.
 *
 *  What it does, a frame:
 *    - the levels' distances from the camera's height (three roots a level,
 *      once);
 *    - the 16-cell tiles in reach, each at its level by its distance; the
 *      last level's large tiles where every tile under one is that far;
 *    - a tile's blob read: its vertices (their slide by their own
 *      distance), its triangles (a strip's codes), its palette, its
 *      specials;
 *    - a triangle's material and its corners' blend shares by its kind (the
 *      grass's shade, the lava's glow, the low ground's band, the lava's
 *      fringe, a cliff's face, a fall), the sea's remap, the flat ground's
 *      light;
 *    - the skirts: an edge along a tile's side, hung down where the
 *      neighbour there is drawn finer;
 *    - each corner into camera space (the world's curve and its fall in it).
 *
 *    - the baked pieces (a cliff's lip, a roof, a fall's volume, its mist),
 *      a tile's records, a piece in turn; a fall's sides sway by the sine
 *      table; the mist's pattern steps with the frame;
 *    - the low woods' bodies, a tile's mesh.
 *
 *    - the culling: a box of cells and heights against the screen's sides
 *      and a band's rows (the model's box_out): a tile's, a block's of its
 *      triangles, a tile's pieces', a tile's bodies'. The skirts go with
 *      their tile.
 *
 *    - the pines and the low woods' trees: a tile's blob (which cells, each
 *      one's ground, edge, kind; the ground under the tile at the coarser
 *      levels), each tree made from its cell's hashes and its distance: the
 *      fade, the thinning, its trunk and its crown (r3d_ref.c: pine_q).
 *
 *    - a pine past the frame's distance as one scaled stamp: a record of
 *      a call's size (bit 7 of its flags) for the back end to place and
 *      draw (r3d_ref.c: pine_scaled has the record and the rule). One
 *      point of it is transformed, its tip; the record's other two (the
 *      crown's foot, the trunk's) are worked from the tip.
 *
 *  Not here yet: the flow patterns' state (the cart has none).
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef R3D_FRONT_H
#define R3D_FRONT_H
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#ifndef R3F_BRK
#define R3F_BRK 0                                         /* (r3d_frontcheck -break: a planted fault) */
#endif
#define R3F_NL 4                                          /* the mesh's levels */
#define R3F_CALL 41                                       /* a call's record (R3V_REC) */

/* a frame's givens (the .fin's head, tin.c: tin_front_dump) */
typedef struct {
    int64_t cx, cy, cz;                                   /* the camera, 256ths of a cell */
    int yaw, pitch, yf, pf;                               /* 1024ths of a turn, and their 64ths */
    int64_t ux8, uz8, alt8;                               /* the rings' centre; the camera over the ground */
    int far_, curv, fall_r0, fall, hs;                    /* the reach, cells; the curve; the fall; a height unit */
    int sw;                                               /* the switches (the .fin's 92) */
    int flatlevel, terr, kind, gx, gz;                    /* gx, gz: the gather's centre cell */
    int R[R3F_NL - 1], W[R3F_NL - 1], drop8[R3F_NL];
    int npiece, ndome, t;                                 /* the model's calls after the ground's; the frame's number */
    int focal, znear;
    int SC16;                                             /* the pines past this (16ths of a cell) are scaled stamps: a record each (0: none) */
    int npine, seed, R16, LOOP16, D16, FR16, TREE16, TRE16, TRI16, HB16, H[3], FFL, lt[4], lc[3][8][4], kpine, ktrunk, kbroad;   /* the pines' (the .fin's 192 on) */
    int cull, y0, y1;                                     /* the culling on: the band's rows y0..y1 (the caller's, not the .fin's) */
    const uint8_t *vis;                                   /* cull 2 (r3f_ground_tree): the tiles' map from one walk down the tree of tiles: */
    int vx0, vz0, vw, vh;                                 /*   a 16-cell tile's state, 0 off the screen, 1 across its edge, 2 wholly on it */
    int64_t s121, s97;                                    /*   and the sides' slopes' lengths, up (the sphere's test) */
} r3f_frame;
#define R3F_MORPH 1
#define R3F_SKIRT 2
#define R3F_FLATG 4
#define R3F_MERGE 8
#define R3F_GRAYM 16
#define R3F_BLEND 32
#define R3F_GRASS 64
#define R3F_LAVAD 128
#define R3F_LOWB  256
#define R3F_VOLC  512
#define R3F_BIG   1024
#define R3F_FAM   2048
#define R3F_SPLIT 4096

static int64_t r3f_le(const uint8_t *p, int n) {          /* n bytes, signed */
    int64_t v = 0;
    int i;
    for (i = 0; i < n; i++) v |= (int64_t)p[i] << (8 * i);
    if (n < 8 && (v >> (8 * n - 1) & 1)) v -= (int64_t)1 << (8 * n);
    return v;
}
static int r3f_frame_read(const uint8_t *h, r3f_frame *F) {
    int i;
    if (memcmp(h, "R3FI", 4)) return -1;
    F->cx = r3f_le(h + 8, 8); F->cy = r3f_le(h + 16, 8); F->cz = r3f_le(h + 24, 8);
    F->yaw = (int)r3f_le(h + 32, 4); F->pitch = (int)r3f_le(h + 36, 4); F->yf = (int)r3f_le(h + 40, 4); F->pf = (int)r3f_le(h + 44, 4);
    F->ux8 = r3f_le(h + 48, 8); F->uz8 = r3f_le(h + 56, 8); F->alt8 = r3f_le(h + 64, 8);
    F->far_ = (int)r3f_le(h + 72, 4); F->curv = (int)r3f_le(h + 76, 4); F->fall_r0 = (int)r3f_le(h + 80, 4); F->fall = (int)r3f_le(h + 84, 4); F->hs = (int)r3f_le(h + 88, 4);
    F->sw = (int)r3f_le(h + 92, 4); F->flatlevel = (int)r3f_le(h + 96, 4); F->terr = (int)r3f_le(h + 100, 4); F->kind = (int)r3f_le(h + 104, 4);
    F->gx = (int)r3f_le(h + 108, 4); F->gz = (int)r3f_le(h + 112, 4);
    for (i = 0; i < R3F_NL - 1; i++) { F->R[i] = (int)r3f_le(h + 116 + 4 * i, 4); F->W[i] = (int)r3f_le(h + 128 + 4 * i, 4); }
    for (i = 0; i < R3F_NL; i++) F->drop8[i] = (int)r3f_le(h + 140 + 4 * i, 4);
    F->npiece = (int)r3f_le(h + 156, 4); F->ndome = (int)r3f_le(h + 160, 4); F->t = (int)r3f_le(h + 164, 4);
    F->focal = (int)r3f_le(h + 172, 4); F->znear = (int)r3f_le(h + 176, 4);
    F->npine = (int)r3f_le(h + 192, 4); F->seed = (int)r3f_le(h + 196, 4);
    F->R16 = (int)r3f_le(h + 200, 4); F->LOOP16 = (int)r3f_le(h + 204, 4); F->D16 = (int)r3f_le(h + 208, 4); F->FR16 = (int)r3f_le(h + 212, 4);
    F->TREE16 = (int)r3f_le(h + 216, 4); F->TRE16 = (int)r3f_le(h + 220, 4); F->TRI16 = (int)r3f_le(h + 224, 4); F->HB16 = (int)r3f_le(h + 228, 4);
    for (i = 0; i < 3; i++) F->H[i] = (int)r3f_le(h + 232 + 4 * i, 4);
    F->FFL = (int)r3f_le(h + 244, 4);
    for (i = 0; i < 4; i++) F->lt[i] = h[248 + i];
    for (i = 0; i < 96; i++) F->lc[i / 32][i / 4 % 8][i % 4] = h[252 + i];
    F->kpine = h[348]; F->ktrunk = h[349]; F->kbroad = h[350];
    F->SC16 = (int)r3f_le(h + 352, 4);
    F->cull = 0; F->y0 = 0; F->y1 = 192;
    F->vis = NULL; F->vx0 = F->vz0 = F->vw = F->vh = 0; F->s121 = F->s97 = 0;
    return (int)r3f_le(h + 4, 4);
}

/* ---- the image ---- */
typedef struct {
    const uint8_t *im;
    int gn, t, tf, nt, ntf;                               /* the world's cells, a tile's, a large one's; tiles a side */
    uint32_t dir[R3F_NL];                                 /* each level's directory */
    uint32_t dpine, dpiece, ddome;                        /* the pines', the baked pieces', the low woods' bodies' (3 B a 16-cell tile) */
} r3f_world;
static int r3f_world_open(const uint8_t *im, uint32_t len, r3f_world *w) {
    int L;
    uint32_t d = 32;
    if (len < 32 || memcmp(im, "R3W2", 4) || im[7] != R3F_NL || im[10] != 5) return -1;
    w->im = im; w->gn = im[4] | im[5] << 8; w->t = im[6]; w->tf = im[9]; w->nt = w->gn / w->t; w->ntf = w->gn / w->tf;
    for (L = 0; L < R3F_NL; L++) { int n = L == R3F_NL - 1 ? w->ntf : w->nt; w->dir[L] = d; d += 5u * (uint32_t)n * (uint32_t)n; }
    w->dpine = d; d += 3u * ((uint32_t)w->nt * w->nt + 1);
    w->dpiece = d; d += 3u * ((uint32_t)w->nt * w->nt + 1);
    w->ddome = d;
    return 0;
}
static uint32_t r3f_u24(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16; }

/* ---- bits, LSB first ---- */
typedef struct { const uint8_t *p; uint32_t n; } r3f_bits;
/* (measuring, for the core's design: what a pass reads and works: fields and their bits, bytes read whole, directory
   entries, boxes tested, points transformed) */
static struct { long fields, bits, bytes, dir, box, xf, node, peek; } r3f_n;   /* (node: spheres tested; peek: tiles' heights looked up for the tree's nodes, which a tree-shaped image would hold) */
static unsigned r3f_get(r3f_bits *b, int k) {
    unsigned v = 0;
    int i;
    r3f_n.fields++; r3f_n.bits += k;
    for (i = 0; i < k; i++, b->n++) v |= (unsigned)(b->p[b->n >> 3] >> (b->n & 7) & 1) << i;
    return v;
}
static int r3f_sget(r3f_bits *b, int k) { int v = (int)r3f_get(b, k); return k && v >> (k - 1) ? v - (1 << k) : v; }
static int r3f_nbits(int n) { int k = 0; while (n >> k) k++; return k; }

/* ---- the levels by the distance ---- */
typedef struct { int64_t rt8[R3F_NL], lo8[R3F_NL], hi8[R3F_NL], rw[R3F_NL]; } r3f_lev;
static int64_t r3f_isqrt(int64_t v) {                    /* the whole root, down (the core: once a level a frame) */
    int64_t r;
    if (v <= 0) return 0;
    r = (int64_t)sqrt((double)v);
    while (r * r > v) r--;
    while ((r + 1) * (r + 1) <= v) r++;
    return r;
}
static void r3f_levels(const r3f_frame *F, int t, r3f_lev *V) {
    int L;
    memset(V, 0, sizeof *V);
    for (L = 0; L < R3F_NL - 1; L++) {
        int64_t a2 = F->alt8 * F->alt8, r8 = (int64_t)F->R[L] * 256, hi = r8 - t / 2 * 256, lo = hi - (int64_t)F->W[L] * 256;
        V->rt8[L] = r3f_isqrt(r8 * r8 - a2); V->hi8[L] = r3f_isqrt(hi * hi - a2); V->lo8[L] = lo > 0 ? r3f_isqrt(lo * lo - a2) : 0;
        V->rw[L] = V->hi8[L] > V->lo8[L] ? ((int64_t)1 << 24) / (V->hi8[L] - V->lo8[L]) : 0;
    }
}
static int64_t r3f_d8(const r3f_frame *F, int64_t x8, int64_t z8) {
    int64_t dx = x8 - F->ux8, dz = z8 - F->uz8;
    if (dx < 0) dx = -dx;
    if (dz < 0) dz = -dz;
    return dx > dz ? dx : dz;
}
static int r3f_level(const r3f_frame *F, const r3f_lev *V, int t, int tx, int tz) {
    int64_t d = r3f_d8(F, ((int64_t)tx * t + t / 2) * 256, ((int64_t)tz * t + t / 2) * 256);
    int L;
    for (L = 0; L < R3F_NL - 1 && d >= V->rt8[L]; L++) ;
    return L;
}
static int r3f_fdiv(int a, int b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }   /* down */
static int r3f_bigfar(const r3f_frame *F, const r3f_lev *V, const r3f_world *w, int tx, int tz) {
    int f = w->tf / w->t, bx = r3f_fdiv(tx, f) * f, bz = r3f_fdiv(tz, f) * f, i, j;
    for (j = 0; j < f; j++)
        for (i = 0; i < f; i++) if (r3f_level(F, V, w->t, bx + i, bz + j) < R3F_NL - 1) return 0;
    return 1;
}
static int r3f_dlevel(const r3f_frame *F, const r3f_lev *V, const r3f_world *w, int tx, int tz) {   /* the level a 16-cell tile's ground is drawn at */
    int L = r3f_level(F, V, w->t, tx, tz);
    if (w->tf == w->t) return L;
    return r3f_bigfar(F, V, w, tx, tz) ? R3F_NL - 1 : L > R3F_NL - 2 ? R3F_NL - 2 : L;
}
static int r3f_kq(const r3f_frame *F, const r3f_lev *V, int L, int64_t x8, int64_t z8) {   /* a vertex's slide, 256ths */
    int64_t d;
    if (!(F->sw & R3F_MORPH) || L >= R3F_NL - 1) return 0;
    d = r3f_d8(F, x8, z8);
    if (d >= V->hi8[L]) return 256;
    if (d <= V->lo8[L]) return 0;
    return (int)(((d - V->lo8[L]) * V->rw[L]) >> 16) + (R3F_BRK == 1);
}

/* ---- into camera space (the model's transform_q) ---- */
static int16_t r3f_sin[1024];
static int r3f_sinq(int i, int f64) { int a = r3f_sin[i & 1023], b = r3f_sin[(i + 1) & 1023]; return a + (((b - a) * f64) >> 6); }
typedef struct { int64_t cx, cy, cz; int kq, mw; } r3f_v;
static void r3f_xform(const r3f_frame *F, int64_t xq, int64_t zq, int64_t h8, r3f_v *v) {
    int64_t dx = xq - F->cx, dz = zq - F->cz, dy = ((h8 * F->hs) >> 8) - F->cy, d2 = dx * dx + dz * dz;
    r3f_n.xf++;
    int64_t sy = r3f_sinq(F->yaw, F->yf), cy = r3f_sinq(F->yaw + 256, F->yf), sp = r3f_sinq(F->pitch, F->pf), cp = r3f_sinq(F->pitch + 256, F->pf);
    int64_t t = d2 - (int64_t)F->fall_r0 * F->fall_r0 * 65536, drop = (d2 * F->curv) >> 24, x1, z1;
    if (t > 0) drop += (t * F->fall) >> 24;
    dy -= drop;
    x1 = (dx * cy - dz * sy) >> 14;
    z1 = (dx * sy + dz * cy) >> 14;
    v->cx = x1; v->cy = (dy * cp + z1 * sp) >> 14; v->cz = (z1 * cp - dy * sp) >> 14;
}

/* ---- the culling (the model's box_out): the box [X0, X1] x [Z0, Z1] cells, heights lo..hi: 1 if it is surely off
   the screen, or off the band's rows. Its eight corners (the low ones at the farthest point's drop, the high ones
   at the nearest's) into camera space; out if all eight are behind the near plane, or past one side, or above
   the band's first row, or below its last. 240 x 192: 121 and 97 a pixel past the half sizes ---- */
static int r3f_box_out(const r3f_frame *F, int X0, int X1, int Z0, int Z1, int lo, int hi) {
    r3f_n.box++;
    int64_t dx0 = (int64_t)X0 * 256 - F->cx, dx1 = (int64_t)X1 * 256 - F->cx, dz0 = (int64_t)Z0 * 256 - F->cz, dz1 = (int64_t)Z1 * 256 - F->cz;
    int64_t nx = dx0 > 0 ? dx0 : dx1 < 0 ? dx1 : 0, nz = dz0 > 0 ? dz0 : dz1 < 0 ? dz1 : 0;
    int64_t fx = -dx0 > dx1 ? dx0 : dx1, fz = -dz0 > dz1 ? dz0 : dz1;
    int64_t d2f = fx * fx + fz * fz, d2n = nx * nx + nz * nz, tf = d2f - (int64_t)F->fall_r0 * F->fall_r0 * 65536, tn = d2n - (int64_t)F->fall_r0 * F->fall_r0 * 65536;
    int64_t dy0 = (int64_t)lo * F->hs - F->cy - ((d2f * F->curv) >> 24) - (tf > 0 ? (tf * F->fall) >> 24 : 0);
    int64_t dy1 = (int64_t)hi * F->hs - F->cy - ((d2n * F->curv) >> 24) - (tn > 0 ? (tn * F->fall) >> 24 : 0);
    int64_t sy = r3f_sinq(F->yaw, F->yf), cy = r3f_sinq(F->yaw + 256, F->yf), sp = r3f_sinq(F->pitch, F->pf), cp = r3f_sinq(F->pitch + 256, F->pf);
    int64_t f = F->focal, M = 64;
    int k, out_n = 1, out_r = 1, out_l = 1, out_t = 1, out_b = 1;
    for (k = 0; k < 8; k++) {
        int64_t dx = k & 1 ? dx1 : dx0, dz = k & 2 ? dz1 : dz0, dy = k & 4 ? dy1 : dy0;
        int64_t x1 = (dx * cy - dz * sy) >> 14, z1 = (dx * sy + dz * cy) >> 14;
        int64_t vx = x1, vy = (dy * cp + z1 * sp) >> 14, vz = (z1 * cp - dy * sp) >> 14;
        out_n &= vz < F->znear - M;
        out_r &= vx * f - 121 * vz > M * (f + 121);
        out_l &= -vx * f - 121 * vz > M * (f + 121);
        out_t &= vy * f - (97 - F->y0) * vz > M * (f + 97);
        out_b &= -vy * f - (F->y1 - 95) * vz > M * (f + 97);
    }
    return out_n | out_r | out_l | out_t | out_b;
}

/* ---- the walk as a tree (docs/3d-core.md, "Once a frame, not once a band"): one walk a frame down a tree of
   tiles (a node: 2 x 2 of the next size down, its tiles' squares and heights together), the whole screen, a
   sphere a node; it leaves each 16-cell tile's state in a map, and the parts' walks (the ground's, the pines')
   read the map where they tested boxes. Whole numbers.
   The sphere round the cells [X0, X1] x [Z0, Z1], heights lo..hi: the box's own span up and down (r3f_box_out's:
   the low side at the farthest point's drop, the high side at the nearest's; the farthest's distance squared the
   larger square of each pair of sides), then everything twice over (the engine has no shift by one): twice its
   middle into camera space (no drop of its own), twice its radius with no root: a = the longer side x root 2
   (92682 / 65536, up) and b = its height make at most the larger + (root 2 - 1) x the smaller (27146 / 65536,
   up); + twice mrg (what stands past the square: a pine's crown) + 10 (the shifts and the turns' rounding).
   Against a side a x - b z > k: twice the middle's value less or plus the radius x the slope's length (up)
   against twice k: all of it past the side, 0; none of it, on every side and the near plane, 2; else 1. A box
   in a sphere that is 2 is never out: its tests can be left out ---- */
static int r3f_s16(const uint8_t *p);
static void (*r3f_sphere_tap)(const r3f_frame *F, int X0, int X1, int Z0, int Z1, int lo, int hi, int mrg, int st);   /* (measuring: each sphere tested, and what it was) */
static int r3f_sphere(const r3f_frame *F, int X0, int X1, int Z0, int Z1, int lo, int hi, int mrg) {
    int64_t dx0 = (int64_t)X0 * 256 - F->cx, dx1 = (int64_t)X1 * 256 - F->cx, dz0 = (int64_t)Z0 * 256 - F->cz, dz1 = (int64_t)Z1 * 256 - F->cz;
    int64_t nx = dx0 > 0 ? dx0 : dx1 < 0 ? dx1 : 0, nz = dz0 > 0 ? dz0 : dz1 < 0 ? dz1 : 0;
    int64_t qx0 = dx0 * dx0, qx1 = dx1 * dx1, qz0 = dz0 * dz0, qz1 = dz1 * dz1, fr2 = (int64_t)F->fall_r0 * F->fall_r0 * 65536;
    int64_t d2f = (qx0 > qx1 ? qx0 : qx1) + (qz0 > qz1 ? qz0 : qz1), d2n = nx * nx + nz * nz, tf = d2f > fr2 ? d2f - fr2 : 0, tn = d2n > fr2 ? d2n - fr2 : 0;
    int64_t ylo = (int64_t)lo * F->hs - F->cy - ((d2f * F->curv) >> 24) - ((tf * F->fall) >> 24);
    int64_t yhi = (int64_t)hi * F->hs - F->cy - ((d2n * F->curv) >> 24) - ((tn * F->fall) >> 24);
    int64_t mx = dx0 + dx1, mz = dz0 + dz1, my = ylo + yhi;                          /* twice the middle */
    int64_t ex = dx1 - dx0, ez = dz1 - dz0, eh = yhi - ylo, e = ex > ez ? ex : ez;   /* the sides, the height: twice the halves */
    int64_t ra = ((e * 92682) >> 16) + 2, R = (ra > eh ? ra : eh) + (((ra > eh ? eh : ra) * 27146) >> 16) + 2 * mrg + 10 - (R3F_BRK == 11 ? ra >> 2 : 0);
    int64_t sy = r3f_sinq(F->yaw, F->yf), cy = r3f_sinq(F->yaw + 256, F->yf), sp = r3f_sinq(F->pitch, F->pf), cp = r3f_sinq(F->pitch + 256, F->pf);
    int64_t x1 = (mx * cy - mz * sy) >> 14, z1 = (mx * sy + mz * cy) >> 14, vx = x1, vy = (my * cp + z1 * sp) >> 14, vz = (z1 * cp - my * sp) >> 14;
    int64_t f = F->focal, M = 64, a = vx * f, b = 121 * vz, c = vy * f, d = 97 * vz, r1 = R * F->s121, r2 = R * F->s97;
    int64_t k1 = 2 * M * (f + 121), k2 = 2 * M * (f + 97), zn = 2 * (F->znear - M);
    int st = vz + R < zn || a - b - r1 > k1 || a + b + r1 < -k1 || c - d - r2 > k2 || c + d + r2 < -k2 ? 0
           : vz - R >= zn && a - b + r1 <= k1 && a + b - r1 >= -k1 && c - d + r2 <= k2 && c + d - r2 >= -k2 ? 2 : 1;
    r3f_n.node++;
    if (r3f_sphere_tap) r3f_sphere_tap(F, X0, X1, Z0, Z1, lo, hi, mrg, st);
    return st;
}
static int r3f_visf(const r3f_frame *F, int tx, int tz) {   /* a tile's byte: its state, +4 it has baked pieces, +8 a low wood's body (where the map doesn't reach: across the edge, both) */
    int x = tx - F->vx0, z = tz - F->vz0;
    return x < 0 || z < 0 || x >= F->vw || z >= F->vh ? 13 : F->vis[z * F->vw + x];
}
static int r3f_vis(const r3f_frame *F, int tx, int tz) { return r3f_visf(F, tx, tz) & 3; }
typedef struct { int X0, X1, Z0, Z1, lo, hi, mrg, on, fl; } r3f_vt;   /* a tile as the tree sees it: what is drawn from it, squared and bounded */
static void r3f_vt_add(r3f_vt *q, int X0, int X1, int Z0, int Z1, int lo, int hi) {
    if (!q->on) { q->X0 = X0; q->X1 = X1; q->Z0 = Z0; q->Z1 = Z1; q->lo = lo; q->hi = hi; q->on = 1; return; }
    if (X0 < q->X0) q->X0 = X0;
    if (X1 > q->X1) q->X1 = X1;
    if (Z0 < q->Z0) q->Z0 = Z0;
    if (Z1 > q->Z1) q->Z1 = Z1;
    if (lo < q->lo) q->lo = lo;
    if (hi > q->hi) q->hi = hi;
}
static void r3f_viswalk(const r3f_frame *F, const r3f_vt *t, uint8_t *m, int gw, int gh, int x, int z, int s, int in) {
    int i, j, any = 0, st, lo = 1 << 30, hi = -(1 << 30), mrg = 0, X0 = 1 << 30, X1 = -(1 << 30), Z0 = 1 << 30, Z1 = -(1 << 30);
    if (x >= gw || z >= gh) return;
    if (in) {                                             /* under a node wholly on the screen: no test */
        for (j = z; j < z + s && j < gh; j++) for (i = x; i < x + s && i < gw; i++) if (t[j * gw + i].on) m[j * gw + i] = (uint8_t)(2 | t[j * gw + i].fl);
        return;
    }
    for (j = z; j < z + s && j < gh; j++)
        for (i = x; i < x + s && i < gw; i++) {
            const r3f_vt *q = &t[j * gw + i];
            if (!q->on) continue;
            any = 1;
            if (q->lo < lo) lo = q->lo;
            if (q->hi > hi) hi = q->hi;
            if (q->mrg > mrg) mrg = q->mrg;
            if (q->X0 < X0) X0 = q->X0;
            if (q->X1 > X1) X1 = q->X1;
            if (q->Z0 < Z0) Z0 = q->Z0;
            if (q->Z1 > Z1) Z1 = q->Z1;
        }
    if (!any) return;
    st = r3f_sphere(F, X0, X1, Z0, Z1, lo, hi, mrg);
    if (!st) return;
    if (s == 1) { m[z * gw + x] = (uint8_t)(st | t[z * gw + x].fl); return; }
    r3f_viswalk(F, t, m, gw, gh, x, z, s / 2, st == 2); r3f_viswalk(F, t, m, gw, gh, x + s / 2, z, s / 2, st == 2);
    r3f_viswalk(F, t, m, gw, gh, x, z + s / 2, s / 2, st == 2); r3f_viswalk(F, t, m, gw, gh, x + s / 2, z + s / 2, s / 2, st == 2);
}
/* the map for the frame (F's cull 2, its rows the whole screen): every tile the ground's walk or the pines' looks
   at, each as what is drawn from it: the ground's tile at its level (a large tile: the whole of it, for each of
   its 16-cell tiles), the pines' (level 0's heights, 24 under to the tallest tip over, as their tile's box; a
   crown's reach past the square in mrg), its baked pieces' box and its low wood's body's (each may stand past
   the tile's square). The caller frees F->vis */
static void r3f_vismap(const r3f_world *w, r3f_frame *F) {
    r3f_lev V;
    int T = w->t, bigf = w->tf / w->t, tx, tz, top;
    int tx0 = r3f_fdiv(F->gx - F->far_ - T, T), tx1 = r3f_fdiv(F->gx + F->far_ + T, T), tz0 = r3f_fdiv(F->gz - F->far_, T), tz1 = r3f_fdiv(F->gz + F->far_, T);
    int gx0 = tx0, gx1 = tx1, gz0 = tz0, gz1 = tz1;       /* the ground's walk's tiles (r3f_ground) */
    int cx = (int)(F->ux8 >> 8), cz = (int)(F->uz8 >> 8), R = F->LOOP16 / 16, PR = F->R16 / 16;
    int px0 = r3f_fdiv(cx - R, T), px1 = r3f_fdiv(cx + R, T), pz0 = r3f_fdiv(cz - R, T), pz1 = r3f_fdiv(cz + R, T);   /* the pines' (r3f_pines) */
    int bx0 = r3f_fdiv(cx - F->far_, T), bx1 = r3f_fdiv(cx + F->far_, T), bz0 = r3f_fdiv(cz - F->far_, T), bz1 = r3f_fdiv(cz + F->far_, T);   /* the bodies' (r3f_domes) */
    int gw, gh;
    r3f_vt *t;
    uint8_t *m;
    r3f_levels(F, T, &V);
    if (bigf > 1) {
        gx0 = r3f_fdiv(gx0, bigf) * bigf; gx1 = r3f_fdiv(gx1, bigf) * bigf + bigf - 1;
        gz0 = r3f_fdiv(gz0, bigf) * bigf; gz1 = r3f_fdiv(gz1, bigf) * bigf + bigf - 1;
    }
    tx0 = gx0; tx1 = gx1; tz0 = gz0; tz1 = gz1;
    if (F->D16) { if (px0 < tx0) tx0 = px0; if (px1 > tx1) tx1 = px1; if (pz0 < tz0) tz0 = pz0; if (pz1 > tz1) tz1 = pz1; }
    if (bx0 < tx0) tx0 = bx0;
    if (bx1 > tx1) tx1 = bx1;
    if (bz0 < tz0) tz0 = bz0;
    if (bz1 > tz1) tz1 = bz1;
    gw = tx1 - tx0 + 1; gh = tz1 - tz0 + 1;
    t = (r3f_vt *)calloc((size_t)gw * gh, sizeof *t);
    m = (uint8_t *)calloc((size_t)gw * gh, 1);
    {   /* the sides' slopes' lengths, up: the whole roots of f^2 + 121^2 and f^2 + 97^2, and one */
        int64_t f = F->focal;
        F->s121 = r3f_isqrt(f * f + 121 * 121) + 1; F->s97 = r3f_isqrt(f * f + 97 * 97) + 1;
    }
    for (tz = tz0; tz <= tz1; tz++)
        for (tx = tx0; tx <= tx1; tx++) {
            r3f_vt *q = &t[(tz - tz0) * gw + (tx - tx0)];
            if (tx >= gx0 && tx <= gx1 && tz >= gz0 && tz <= gz1) {   /* the ground's tile, as r3f_ground and r3f_tile have it */
                int L = r3f_level(F, &V, T, tx, tz), ts, nts, fq, ti;
                const uint8_t *de;
                if (bigf > 1) { if (r3f_bigfar(F, &V, w, tx, tz)) L = R3F_NL - 1; else if (L > R3F_NL - 2) L = R3F_NL - 2; }
                ts = L == R3F_NL - 1 ? w->tf : w->t; nts = w->gn / ts; fq = ts / w->t;
                ti = (r3f_fdiv(tz, fq) & (nts - 1)) * nts + (r3f_fdiv(tx, fq) & (nts - 1));
                de = w->im + w->dir[L] + 5u * (uint32_t)ti;
                q->X0 = r3f_fdiv(tx, fq) * ts; q->X1 = q->X0 + ts; q->Z0 = r3f_fdiv(tz, fq) * ts; q->Z1 = q->Z0 + ts;
                q->lo = de[3]; q->hi = de[4]; q->mrg = 0; q->on = 1;
                r3f_n.peek++;
            }
            if (F->D16 && tx >= px0 && tx <= px1 && tz >= pz0 && tz <= pz1) {   /* its pines, as r3f_pines has their tile's box */
                int ti = (tz & (w->nt - 1)) * w->nt + (tx & (w->nt - 1));
                const uint8_t *de = w->im + w->dpine + 3u * (uint32_t)ti, *d0 = w->im + w->dir[0] + 5u * (uint32_t)ti;
                int64_t ddx = cx < tx * T ? tx * T - cx : cx > tx * T + T - 1 ? cx - (tx * T + T - 1) : 0, ddz = cz < tz * T ? tz * T - cz : cz > tz * T + T - 1 ? cz - (tz * T + T - 1) : 0;
                if (r3f_u24(de + 3) != r3f_u24(de) && ddx * ddx + ddz * ddz < (int64_t)PR * PR) {
                    int lo = d0[3] - 24, hi = d0[4] + (3 * F->H[1] + 1) / 2 + 2;
                    r3f_vt_add(q, tx * T, tx * T + T, tz * T, tz * T + T, lo < 0 ? 0 : lo, hi > 255 ? 255 : hi);
                    q->mrg = 320;                         /* a crown's corner past its cell: its half width x root 2, under 1.25 cells */
                    r3f_n.peek++;
                }
            }
            if (tx >= gx0 && tx <= gx1 && tz >= gz0 && tz <= gz1) {   /* its baked pieces (r3f_pieces: the ground's tiles), their box */
                const uint8_t *de = w->im + w->dpiece + 3u * (uint32_t)((tz & (w->nt - 1)) * w->nt + (tx & (w->nt - 1))), *pb = w->im + r3f_u24(de);
                if (r3f_u24(de + 3) != r3f_u24(de)) {
                    r3f_vt_add(q, tx * T + r3f_s16(pb + 4), tx * T + r3f_s16(pb + 6), tz * T + r3f_s16(pb + 8), tz * T + r3f_s16(pb + 10), pb[2], pb[3]);
                    q->fl |= 4; r3f_n.peek++;
                }
            }
            if (tx >= bx0 && tx <= bx1 && tz >= bz0 && tz <= bz1) {   /* its low wood's body (r3f_domes), its box */
                const uint8_t *de = w->im + w->ddome + 3u * (uint32_t)((tz & (w->nt - 1)) * w->nt + (tx & (w->nt - 1))), *pb = w->im + r3f_u24(de);
                if (r3f_u24(de + 3) != r3f_u24(de)) {
                    r3f_vt_add(q, tx * T + r3f_s16(pb + 8), tx * T + r3f_s16(pb + 10), tz * T + r3f_s16(pb + 12), tz * T + r3f_s16(pb + 14), pb[6], pb[7]);
                    q->fl |= 8; r3f_n.peek++;
                }
            }
        }
    for (top = 1; top < gw || top < gh; top *= 2) ;
    r3f_viswalk(F, t, m, gw, gh, 0, 0, top, 0);
    free(t);
    F->vis = m; F->vx0 = tx0; F->vz0 = tz0; F->vw = gw; F->vh = gh;
}

/* ---- the materials' rules ---- */
/* (the worlds checked so far have no sea triangle it changes: a sea triangle's material is water already) */
static int r3f_remap_sea(int m) {                        /* all sea: land -> shallow water (the model's waterify) */
    int m1 = m & 15, m2 = (m >> 4) & 15, f = m >> 8;
    if (m1 > 2) m1 = 2;
    if (m2 > 2) m2 = 2;
    if (!f || m1 == m2) return m1;
    return m1 | m2 << 4 | f << 8;
}
static int r3f_low(int c) { return c == 3 ? 0 : c == 4 || c == 5 || c == 6 ? 1 : c == 7 || c == 8 ? 2 : -1; }   /* sand, grass, forest floor */
static int r3f_light(const r3f_frame *F, int m, int s, int dk) {   /* the model's tin_s: the flat ground's level, a roof's shade */
    int m1 = m & 15, v = s, drock = (F->sw & R3F_MERGE) && !(F->sw & R3F_SPLIT) ? 8 : 11;
    int dull = m1 == 10 || m1 == 12 || m1 == drock || ((F->sw & R3F_GRAYM) && m1 == 14);
    if ((F->sw & R3F_FLATG) && R3F_BRK != 3 && m1 > 2 && !((F->sw & R3F_VOLC) && (F->sw & R3F_MERGE) && (m1 == 11 || m1 == 13)) && !dull) v = F->flatlevel;
    return v * dk / 255;
}
typedef struct { int x, z, h, d, g, dg, sd, fo, dsd, dfo, ht, dht; } r3f_pv;   /* a vertex as the blob has it */
static int r3f_qhot(const r3f_pv *v, int kq) { return ((v->ht * 256 + v->dht * kq) * 4369 + 2048) >> 12; }
static int r3f_qlow(const r3f_pv *const *v, const int *kq, int own, int *w) {
    static int rc[512];
    int sh[3][3], i, o, best = -1, bmax = 115;
    if (!rc[1]) for (i = 1; i < 512; i++) rc[i] = (65536 + i / 2) / i;
    for (i = 0; i < 3; i++) {
        int S = v[i]->sd * 256 + v[i]->dsd * kq[i], Fo = v[i]->fo * 256 + v[i]->dfo * kq[i], O = 3840 - S - Fo;
        sh[i][0] = S; sh[i][2] = Fo; sh[i][1] = O < 0 ? 0 : O;
    }
    for (o = 0; o < 3; o++)
        if (o != own)
            for (i = 0; i < 3; i++) if (sh[i][o] > bmax) { bmax = sh[i][o]; best = o; }
    if (best < 0) return -1;
    for (i = 0; i < 3; i++) {
        int d = (sh[i][own] + sh[i][best]) >> 4, n = sh[i][best] >> 4, x = d ? (n * rc[d] + 8) >> 4 : 0;
        w[i] = x > 4096 ? 4096 : x;
    }
    return best;
}

/* ---- the calls ---- */
typedef struct { uint8_t *p; uint32_t n, cap; } r3f_out;
static void r3f_put(uint8_t *p, int64_t v, int n) { int i; for (i = 0; i < n; i++) p[i] = (uint8_t)(v >> (8 * i)); }
/* the state a call is made in (the model's cur_...): the ground flag, the shadow, fine, the sea's, the land's, the
   opacity (16 solid), the pattern's offset, the kind */
typedef struct { int terr, shadow, fine, sea, land, a, pat, kind; } r3f_st;
/* a call (the model's vd_rec): the material m (two and a share), the light s, the corners' camera-space places and
   their blend shares (mw) or, where the material is one, their opacities (al) */
static void r3f_call_st(const r3f_frame *F, r3f_out *o, const r3f_v *const *v, const int *mw, const int *al, int m, int s, const r3f_st *S) {
    uint8_t *b;
    int k, mm = m & 15, m2 = (m >> 4) & 15, mwp = (F->sw & R3F_BLEND) && m2 && m2 != mm;
    int flat = (F->sw & R3F_FLATG) && (S->terr == 1 || S->terr == 3) && !S->sea;
    if (o->n == o->cap) { o->cap = o->cap ? o->cap * 2 : 8192; o->p = (uint8_t *)realloc(o->p, (size_t)o->cap * R3F_CALL); }
    b = o->p + (size_t)o->n++ * R3F_CALL;
    memset(b, 0, R3F_CALL);
    if ((F->sw & R3F_MERGE) && !((F->sw & R3F_GRAYM) && S->land)) { if (mm == 14) mm = 9; if (m2 == 14) m2 = 9; }
    b[1] = (uint8_t)(S->terr | S->shadow << 2 | (S->fine || flat) << 4 | mwp << 5 | flat << 6);
    b[2] = (uint8_t)(mm | m2 << 4); b[3] = (uint8_t)(m >> 8); b[4] = (uint8_t)s; b[5] = (uint8_t)S->a; b[6] = (uint8_t)S->pat;
    b[7] = (uint8_t)((F->sw & R3F_FAM) ? S->kind << 4 : S->kind);
    for (k = 0; k < 3; k++) {
        r3f_put(b + 8 + 11 * k, v[k]->cx, 3); r3f_put(b + 11 + 11 * k, v[k]->cy, 3); r3f_put(b + 14 + 11 * k, v[k]->cz, 3);
        r3f_put(b + 17 + 11 * k, mwp ? mw[k] : al[k], 2);
    }
}
/* the ground's: the frame's ground flag and kind, solid, no pattern */
static void r3f_call(const r3f_frame *F, r3f_out *o, const r3f_v *const *v, const int *mw, int m, int s, int sea, int land) {
    static const int solid[3] = { 4096, 4096, 4096 };
    r3f_st S = { F->terr, 0, 0, sea, land, 16, 0, F->kind };
    r3f_call_st(F, o, v, mw, solid, m, s, &S);
}

/* a tile's blob, its ground's calls and its skirts'. (tx, tz): the 16-cell tile it is drawn from (a large one: its first) */
typedef struct { int a, b, c, pal; } r3f_pt;
typedef struct { int m, s, sea, dk; } r3f_pp;
static int r3f_tile(const r3f_world *w, const r3f_frame *F, const r3f_lev *V, int L, int tx, int tz, r3f_out *o) {
    int ts = L == R3F_NL - 1 ? w->tf : w->t, nts = w->gn / ts, f = ts / w->t;
    int ti = (r3f_fdiv(tz, f) & (nts - 1)) * nts + (r3f_fdiv(tx, f) & (nts - 1));
    const uint8_t *de = w->im + w->dir[L] + 5u * (uint32_t)ti;
    int vs = F->cull == 2 ? r3f_vis(F, tx, tz) : 1;       /* (the tree's walk: the tile's state) */
    r3f_bits B = { w->im + r3f_u24(de), (vs ? r3f_n.dir++ : 0, 0) };
    int big, nu, nt, np, ns = 0, fl, G, Wf, H, D, grouped, hlo, hb, db = 0, sb = 0, cb = r3f_nbits(ts * 16), bb = r3f_nbits(ts), ib, pb, tb;
    int bnt[4] = { 0, 0, 0, 0 }, box[4][6], gout[4] = { 0, 0, 0, 0 }, i, k, q, g, gend, bigf = w->tf / w->t;
    int X0c = r3f_fdiv(tx, f) * ts, Z0c = r3f_fdiv(tz, f) * ts;   /* the tile's corner, cells */
    static r3f_pv *pv; static r3f_v *cv; static r3f_pt *tr; static uint8_t *sfl, (*sfv)[3], *tgr; static int cap;
    r3f_pp pal[256];
    static const int LOWM[3] = { 3, 4, 7 };
    if (F->cull == 2) { if (!vs) return 0; }             /* the tree's walk has said: off the screen */
    else if (F->cull && r3f_box_out(F, X0c, X0c + ts, Z0c, Z0c + ts, de[3], de[4])) return 0;   /* the tile's box: the directory's heights */
    big = (int)r3f_get(&B, 1);
    if (big) { nu = (int)r3f_get(&B, 14); nt = (int)r3f_get(&B, 14); np = (int)r3f_get(&B, 8); ns = (int)r3f_get(&B, 14); }
    else { nu = (int)r3f_get(&B, 6); nt = (int)r3f_get(&B, 6); np = (int)r3f_get(&B, 4); }
    fl = (int)r3f_get(&B, 4); G = fl & 1; Wf = fl >> 1 & 1; H = fl >> 2 & 1; D = fl >> 3 & 1;
    grouped = (int)r3f_get(&B, 1);
    hlo = (int)r3f_get(&B, 10); hb = (int)r3f_get(&B, 4);
    if (D) { db = (int)r3f_get(&B, 4); sb = (int)r3f_get(&B, 3); }
    ib = r3f_nbits(nu > 1 ? nu - 1 : 1); pb = np > 1 ? r3f_nbits(np - 1) : 0; tb = r3f_nbits(nt);
    if (grouped) {
        for (i = 0; i < 4; i++) {
            bnt[i] = (int)r3f_get(&B, tb);
            if (!bnt[i]) continue;
            for (k = 0; k < 4; k++) box[i][k] = (int)r3f_get(&B, bb);   /* its box x0, x1, z0, z1 (cells in the tile), its heights */
            box[i][4] = (int)r3f_get(&B, 8); box[i][5] = (int)r3f_get(&B, 8);
            gout[i] = F->cull && vs != 2   /* (a tile wholly on the screen: its blocks are) */
                      && r3f_box_out(F, X0c + box[i][0], X0c + box[i][1], Z0c + box[i][2], Z0c + box[i][3], box[i][4], box[i][5]);
        }
    } else bnt[0] = nt;
    for (i = 0; i < np; i++) {
        pal[i].m = (int)r3f_get(&B, 12); pal[i].s = (int)r3f_get(&B, 6); pal[i].sea = (int)r3f_get(&B, 1);
        pal[i].dk = r3f_get(&B, 1) ? (int)r3f_get(&B, 8) : 255;
    }
    if (nu + nt + 8 > cap) {
        cap = nu + nt + 4096;
        pv = (r3f_pv *)realloc(pv, sizeof *pv * cap); cv = (r3f_v *)realloc(cv, sizeof *cv * cap); tr = (r3f_pt *)realloc(tr, sizeof *tr * cap);
        sfl = (uint8_t *)realloc(sfl, cap); sfv = (uint8_t (*)[3])realloc(sfv, 3 * (size_t)cap); tgr = (uint8_t *)realloc(tgr, cap);
    }
    for (i = 0; i < nu; i++) {
        r3f_pv *v = &pv[i];
        int64_t x8, z8, h8;
        memset(v, 0, sizeof *v);
        if (r3f_get(&B, 1)) { v->x = (int)r3f_get(&B, bb) * 16; v->z = (int)r3f_get(&B, bb) * 16; }
        else { v->x = (int)r3f_get(&B, cb); v->z = (int)r3f_get(&B, cb); }
        v->h = hlo + (int)r3f_get(&B, hb);
        if (D) v->d = r3f_sget(&B, db);
        if (G) { v->g = (int)r3f_get(&B, 4); if (D) v->dg = r3f_sget(&B, sb); }
        if (Wf) { v->sd = (int)r3f_get(&B, 4); v->fo = (int)r3f_get(&B, 4); if (D) { v->dsd = r3f_sget(&B, sb); v->dfo = r3f_sget(&B, sb); } }
        if (H) { v->ht = (int)r3f_get(&B, 4); if (D) v->dht = r3f_sget(&B, sb); }
        /* where it lies: the tile's corner (where the gather walks it: past the world's seam as it comes) and its 16ths;
           its height slid by its own distance: quarters x 64, the slide's part to the nearest */
        x8 = ((int64_t)r3f_fdiv(tx, f) * ts) * 256 + v->x * 16; z8 = ((int64_t)r3f_fdiv(tz, f) * ts) * 256 + v->z * 16;
        cv[i].kq = r3f_kq(F, V, L, x8, z8);
        h8 = (int64_t)v->h * 64 + ((v->d * cv[i].kq + 2) >> 2);
        r3f_xform(F, x8, z8, h8, &cv[i]);
        cv[i].mw = (int)h8;                              /* (kept for the skirt: its height) */
    }
    g = 0; gend = bnt[0];
    for (i = 0; i < nt; i++) {                           /* the triangles: a strip's codes, a group at a time */
        int first, code = (int)r3f_get(&B, 2);
        while (i >= gend && g + 1 < 4) gend += bnt[++g];
        first = !i || i == gend - bnt[g];
        if (!code) { tr[i].a = (int)r3f_get(&B, ib); tr[i].b = (int)r3f_get(&B, ib); tr[i].c = (int)r3f_get(&B, ib); }
        else {
            const r3f_pt *p = &tr[i - 1];
            tr[i].a = code == 1 ? p->c : code == 2 ? (R3F_BRK == 2 ? p->c : p->a) : p->b; tr[i].b = code == 1 ? p->b : code == 2 ? (R3F_BRK == 2 ? p->a : p->c) : p->a;
            tr[i].c = (int)r3f_get(&B, ib);
        }
        tr[i].pal = 0;
        if (pb) { if (r3f_get(&B, 1)) tr[i].pal = first ? 0 : tr[i - 1].pal; else tr[i].pal = (int)r3f_get(&B, pb); }
        sfl[i] = 0; tgr[i] = (uint8_t)g;
    }
    for (i = 0; i < ns; i++) {
        int t = (int)r3f_get(&B, tb);
        sfl[t] = (uint8_t)r3f_get(&B, 3); sfv[t][0] = (uint8_t)r3f_get(&B, 8); sfv[t][1] = (uint8_t)r3f_get(&B, 8); sfv[t][2] = (uint8_t)r3f_get(&B, 8);
        r3f_get(&B, 3);                                  /* (its corners on a cliff's top side: the flow patterns') */
    }
    for (i = 0; i < nt; i++) {                           /* the ground */
        const r3f_pp *p = &pal[tr[i].pal];
        int ci[3] = { tr[i].a, tr[i].b, tr[i].c }, m = p->m, A = p->m & 15, mw[3], kq[3];
        if (grouped && gout[tgr[i]]) continue;           /* its block is off the band */
        const r3f_v *v3[3] = { &cv[ci[0]], &cv[ci[1]], &cv[ci[2]] };
        const r3f_pv *p3[3] = { &pv[ci[0]], &pv[ci[1]], &pv[ci[2]] };
        for (k = 0; k < 3; k++) { mw[k] = (p->m >> 8) * 256; kq[k] = cv[ci[k]].kq; }
        if (A == 4 && (F->sw & R3F_GRASS)) {             /* the grass: its shade a corner, slid as the heights */
            for (k = 0; k < 3; k++) mw[k] = p3[k]->g * 256 + p3[k]->dg * kq[k];
            m = 4 | 5 << 4 | 8 << 8;
        }
        if ((F->sw & R3F_LAVAD) && A == 13) {            /* the lava: the crust and the glow by the hot shares */
            for (k = 0; k < 3; k++) mw[k] = r3f_qhot(p3[k], kq[k]);
            m = 13 | 11 << 4 | 8 << 8;
        }
        if ((F->sw & R3F_LOWB) && r3f_low(A) >= 0 && !p->sea) {   /* the low ground's three: a band */
            int w3[3], own = r3f_low(A), best = r3f_qlow(p3, kq, own, w3);
            if (best >= 0) { for (k = 0; k < 3; k++) mw[k] = w3[k]; m = LOWM[own] | LOWM[best] << 4 | 8 << 8; }
        }
        if (sfl[i] == 7) { for (k = 0; k < 3; k++) mw[k] = sfv[i][k] * 16; m = (m & 15) | 13 << 4 | 8 << 8; }   /* by the lava: scorched */
        if (sfl[i] == 6) { m = p->m; for (k = 0; k < 3; k++) mw[k] = sfv[i][k] * 64; }                             /* a cliff's face */
        else if (sfl[i] && sfl[i] != 7) { m = p->m; for (k = 0; k < 3; k++) mw[k] = sfv[i][k] * 256; }             /* a fall, its edge, its apron, a rim */
        r3f_call(F, o, v3, mw, p->sea && !sfl[i] ? r3f_remap_sea(m) : m, r3f_light(F, p->m, p->s, p->dk), p->sea, 1);
    }
    if (F->sw & R3F_SKIRT) {                             /* the skirts: the edges along the tile's sides, in the triangles' order */
        int nl[4];
        nl[0] = r3f_dlevel(F, V, w, tx, tz - 1); nl[1] = r3f_dlevel(F, V, w, tx, tz + 1); nl[2] = r3f_dlevel(F, V, w, tx - 1, tz); nl[3] = r3f_dlevel(F, V, w, tx + 1, tz);
        for (i = 0; i < nt; i++) {
            const r3f_pp *p = &pal[tr[i].pal];
            int e[3][2] = { { tr[i].a, tr[i].b }, { tr[i].b, tr[i].c }, { tr[i].c, tr[i].a } };
            for (q = 0; q < 3; q++) {
                const r3f_pv *a = &pv[e[q][0]], *b = &pv[e[q][1]];
                int side = a->z == 0 && b->z == 0 ? 0 : a->z == ts * 16 && b->z == ts * 16 ? 1 : a->x == 0 && b->x == 0 ? 2 : a->x == ts * 16 && b->x == ts * 16 ? 3 : -1;
                int nls, mwq[3], mm, ss;
                r3f_v va, vb, a2, b2;
                const r3f_v *t3[3];
                int64_t ax8, az8, bx8, bz8;
                if (side < 0 || e[q][0] == e[q][1]) continue;
                nls = nl[side];
                if (ts > w->t) {                         /* (a large tile: the 16-cell tile across this segment's middle) */
                    int64_t X0 = (int64_t)r3f_fdiv(tx, f) * ts * 16, Z0 = (int64_t)r3f_fdiv(tz, f) * ts * 16;   /* 16ths */
                    int nx = r3f_fdiv((int)((X0 * 2 + a->x + b->x) >> 5), w->t), nz = r3f_fdiv((int)((Z0 * 2 + a->z + b->z) >> 5), w->t);
                    nls = side == 0 ? r3f_dlevel(F, V, w, nx, tz - 1) : side == 1 ? r3f_dlevel(F, V, w, nx, tz + bigf) : side == 2 ? r3f_dlevel(F, V, w, tx - 1, nz) : r3f_dlevel(F, V, w, tx + bigf, nz);
                }
                if ((F->sw & R3F_MORPH) ? nls >= L : nls == L) continue;   /* (slid: the coarser tile's only) */
                va = cv[e[q][0]]; vb = cv[e[q][1]];
                ax8 = ((int64_t)r3f_fdiv(tx, f) * ts) * 256 + a->x * 16; az8 = ((int64_t)r3f_fdiv(tz, f) * ts) * 256 + a->z * 16;
                bx8 = ((int64_t)r3f_fdiv(tx, f) * ts) * 256 + b->x * 16; bz8 = ((int64_t)r3f_fdiv(tz, f) * ts) * 256 + b->z * 16;
                r3f_xform(F, ax8, az8, (int64_t)va.mw - F->drop8[L], &a2);
                r3f_xform(F, bx8, bz8, (int64_t)vb.mw - F->drop8[L], &b2);
                mwq[0] = mwq[1] = mwq[2] = (p->m >> 8) * 256;
                mm = p->sea ? r3f_remap_sea(p->m) : p->m; ss = r3f_light(F, p->m, p->s, 255);
                t3[0] = &va; t3[1] = &vb; t3[2] = &b2; r3f_call(F, o, t3, mwq, mm, ss, p->sea, 1);
                t3[0] = &va; t3[1] = &b2; t3[2] = &a2; r3f_call(F, o, t3, mwq, mm, ss, p->sea, 1);
                t3[0] = &va; t3[1] = &b2; t3[2] = &vb; r3f_call(F, o, t3, mwq, mm, ss, p->sea, 1);
                t3[0] = &va; t3[1] = &a2; t3[2] = &b2; r3f_call(F, o, t3, mwq, mm, ss, p->sea, 1);
            }
        }
    }
    return nt;
}

/* ---- the baked pieces: a tile's records (tinpack.c: 12 B of head, a triangle 48 B, 24 more if its corners sway) ---- */
static int r3f_s16(const uint8_t *p) { int v = p[0] | p[1] << 8; return v >= 32768 ? v - 65536 : v; }
static int r3f_s24(const uint8_t *p) { int v = p[0] | p[1] << 8 | p[2] << 16; return v >= 1 << 23 ? v - (1 << 24) : v; }
static void r3f_pieces(const r3f_world *w, const r3f_frame *F, int tx0, int tx1, int tz0, int tz1, r3f_out *o) {
    int pass, tx, tz, k;
    for (pass = 1; pass <= 4; pass++)                    /* a piece in turn: the lips, the roofs, the falls' volume, the mist */
        for (tz = tz0; tz <= tz1; tz++)
            for (tx = tx0; tx <= tx1; tx++) {
                const uint8_t *de = w->im + w->dpiece + 3u * (uint32_t)((tz & (w->nt - 1)) * w->nt + (tx & (w->nt - 1)));
                uint32_t at = r3f_u24(de), end = r3f_u24(de + 3);
                const uint8_t *p = w->im + at, *r;
                int n, j, vs = F->cull == 2 ? r3f_visf(F, tx, tz) : 5;
                if (!(vs & 3) || !(vs & 4)) continue;      /* (the tree's walk: off the screen, or no piece here) */
                r3f_n.dir++;
                if (end == at) continue;
                r3f_n.bytes += 12;
                if (F->cull && (vs & 3) != 2
                    && r3f_box_out(F, tx * w->t + r3f_s16(p + 4), tx * w->t + r3f_s16(p + 6), tz * w->t + r3f_s16(p + 8), tz * w->t + r3f_s16(p + 10), p[2], p[3])) continue;
                n = p[0] | p[1] << 8;
                for (j = 0, r = p + 12; j < n; j++, r += 48 + (r[3] & 0x80 ? 24 : 0)) {
                    r3f_v v[3];
                    const r3f_v *v3[3] = { &v[0], &v[1], &v[2] };
                    int mw[3], al[3];
                    r3f_st S;
                    r3f_n.bytes += 4;
                    if ((r[3] & 0x7F) != pass) continue;
                    r3f_n.bytes += 44 + (r[3] & 0x80 ? 24 : 0);
                    for (k = 0; k < 3; k++) {
                        const uint8_t *q = r + 12 + 12 * k, *sw = r + 48 + 8 * k;
                        int64_t x8 = (int64_t)tx * w->t * 256 + r3f_s16(q), z8 = (int64_t)tz * w->t * 256 + r3f_s16(q + 2), h8 = r3f_s24(q + 4);
                        if (r[3] & 0x80) {               /* it sways: its place plus its sway x S, S = s1 + (s2 x 9011 >> 14), the table's sines */
                            int dx = r3f_s16(sw), dz = r3f_s16(sw + 2), dh = r3f_s16(sw + 4);
                            int64_t S14 = (dx | dz | dh) ? r3f_sin[((sw[6] - 9 * F->t) & 255) * 4] + ((r3f_sin[((sw[7] - (R3F_BRK == 5 ? 9 : 15) * F->t) & 255) * 4] * 9011) >> 14) : 0;
                            x8 += (dx * S14 + 8192) >> 14; z8 += (dz * S14 + 8192) >> 14; h8 += (dh * S14 + 8192) >> 14;
                        }
                        r3f_xform(F, x8, z8, h8, &v[k]);
                        al[k] = r3f_s16(q + 7); mw[k] = r3f_s16(q + 9);
                    }
                    S.terr = r[0] & 3; S.shadow = r[0] >> 2 & 3; S.fine = r[0] >> 4 & 1; S.sea = r[0] >> 5 & 1; S.land = r[0] >> 6 & 1;
                    S.a = r[1]; S.kind = r[2]; S.pat = pass == 4 ? (F->t >> 1) & 15 : r[11];
                    r3f_call_st(F, o, v3, mw, al, r[8] | r[9] << 8, r[10], &S);
                }
            }
}
/* ---- the low woods' bodies: a tile's mesh (16 B of head, its states 8 B, its vertices 9 B, its triangles) ---- */
static void r3f_domes(const r3f_world *w, const r3f_frame *F, r3f_out *o) {
    int cx = (int)(F->ux8 >> 8), cz = (int)(F->uz8 >> 8), T = w->t, tx, tz, k;
    int tx0 = r3f_fdiv(cx - F->far_, T), tx1 = r3f_fdiv(cx + F->far_, T), tz0 = r3f_fdiv(cz - F->far_, T), tz1 = r3f_fdiv(cz + F->far_, T);
    static r3f_v *tv; static int tvcap;
    static const int solid[3] = { 4096, 4096, 4096 };
    for (tz = tz0; tz <= tz1; tz++)
        for (tx = tx0; tx <= tx1; tx++) {
            const uint8_t *de = w->im + w->ddome + 3u * (uint32_t)((tz & (w->nt - 1)) * w->nt + (tx & (w->nt - 1)));
            uint32_t at = r3f_u24(de), end = r3f_u24(de + 3);
            const uint8_t *p = w->im + at, *pp, *pvx, *pt;
            int n, nv, np, ib, j, vs = F->cull == 2 ? r3f_visf(F, tx, tz) : 9;
            if (!(vs & 3) || !(vs & 8)) continue;          /* (the tree's walk: off the screen, or no body here) */
            r3f_n.dir++;
            if (end == at) continue;
            r3f_n.bytes += 16;
            if (F->cull && (vs & 3) != 2
                && r3f_box_out(F, tx * T + r3f_s16(p + 8), tx * T + r3f_s16(p + 10), tz * T + r3f_s16(p + 12), tz * T + r3f_s16(p + 14), p[6], p[7])) continue;
            n = p[0] | p[1] << 8; nv = p[2] | p[3] << 8; np = p[4] ? p[4] : 256; ib = nv <= 256 ? 1 : 2;
            pp = p + 16; pvx = pp + 8 * np; pt = pvx + 9 * nv;
            r3f_n.bytes += 8 * np + 9 * nv + n * (3 * ib + 1);
            if (nv > tvcap) { tvcap = nv + 1024; tv = (r3f_v *)realloc(tv, sizeof *tv * tvcap); }
            for (j = 0; j < nv; j++) {
                const uint8_t *q = pvx + 9 * j;
                r3f_xform(F, (int64_t)tx * T * 256 + r3f_s16(q), (int64_t)tz * T * 256 + r3f_s16(q + 2), r3f_s24(q + 4), &tv[j]);
                tv[j].mw = r3f_s16(q + 7);
            }
            for (j = 0; j < n; j++) {
                const uint8_t *r = pt + (uint32_t)j * (3 * ib + 1), *s8 = pp + 8 * r[3 * ib];
                const r3f_v *v3[3];
                int mw[3];
                r3f_st S = { s8[0] & 3, R3F_BRK == 6 ? 0 : s8[0] >> 2 & 3, s8[0] >> 4 & 1, s8[0] >> 5 & 1, s8[0] >> 6 & 1, s8[1], s8[2], s8[3] };
                for (k = 0; k < 3; k++) { v3[k] = &tv[ib == 1 ? r[k] : r[2 * k] | r[2 * k + 1] << 8]; mw[k] = v3[k]->mw; }
                r3f_call_st(F, o, v3, mw, solid, s8[4] | s8[5] << 8, s8[6], &S);
            }
        }
}

/* ---- the pines and the low woods' trees (the model's pines_draw and pine_q) ---- */
#define R3F_HDR 512                                       /* the .fin's head */
static uint32_t r3f_hash2(const r3f_frame *F, int x, int z) {   /* a cell's hash (the core's hash unit) */
    uint32_t hh = (uint32_t)x * 374761393u + (uint32_t)z * 668265263u + (uint32_t)F->seed * 2246822519u;
    hh = (hh ^ (hh >> 13)) * 1274126177u;
    return hh ^ (hh >> 16);
}
static void r3f_pine_tri(const r3f_frame *F, r3f_out *o, const r3f_v *a, const r3f_v *b, const r3f_v *c, int m, int l, int kind) {
    static const int solid[3] = { 4096, 4096, 4096 }, none[3] = { 0, 0, 0 };
    const r3f_v *v3[3] = { a, b, c };
    r3f_st S = { 2, 0, 0, 0, 0, 16, 0, kind };
    r3f_call_st(F, o, v3, none, solid, m, l, &S);
}
/* a trunk's face: a, b, c (x, height, z; x and z 256ths of a cell) turned to face out */
static void r3f_pine_face(const r3f_frame *F, r3f_out *o, const int64_t *a, const int64_t *b, const int64_t *q, int ox2, int oz2, int l) {
    int64_t ux = b[0] - a[0], uy = (b[1] - a[1]) * F->hs, uz = b[2] - a[2], wx = q[0] - a[0], wy = (q[1] - a[1]) * F->hs, wz = q[2] - a[2];
    int64_t nx = uy * wz - uz * wy, nz = ux * wy - uy * wx;
    r3f_v va, vb, vc;
    if (nx * ox2 + nz * oz2 > 0) { const int64_t *t = b; b = q; q = t; }
    r3f_xform(F, a[0], a[2], a[1] * 256, &va); r3f_xform(F, b[0], b[2], b[1] * 256, &vb); r3f_xform(F, q[0], q[2], q[1] * 256, &vc);
    r3f_pine_tri(F, o, &va, &vb, &vc, 9, l, F->ktrunk);
}
static int r3f_grid64(const uint8_t *grid, int L, int lx, int lz, int g0) {   /* the ground under a tile's cell at level L, units x 64 */
    const uint8_t *g = grid + 25 * (L - 1) + (lz >> 2) * 5 + (lx >> 2);
    int u = 2 * (lx & 3) + 1, w = 2 * (lz & 3) + 1;
    if (!L) return g0 * 64;
    return g[0] * (8 - u) * (8 - w) + g[1] * u * (8 - w) + g[5] * (8 - u) * w + g[6] * u * w;
}
static void r3f_pines(const r3f_world *w, const r3f_frame *F, const r3f_lev *V, r3f_out *o) {
    static const int SX[4] = { -1, 1, 1, -1 }, SZ[4] = { -1, -1, 1, 1 }, OFF8[8] = { -3, -2, -1, 0, 0, 1, 2, 3 };
    int cx = (int)(F->ux8 >> 8), cz = (int)(F->uz8 >> 8), T = w->t, R = F->LOOP16 / 16, PR = F->R16 / 16, tx, tz, i, k;
    int tx0 = r3f_fdiv(cx - R, T), tx1 = r3f_fdiv(cx + R, T), tz0 = r3f_fdiv(cz - R, T), tz1 = r3f_fdiv(cz + R, T);
    int64_t KD = (int64_t)1024 * F->D16 * F->D16, RK = ((int64_t)3200 << 16) / (KD >> 16), RD = ((int64_t)1 << 20) / F->D16;
    if (!F->D16) return;
    for (tz = tz0; tz <= tz1; tz++)
        for (tx = tx0; tx <= tx1; tx++) {
            int ti = (tz & (w->nt - 1)) * w->nt + (tx & (w->nt - 1)), n, g0, gb, hm, form, dm, gp, nc = 0, cells[256], L;
            const uint8_t *de = w->im + w->dpine + 3u * (uint32_t)ti, *d0 = w->im + w->dir[0] + 5u * (uint32_t)ti, *grid;
            uint32_t at = r3f_u24(de), end = r3f_u24(de + 3);
            r3f_bits B = { w->im + at, 0 };
            if (F->cull == 2 && !r3f_vis(F, tx, tz)) continue;   /* the tree's walk has said: off the screen */
            r3f_n.dir++;
            if (end == at) continue;
            {   /* the tile's nearest cell within the pines' reach; its box: level 0's heights 24 under to the tallest tip over */
                int64_t ddx = cx < tx * T ? tx * T - cx : cx > tx * T + T - 1 ? cx - (tx * T + T - 1) : 0, ddz = cz < tz * T ? tz * T - cz : cz > tz * T + T - 1 ? cz - (tz * T + T - 1) : 0;
                int lo = d0[3] - 24, hi = d0[4] + (3 * F->H[1] + 1) / 2 + 2;
                if (ddx * ddx + ddz * ddz >= (int64_t)PR * PR) continue;
                if (F->cull == 1 && r3f_box_out(F, tx * T, tx * T + T, tz * T, tz * T + T, lo < 0 ? 0 : lo, hi > 255 ? 255 : hi)) continue;
            }
            n = (int)r3f_get(&B, 9); g0 = (int)r3f_get(&B, 8); gb = (int)r3f_get(&B, 4); hm = (int)r3f_get(&B, 2); form = (int)r3f_get(&B, 1); dm = (int)r3f_get(&B, 1); gp = g0;
            if (form) { for (i = 0; i < T * T; i++) if (r3f_get(&B, 1)) cells[nc++] = i; }
            {   /* (the grids lie after the pines: found by reading past them) */
                r3f_bits B2 = B;
                for (i = 0; i < n; i++) r3f_get(&B2, (form ? 0 : 8) + gb + 2 + (hm == 3 ? 2 : 0));
                grid = B2.p + ((B2.n + 7) >> 3);
            }
            L = r3f_dlevel(F, V, w, tx, tz);
            for (i = 0; i < n; i++) {
                int cell = form ? cells[i] : (int)r3f_get(&B, 8), g1 = dm ? (gp += r3f_sget(&B, gb)) : g0 + (int)r3f_get(&B, gb), edge = (int)r3f_get(&B, 2), kind = hm == 3 ? (int)r3f_get(&B, 2) : hm;
                int x = tx * T + cell % T, z = tz * T + cell / T, lx = cell % T, lz = cell / T;
                int64_t dx = x - cx, dz = z - cz, ox8, oz8;
                int pine = kind < 2, H = F->H[kind], small = H <= 13, R16 = pine ? F->R16 : F->TREE16, FD16 = (pine ? 12 : 6) * 16;
                int r16 = (int)r3f_isqrt((dx * dx + dz * dz) * 256), g, lid, base, tip, foot, fade8, thin8 = 256, w8, jx8, jz8, jh, turn, loff, cs, sn;
                r3f_v vb[4], vt;
                if (r16 > F->LOOP16 || r16 >= R16 || (!pine && r16 > F->FR16)) continue;
                fade8 = r16 < R16 - FD16 ? 256 : ((R16 - r16) * 256) / FD16;
                if (pine && r16 > F->D16) {              /* thinned past the dense reach */
                    int64_t num = KD - (int64_t)(r3f_hash2(F, x * 59 + 7, z * 83 + 29) & 1023) * r16 * r16, keep8;
                    if (num <= 0) continue;
                    keep8 = ((num >> 16) * RK) >> 16;
                    if (keep8 < 256) fade8 = (int)((fade8 * keep8) >> 8);
                    thin8 = (int)((r16 * RD) >> 12);
                    if (thin8 > 563) thin8 = 563;
                    if (thin8 < 256) thin8 = 256;
                }
                {   /* its ground: the level's and the next's under its cell, by the slide */
                    int64_t A = r3f_grid64(grid, L, lx, lz, g1);
                    if (L >= R3F_NL - 1) g = (int)((A + 32) >> 6);
                    else {
                        int64_t Bn = r3f_grid64(grid, L + 1, lx, lz, g1);
                        int kq = r3f_kq(F, V, L, (int64_t)x * 256 + 128, (int64_t)z * 256 + 128);
                        g = (int)((A * 256 + (Bn - A) * kq + 8192) >> 14);
                    }
                }
                jx8 = (((int)(r3f_hash2(F, x * 17 + 3, z * 29 + 7) & 255) - 128) * 128) >> 8; jz8 = (((int)(r3f_hash2(F, x * 23 + 5, z * 13 + 1) & 255) - 128) * 128) >> 8;
                jh = (int)(r3f_hash2(F, x * 37 + 11, z * 41 + 9) & 255);
                lid = pine ? g : g + F->FFL;
                foot = g - 1;
                tip = small ? g + 13 + ((jh * 3 + 256) >> 9) : g + ((H * (307 + ((77 * jh) >> 8)) + 128) >> 8);
                if (pine) {
                    int TR16 = edge < 2 ? F->TRE16 : F->TRI16, kt8 = r16 < TR16 - F->HB16 ? 256 : r16 > TR16 + F->HB16 ? 0 : ((TR16 + F->HB16 - r16) * 256) / (2 * F->HB16);
                    int t8 = 10 * (205 + ((102 * jh) >> 8)), in8 = ((t8 * kt8) >> 8) - 2 * (256 - kt8);
                    base = g + ((in8 * fade8 + 32768) >> 16);
                    tip = g + (((tip - g) * fade8 + 128) >> 8);
                    if (!edge) tip = base + (tip - base) * 3 / 4;
                    if (tip <= base + 1) continue;
                } else {
                    base = lid - H / 4;
                    if (!edge) tip = base + (tip - base) * 2 / 3;
                    tip = lid + (((tip - lid) * fade8 + 128) >> 8);
                    if (tip <= lid) continue;
                }
                w8 = ((((small ? 154 : 192) * (218 + ((77 * jh) >> 8))) >> 8) * thin8) >> 8;
                if (fade8 < 256) w8 = (w8 * (102 + ((154 * fade8) >> 8))) >> 8;
                ox8 = (int64_t)x * 256 + 128 + jx8; oz8 = (int64_t)z * 256 + 128 + jz8;
                {
                    int m8 = (w8 * 362) >> 8;
                    /* (the tree's walk: no box for a tree that will be a stamp: off the screen, its own set-up refuses it for
                       less than a box; one for a tree of triangles, 4 to 12 calls, in a tile across the screen's edge) */
                    if ((F->cull == 1 || (F->cull == 2 && r3f_vis(F, tx, tz) != 2 && !(pine && F->SC16 && r16 > F->SC16))) && r3f_box_out(F, (int)((ox8 - m8) >> 8), (int)((ox8 + m8 + 255) >> 8), (int)((oz8 - m8) >> 8), (int)((oz8 + m8 + 255) >> 8), pine ? foot : base, tip)) continue;
                }
                turn = (int)(r3f_hash2(F, x * 53 + 7, z * 71 + 3) & 7);
                loff = OFF8[(r3f_hash2(F, x * 29 + 11, z * 37 + 5) >> 4) & 7];
                if (pine && F->SC16 && r16 > F->SC16) {  /* far: a scaled stamp's record, if it can be one */
                    static const int OX[4] = { 0, 1, 0, -1 }, OZ[4] = { -1, 0, 1, 0 }, TE[4] = { 162, 434, 972, 2472 };
                    r3f_v p3[3];
                    int64_t ex = F->cx - ox8, ez = F->cz - oz8, ccy, ccz, dy, z1, u, wv, au, aw;
                    int64_t sp = r3f_sinq(F->pitch, F->pf), cp = r3f_sinq(F->pitch + 256, F->pf);
                    int ei, lt = 0, sec, Bt = (turn * 32 - 32) & 1023, l4[4];
                    r3f_xform(F, ox8, oz8, (int64_t)tip * 256, &p3[0]);
                    {   /* one point a tree: the crown's foot and the trunk's from the tip (r3d_ref.c, pine_scaled's head: a point
                           straight down d is the tilt's cosine of d lower in camera space, its sine deeper) */
                        int64_t db = (int64_t)(tip - base) * F->hs, df = (int64_t)(tip - foot) * F->hs;
                        p3[1] = p3[0]; p3[1].cy = p3[0].cy - ((db * cp) >> 14); p3[1].cz = p3[0].cz + ((db * sp) >> 14);
                        p3[2] = p3[0]; p3[2].cy = p3[0].cy - ((df * cp) >> 14); p3[2].cz = p3[0].cz + ((df * sp) >> 14) + (R3F_BRK == 10);
                    }
                    ccy = (p3[0].cy + p3[1].cy) >> 1; ccz = (p3[0].cz + p3[1].cz) >> 1;
                    if (p3[0].cz >= F->znear && p3[1].cz >= F->znear && !((int64_t)(tip - base) * F->hs * F->focal > 64 * ccz)) {
                        uint8_t *b;
                        dy = (ccy * cp - ccz * sp) >> 14; z1 = (ccy * sp + ccz * cp) >> 14;
                        for (ei = 0; ei < 4 && -dy * 1024 >= z1 * TE[ei]; ei++) ;
                        u = ex * r3f_sin[(Bt + 256) & 1023] + ez * r3f_sin[Bt]; wv = ez * r3f_sin[(Bt + 256) & 1023] - ex * r3f_sin[Bt];
                        au = u < 0 ? -u : u; aw = wv < 0 ? -wv : wv;
                        if (u > 0 && wv >= 0) sec = 0; else if (u <= 0 && wv > 0) { sec = 4; au = wv; aw = -u; } else if (u < 0 && wv <= 0) sec = 8; else { sec = 12; au = -wv; aw = u; }
                        sec += aw * 1024 < au * 424 ? 0 : aw < au ? 1 : au * 1024 > aw * 424 ? 2 : 3;
                        for (k = 0; k < 4; k++) {
                            l4[k] = F->lc[kind][turn][k] + loff;
                            l4[k] = l4[k] < 0 ? 0 : l4[k] > 48 ? 48 : l4[k];
                            if (OX[k] * ex + OZ[k] * ez > 0 && F->lt[k] > lt) lt = F->lt[k];
                        }
                        if (o->n == o->cap) { o->cap = o->cap ? o->cap * 2 : 8192; o->p = (uint8_t *)realloc(o->p, (size_t)o->cap * R3F_CALL); }
                        b = o->p + (size_t)o->n++ * R3F_CALL;
                        memset(b, 0, R3F_CALL);
                        b[1] = 0x80; b[2] = (uint8_t)((sec & 3) * 5 + ei); b[3] = (uint8_t)((sec >> 2) | (base > g + 1 ? 4 : 0));
                        b[4] = (uint8_t)((tip - base) * F->hs); b[5] = (uint8_t)((tip - base) * F->hs >> 8); b[6] = (uint8_t)w8; b[40] = (uint8_t)(w8 >> 8);
                        b[7] = (uint8_t)((F->sw & R3F_FAM) ? F->kpine << 4 : F->kpine);
                        for (k = 0; k < 3; k++) { r3f_put(b + 8 + 11 * k, p3[k].cx, 3); r3f_put(b + 11 + 11 * k, p3[k].cy, 3); r3f_put(b + 14 + 11 * k, p3[k].cz, 3); }
                        r3f_put(b + 19, 0, 3); r3f_put(b + 22, 0, 3); r3f_put(b + 25, ccz, 3);
                        b[17] = (uint8_t)l4[0]; b[18] = (uint8_t)l4[1]; b[28] = (uint8_t)l4[2]; b[29] = (uint8_t)l4[3]; b[39] = (uint8_t)(R3F_BRK == 9 ? 0 : lt);
                        continue;
                    }
                    /* (it can't be a stamp, so it is one of triangles: the tree's walk gives it the box it was spared) */
                    if (F->cull == 2 && r3f_vis(F, tx, tz) != 2) {
                        int m8 = (w8 * 362) >> 8;
                        if (r3f_box_out(F, (int)((ox8 - m8) >> 8), (int)((ox8 + m8 + 255) >> 8), (int)((oz8 - m8) >> 8), (int)((oz8 + m8 + 255) >> 8), pine ? foot : base, tip)) continue;
                    }
                }
                if (pine && base > g + 1)                /* the trunk */
                    for (k = 0; k < 4; k++) {
                        int k2 = (k + 1) & 3;
                        int64_t a[3] = { ox8 + SX[k] * 38, foot, oz8 + SZ[k] * 38 }, b[3] = { ox8 + SX[k2] * 38, foot, oz8 + SZ[k2] * 38 };
                        int64_t b1[3] = { b[0], base + 1, b[2] }, a1[3] = { a[0], base + 1, a[2] };
                        r3f_pine_face(F, o, a, b, b1, SX[k] + SX[k2], SZ[k] + SZ[k2], F->lt[k]);
                        r3f_pine_face(F, o, a, b1, a1, SX[k] + SX[k2], SZ[k] + SZ[k2], F->lt[k]);
                    }
                cs = r3f_sin[turn * 32 + 256]; sn = r3f_sin[turn * 32];
                for (k = 0; k < 4; k++)
                    r3f_xform(F, ox8 + (((int64_t)(SX[k] * cs - SZ[k] * sn) * w8) >> 14), oz8 + (((int64_t)(SX[k] * sn + SZ[k] * cs) * w8) >> 14), (int64_t)base * 256, &vb[k]);
                r3f_xform(F, ox8, oz8, (int64_t)tip * 256, &vt);
                for (k = 0; k < 4; k++) {
                    int k2 = (k + 1) & 3, l = F->lc[kind][turn][k] + (R3F_BRK == 8 ? 0 : loff);
                    r3f_pine_tri(F, o, &vb[k2], &vb[k], &vt, 7, l < 0 ? 0 : l > 48 ? 48 : l, pine ? F->kpine : F->kbroad);
                }
            }
        }
}

/* a frame's ground, its baked pieces, its low woods' bodies, its pines: every tile in reach, as the model walks them */
static void r3f_ground(const r3f_world *w, const r3f_frame *F, r3f_out *o) {
    r3f_lev V;
    int T = w->t, bigf = w->tf / w->t, tx, tz, i;
    int tx0 = r3f_fdiv(F->gx - F->far_ - T, T), tx1 = r3f_fdiv(F->gx + F->far_ + T, T), tz0 = r3f_fdiv(F->gz - F->far_, T), tz1 = r3f_fdiv(F->gz + F->far_, T);
    if (!r3f_sin[256]) for (i = 0; i < 1024; i++) r3f_sin[i] = (int16_t)lrint(sin(i * 2 * 3.14159265358979323846 / 1024) * 16384);
    r3f_levels(F, T, &V);
    if (bigf > 1) {                                      /* whole large tiles */
        tx0 = r3f_fdiv(tx0, bigf) * bigf; tx1 = r3f_fdiv(tx1, bigf) * bigf + bigf - 1;
        tz0 = r3f_fdiv(tz0, bigf) * bigf; tz1 = r3f_fdiv(tz1, bigf) * bigf + bigf - 1;
    }
    for (tz = tz0; tz <= tz1; tz++)
        for (tx = tx0; tx <= tx1; tx++) {
            int L = r3f_level(F, &V, T, tx, tz);
            if (bigf > 1) {
                if (r3f_bigfar(F, &V, w, tx, tz)) { if ((tx & (bigf - 1)) || (tz & (bigf - 1))) continue; L = R3F_NL - 1; }
                else if (L > R3F_NL - 2) L = R3F_NL - 2;
            }
            r3f_tile(w, F, &V, L, tx, tz, o);
        }
    r3f_pieces(w, F, tx0, tx1, tz0, tz1, o);
    r3f_domes(w, F, o);
    r3f_pines(w, F, &V, o);
}
/* the same once a frame, the walk a tree's: the tiles' map first (r3f_vismap), then the parts in their order,
   each reading the map where it tested a tile's box; a block's box, the pieces' and a body's only in a tile
   across the screen's edge, and there a tree's own if it is one of triangles; no box for a tree that will be a
   stamp. Its calls are some of the frame's own (every tile in reach),
   in their order, and every one of those that reaches the raster is among them (r3d_treecheck) */
static void r3f_ground_tree(const r3f_world *w, const r3f_frame *F, r3f_out *o) {
    r3f_frame G = *F;
    G.cull = 2; G.y0 = 0; G.y1 = 192;
    r3f_vismap(w, &G);
    r3f_ground(w, &G, o);
    free((void *)G.vis);
}
#endif
