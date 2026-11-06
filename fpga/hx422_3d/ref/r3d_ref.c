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
#define GN      256                     /* the grid window, cells (wraps) */
#define HS      24                      /* a height unit, in 1/256 cells */
#define SEA     70
static uint8_t hgt[GN * GN], mat[GN * GN], shd[GN * GN];
#define CELL(a, x, z) a[(((z) & (GN - 1)) * GN) + ((x) & (GN - 1))]

/* ---- parameters ---- */
static int opt_clip = 1;
static int opt_seed = 1, opt_dither = 1, opt_curv = 6, opt_haze = 13, opt_focal = 170, opt_scale = 3;

/* ---- tables the core holds ---- */
static int16_t SIN[1024];               /* Q14 */
static uint16_t RTAB[512];              /* 2^20 / m, m = 512..1023 */
static const uint8_t BAYER[4][4] = { { 0, 8, 2, 10 }, { 12, 4, 14, 6 }, { 3, 11, 1, 9 }, { 15, 7, 13, 5 } };

/* ---- the palette (5-bit RGB): BG1 materials, BG3 light, by adding ---- */
static const uint8_t PAL1[16][3] = {
    { 0, 0, 0 },                                  /* 0: transparent, never drawn (the backdrop) */
    { 2, 5, 14 }, { 3, 10, 18 }, { 22, 20, 12 },   /* deep water, shallow, sand */
    { 12, 19, 6 }, { 8, 15, 5 }, { 5, 11, 4 },     /* light grass, grass, dark grass */
    { 3, 9, 4 }, { 2, 6, 3 }, { 14, 10, 6 },       /* forest, dark forest, dirt */
    { 12, 11, 10 }, { 8, 8, 8 }, { 23, 24, 26 },   /* rock, dark rock, snow */
    { 16, 14, 10 }, { 18, 9, 7 }, { 8, 14, 26 },   /* road, town, the sky */
};
static const uint8_t ADD3[4][3] = { { 0, 0, 0 }, { 2, 2, 3 }, { 5, 5, 6 }, { 9, 9, 10 } };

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
            hf[z * GN + x] = v;
            if (v < lo) lo = v;
            if (v > hi) hi = v;
        }
    for (z = 0; z < GN; z++)
        for (x = 0; x < GN; x++) {
            double v = (hf[z * GN + x] - lo) / (hi - lo);
            int h = (int)(v * v * 255.0 * 1.15);          /* lowlands wider, peaks sharper */
            if (h > 255) h = 255;
            CELL(hgt, x, z) = (uint8_t)(h < SEA ? SEA : h);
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
                else if (slope > 1.1)  m = h > 170 ? 11 : 10;
                else if (h < 95)       m = n ? 4 : 5;
                else if (h < 125)      m = n ? 5 : 6;
                else if (h < 155)      m = n ? 7 : 8;
                else if (h < 195)      m = slope > 0.6 ? 11 : 10;
                else                   m = 12;
                CELL(shd, x, z) = (uint8_t)(m <= 2 ? 22 : (int)(b * 40.0 + 0.5));
                CELL(mat, x, z) = (uint8_t)m;
            }
    }
}

/* ============================================================ the core's arithmetic */
/* 2^30 / z, z > 0: normalise z to a 10-bit mantissa m (512..1023) and an
 * exponent k (z ~ m * 2^k, low bits dropped), then 2^20/m from the table,
 * shifted by 10 - k. One table, a leading-zero count and two shifters. */
static i64 recip30(i64 z) {
    int k = 0;
    i64 m = z, t;
    while (m >= 1024) { m >>= 1; k++; }
    while (m < 512)   { m <<= 1; k--; }
    t = RTAB[m - 512];
    return (10 - k) >= 0 ? (t << (10 - k)) : (t >> (k - 10));
}

typedef struct { i64 cx, cy, cz; i64 x, y; int iz; } vtx;   /* camera space, then Q4 screen */
typedef struct {
    i64 x[3], y[3];                     /* Q4 screen */
    int iz0;
    i64 a16, b16;                       /* the Z plane, per Q4 unit, Q16 */
    int px0, py0, px1, py1;             /* pixel bounds */
    uint8_t m, s;                       /* material, light (1/16 levels, 0..48) */
} tri;

typedef struct { i64 x, y, z; int yaw, pitch; } camera;
#define ZNEAR   256                     /* one cell: 2^30/z >> 6 fills 16 bits there */
#define GUARD   (16384 * 16)            /* the guard band, Q4 */
#define CX16    (120 * 16)
#define CY16    (96 * 16)

/* into camera space: x right, y up, z ahead */
static vtx transform(const camera *c, int xw, int zw, int h) {
    vtx v;
    i64 dx = (i64)xw * 256 - c->x, dz = (i64)zw * 256 - c->z, dy = (i64)h * HS - c->y;
    i64 sy = SIN[c->yaw & 1023], cy = SIN[(c->yaw + 256) & 1023];
    i64 sp = SIN[c->pitch & 1023], cp = SIN[(c->pitch + 256) & 1023];
    i64 x1, z1;
    dy -= ((dx * dx + dz * dz) * opt_curv) >> 24;            /* the world's curve */
    x1 = (dx * cy - dz * sy) >> 14;
    z1 = (dx * sy + dz * cy) >> 14;
    v.cx = x1;
    v.cy = (dy * cp + z1 * sp) >> 14;
    v.cz = (z1 * cp - dy * sp) >> 14;
    v.x = v.y = 0; v.iz = 0;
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
    project(&p);
    return p;
}

/* ---- stats for one frame ---- */
typedef struct { long gen, near, clipped, back, off, drawn, bins, tested, inside, written, holes; } stats;

#define MAXTRI 65536
static tri tris[MAXTRI];
static int ntri;
static int *bin[RTX * RTY], nbin[RTX * RTY], cbin[RTX * RTY];

static void bin_add(int b, int t) {
    if (nbin[b] == cbin[b]) {
        cbin[b] = cbin[b] ? cbin[b] * 2 : 256;
        bin[b] = (int *)realloc(bin[b], sizeof(int) * cbin[b]);
    }
    bin[b][nbin[b]++] = t;
}

static void setup(const vtx *v0, const vtx *v1, const vtx *v2, int m, int s, stats *st) {   /* projected */
    tri *t;
    i64 D, mnx, mxx, mny, mxy, na, nb, rD;
    int haze, tx, ty, i;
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
    haze = (int)((((v0->cz + v1->cz + v2->cz) >> 8) * opt_haze) >> 8);
    s += haze;
    t->s = (uint8_t)(s > 48 ? 48 : s);
    t->m = (uint8_t)m;
    for (ty = t->py0 >> 5; ty <= t->py1 >> 5; ty++)
        for (tx = t->px0 >> 5; tx <= t->px1 >> 5; tx++) { bin_add(ty * RTX + tx, ntri); st->bins++; }
    i = ntri++;
    (void)i;
    st->drawn++;
}

/* a triangle in camera space: all in front, set up; all behind, gone;
 * across the near plane, cut into the 3 or 4 corners in front (in order, so
 * the winding holds) and set up as one or two triangles */
static void triangle(const vtx *a, const vtx *b, const vtx *c, int m, int s, stats *st) {
    const vtx *v[3];
    vtx p[4];
    int i, n = 0, in = 0;
    v[0] = a; v[1] = b; v[2] = c;
    st->gen++;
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
static void grid_tri(const camera *c, int ax, int az, int bx, int bz, int qx, int qz, int s, stats *st) {
    int t, mx, mz, x0, z0;
    i64 cr = (i64)(bx - ax) * (qz - az) - (i64)(bz - az) * (qx - ax);
    vtx va, vb, vq;
    if (cr > 0) { t = bx; bx = qx; qx = t; t = bz; bz = qz; qz = t; }
    mx = ax + bx + qx; mz = az + bz + qz;                 /* 3 x the centroid */
    x0 = (mx >= 0 ? mx / 3 : -((-mx + 2) / 3)) & ~(s - 1);   /* floor, then to the s grid */
    z0 = (mz >= 0 ? mz / 3 : -((-mz + 2) / 3)) & ~(s - 1);
    va = transform(c, ax, az, CELL(hgt, ax, az));
    vb = transform(c, bx, bz, CELL(hgt, bx, bz));
    vq = transform(c, qx, qz, CELL(hgt, qx, qz));
    triangle(&va, &vb, &vq, CELL(mat, x0, z0), CELL(shd, x0, z0), st);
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
static const int RING_IN[3] = { 0, 20, 56 }, RING_OUT[3] = { 20, 56, 128 };

static void gather(const camera *c, stats *st) {
    int cx = (int)((c->x >> 8) & ~(i64)3), cz = (int)((c->z >> 8) & ~(i64)3);
    int r, x, z;
    for (r = 0; r < 3; r++) {
        int s = 1 << r, ri = RING_IN[r], ro = RING_OUT[r];
        int band = r < 2 ? 2 * s : 0;                     /* the outermost ring has no coarser one */
        int x0 = cx - ro, x1 = cx + ro, z0 = cz - ro, z1 = cz + ro;
        /* the inside of the ring: plain quads */
        for (z = z0 + band; z < z1 - band; z += s)
            for (x = x0 + band; x < x1 - band; x += s) {
                vtx a, b, cc, d;
                if (x >= cx - ri && x < cx + ri && z >= cz - ri && z < cz + ri) continue;
                a  = transform(c, x,     z,     CELL(hgt, x,     z));
                b  = transform(c, x + s, z,     CELL(hgt, x + s, z));
                cc = transform(c, x,     z + s, CELL(hgt, x,     z + s));
                d  = transform(c, x + s, z + s, CELL(hgt, x + s, z + s));
                triangle(&a, &cc, &b, CELL(mat, x, z), CELL(shd, x, z), st);
                triangle(&b, &cc, &d, CELL(mat, x, z), CELL(shd, x, z), st);
            }
        if (!band) continue;
        /* the outer band: 2s x 2s blocks, their outer sides the coarser ring's */
        for (z = z0; z < z1; z += 2 * s)
            for (x = x0; x < x1; x += 2 * s) {
                int south = z == z0, north = z + 2 * s == z1, west = x == x0, east = x + 2 * s == x1;
                if (south || north || west || east) block(c, x, z, s, south, east, north, west, st);
            }
    }
}

/* ============================================================ raster */
static uint8_t fb_m[SH][SW], fb_l[SH][SW];

static int level_of(int s, int x, int y) {
    int l;
    if (!opt_dither) { l = (s + 8) >> 4; return l > 3 ? 3 : l; }
    l = (s >> 4) + ((s & 15) > BAYER[y & 3][x & 3]);
    return l > 3 ? 3 : l;
}

/* The sky: what no triangle covers, colour 15 with the light rising toward
 * the bottom of the screen, dithered like the ground. A colour of its own,
 * not the backdrop: the siphon takes every HDMA channel, so there's none
 * for a backdrop gradient, and colour 0 stays black for the side columns
 * the window masks. */
#define SKY     15
static void sky_fill(void) {
    int x, y;
    for (y = 0; y < SH; y++) {
        int s = y * 48 / 120;
        for (x = 0; x < SW; x++)
            if (!fb_m[y][x]) { fb_m[y][x] = SKY; fb_l[y][x] = (uint8_t)level_of(s > 47 ? 47 : s, x, y); }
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

static void raster(stats *st) {
    static uint16_t zb[RT * RT];
    int tx, ty, k;
    for (ty = 0; ty < RTY; ty++)
        for (tx = 0; tx < RTX; tx++) {
            int x0 = tx * RT, y0 = ty * RT, b = ty * RTX + tx;
            memset(zb, 0, sizeof zb);
            for (k = 0; k < RT; k++) {
                int x;
                if (y0 + k >= SH) break;
                for (x = x0; x < x0 + RT && x < SW; x++) { fb_m[y0 + k][x] = 0; fb_l[y0 + k][x] = 0; }
            }
            for (k = 0; k < nbin[b]; k++) {
                const tri *t = &tris[bin[b][k]];
                int xa = t->px0 > x0 ? t->px0 : x0, xb = t->px1 < x0 + RT - 1 ? t->px1 : x0 + RT - 1;
                int ya = t->py0 > y0 ? t->py0 : y0, yb = t->py1 < y0 + RT - 1 ? t->py1 : y0 + RT - 1;
                int x, y;
                for (y = ya; y <= yb; y++)
                    for (x = xa; x <= xb; x++) {
                        i64 px = (i64)x * 16 + 8, py = (i64)y * 16 + 8, iz;
                        uint16_t *z = &zb[(y - y0) * RT + (x - x0)];
                        st->tested++;
                        if (!inside(t, px, py)) continue;
                        st->inside++;
                        iz = t->iz0 + ((t->a16 * (px - t->x[0]) + t->b16 * (py - t->y[0])) >> 16);
                        if (iz < 1) iz = 1;
                        if (iz > 65535) iz = 65535;
                        if (iz <= *z) continue;
                        *z = (uint16_t)iz;
                        fb_m[y][x] = t->m;
                        fb_l[y][x] = (uint8_t)level_of(t->s, x, y);
                        st->written++;
                    }
            }
        }
}

/* ============================================================ encode, the record, VRAM */
static uint8_t chr1[NTILE][32], chr3[NTILE][16];
static uint8_t vram[65536];

static void encode(void) {
    int p, r, c;
    for (p = 0; p < NTILE; p++) {
        int x0 = (p % TCOL) * 8, y0 = (p / TCOL) * 8;
        for (r = 0; r < 8; r++) {
            uint8_t b0 = 0, b1 = 0, b2 = 0, b3 = 0, c0 = 0, c1 = 0;
            for (c = 0; c < 8; c++) {
                int m = fb_m[y0 + r][x0 + c], l = fb_l[y0 + r][x0 + c], bit = 0x80 >> c;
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
            if (m != fb_m[y][x] || l != fb_l[y][x]) bad++;
            if (m == 0) col[0] = col[1] = col[2] = 0;      /* the backdrop, black */
            else
                for (k = 0; k < 3; k++) { o = PAL1[m][k] + ADD3[l][k]; col[k] = (uint8_t)(o > 31 ? 31 : o); }
            for (k = 0; k < 3; k++) rgb[(y * SW + x) * 3 + k] = (uint8_t)(col[k] * 255 / 31);
        }
    return bad;
}

/* CGRAM as the SNES loads it (256 B, colours 0-127, BGR555): colour 0 black
 * (the backdrop and the masked side columns), BG3's palette 2 the light
 * (colours 8-11, 8 transparent), BG1's palette 2 the materials (32-47) */
static void write_cgram(const char *path) {
    uint8_t cg[256];
    int i;
    FILE *f;
    memset(cg, 0, sizeof cg);
    for (i = 1; i < 4; i++) {
        int v = ADD3[i][0] | ADD3[i][1] << 5 | ADD3[i][2] << 10;
        cg[2 * (PAL * 4 + i)] = (uint8_t)v; cg[2 * (PAL * 4 + i) + 1] = (uint8_t)(v >> 8);
    }
    for (i = 1; i < 16; i++) {
        int v = PAL1[i][0] | PAL1[i][1] << 5 | PAL1[i][2] << 10;
        cg[2 * (PAL * 16 + i)] = (uint8_t)v; cg[2 * (PAL * 16 + i) + 1] = (uint8_t)(v >> 8);
    }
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
static stats frame(const camera *c, int parity, int prev_parity, const char *prefix) {
    static uint8_t rec[REC_BYTES], rgb[SW * SH * 3];
    stats st;
    char path[512];
    int i, n, bad;
    FILE *f;
    memset(&st, 0, sizeof st);
    ntri = 0;
    for (i = 0; i < RTX * RTY; i++) nbin[i] = 0;
    gather(c, &st);
    raster(&st);
    {   /* holes, a crack's signature: sky with ground both sides and ground above
           it in its column (a one-pixel notch in the skyline has only sky above) */
        int x, y, k, ground_above;
        for (y = 1; y < SH - 1; y++)
            for (x = 1; x < SW - 1; x++)
                if (!fb_m[y][x] && ((fb_m[y][x - 1] && fb_m[y][x + 1]) || (fb_m[y - 1][x] && fb_m[y + 1][x]))) {
                    for (k = 0, ground_above = 0; k < y; k++) ground_above |= fb_m[k][x] != 0;
                    st.holes += ground_above;
                }
    }
    sky_fill();
    encode();
    n = record(parity, rec, prev_parity);
    bad = preview(parity, rgb);
    if (n != REC_BYTES || bad) { fprintf(stderr, "layout round trip: %d bytes, %d pixels differ\n", n, bad); exit(1); }
    snprintf(path, sizeof path, "%s.rec", prefix);
    f = fopen(path, "wb");
    if (!f) { fprintf(stderr, "can't write %s\n", path); exit(1); }
    fwrite(rec, 1, (size_t)n, f);
    fclose(f);
    snprintf(path, sizeof path, "%s.png", prefix);
    write_png(path, rgb, SW, SH, opt_scale);
    return st;
}

/* the FPGA's clocks for a frame, by the doc's estimate: setup 16 a
 * triangle, a pixel tested a clock, 3 bytes a vertex fetched at 5 clocks,
 * the record written at 5 clocks a byte */
static long clocks(const stats *s) { return 16 * s->drawn + s->tested + 5 * 3 * (s->gen / 2 + s->gen / 4) + 5L * REC_BYTES; }

static void report(const char *what, const stats *s) {
    long c = clocks(s);
    printf("%s: %ld triangles, %ld drawn (%ld clipped; %ld behind, %ld back, %ld off), %ld bin entries, "
           "%ld pixels tested, %ld inside, %ld written (%.2fx overdraw), %ld holes; ~%ld clocks, %.2f ms at 96 MHz\n",
           what, s->gen, s->drawn, s->clipped, s->near, s->back, s->off, s->bins, s->tested, s->inside, s->written,
           (double)s->written / (SW * SH), s->holes, c, c / 96000.0);
}

static void init(void) {
    int i;
    uint32_t k, c;
    for (i = 0; i < 1024; i++) SIN[i] = (int16_t)lrint(sin(i * 2 * M_PI / 1024) * 16384);
    for (i = 0; i < 512; i++) RTAB[i] = (uint16_t)((1u << 20) / (512u + (unsigned)i));
    for (k = 0; k < 256; k++) { c = k; for (i = 0; i < 8; i++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1; crc_tab[k] = c; }
    bake();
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
                v[k].cz = RND(-600, 2400);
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

static int usage(void) {
    fprintf(stderr, "usage: r3d_ref [opts] shot <prefix> <x> <z> <alt> <yaw> <pitch>\n"
                    "       r3d_ref [opts] fly <dir> <frames>\n"
                    "       r3d_ref [opts] test       (clipping against a ray cast)\n"
                    "opts: -seed N -nodither -noclip -curv K -haze K -focal F -scale S\n");
    return 2;
}

int main(int argc, char **argv) {
    int a = 1;
    while (a < argc && argv[a][0] == '-') {
        if (!strcmp(argv[a], "-nodither")) { opt_dither = 0; a++; continue; }
        if (!strcmp(argv[a], "-noclip")) { opt_clip = 0; a++; continue; }
        if (a + 1 >= argc) return usage();
        if (!strcmp(argv[a], "-seed")) opt_seed = atoi(argv[a + 1]);
        else if (!strcmp(argv[a], "-curv")) opt_curv = atoi(argv[a + 1]);
        else if (!strcmp(argv[a], "-haze")) opt_haze = atoi(argv[a + 1]);
        else if (!strcmp(argv[a], "-focal")) opt_focal = atoi(argv[a + 1]);
        else if (!strcmp(argv[a], "-scale")) opt_scale = atoi(argv[a + 1]);
        else return usage();
        a += 2;
    }
    if (a >= argc) return usage();
    init();
    if (!strcmp(argv[a], "test")) return test_clip(2000);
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
        s = frame(&c, 0, -1, argv[a + 1]);
        report(argv[a + 1], &s);
        return 0;
    }
    if (!strcmp(argv[a], "fly") && argc - a == 3) {
        int n = atoi(argv[a + 2]), f;
        long cmax = 0, csum = 0, holes = 0;
        char cgp[512];
        snprintf(cgp, sizeof cgp, "%s/cgram.bin", argv[a + 1]);
        write_cgram(cgp);
        for (f = 0; f < n; f++) {
            camera c;
            stats s;
            char pre[512], what[32];
            int ang = f * 1024 / (n > 0 ? n : 1);
            double th = ang * 2 * M_PI / 1024;
            int gx, gz, top = 0, i, j;
            c.x = (i64)((128 + 60 * cos(th)) * 256);
            c.z = (i64)((128 + 60 * sin(th)) * 256);
            gx = (int)(c.x >> 8); gz = (int)(c.z >> 8);
            for (j = -6; j <= 6; j++)                     /* clear the ground around */
                for (i = -6; i <= 6; i++) if (CELL(hgt, gx + i, gz + j) > top) top = CELL(hgt, gx + i, gz + j);
            c.y = (i64)top * HS + (i64)((8 + 3 * sin(th * 3)) * 256);
            c.yaw = (768 - ang) & 1023;                    /* along the circle */
            c.pitch = 56;
            snprintf(pre, sizeof pre, "%s/f%03d", argv[a + 1], f);
            snprintf(what, sizeof what, "f%03d", f);
            s = frame(&c, f & 1, f ? (f - 1) & 1 : -1, pre);
            report(what, &s);
            if (clocks(&s) > cmax) cmax = clocks(&s);
            csum += clocks(&s);
            holes += s.holes;
        }
        if (n > 0) printf("fly: %d frames, layout round trip OK every frame; clocks avg %.2f ms, worst %.2f ms of 50; %ld holes\n",
                          n, csum / (double)n / 96000.0, cmax / 96000.0, holes);
        return 0;
    }
    return usage();
}
