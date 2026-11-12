/* ============================================================
 *  r3d_front.h -- the 3D core's front end, as specified: from the world's
 *  image in PSRAM ("R3W2": fpga/hx422_3d/ref/tinpack.c has the format) and a
 *  frame's camera, the ground's triangle calls, as the geometry engine
 *  takes them (the .vtx's 41 B records, emu/r3d_back.h: camera space).
 *
 *  Step 3a (docs/3d-core.md): the ground alone, every tile in reach, no
 *  culling. Whole numbers throughout; the model draws from the pack by the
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
 *  Not here yet: the pines, the baked pieces, the low woods' bodies, the
 *  culling by band, the flow patterns' state (the cart has none).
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
    return (int)r3f_le(h + 4, 4);
}

/* ---- the image ---- */
typedef struct {
    const uint8_t *im;
    int gn, t, tf, nt, ntf;                               /* the world's cells, a tile's, a large one's; tiles a side */
    uint32_t dir[R3F_NL];                                 /* each level's directory */
} r3f_world;
static int r3f_world_open(const uint8_t *im, uint32_t len, r3f_world *w) {
    int L;
    uint32_t d = 32;
    if (len < 32 || memcmp(im, "R3W2", 4) || im[7] != R3F_NL || im[10] != 5) return -1;
    w->im = im; w->gn = im[4] | im[5] << 8; w->t = im[6]; w->tf = im[9]; w->nt = w->gn / w->t; w->ntf = w->gn / w->tf;
    for (L = 0; L < R3F_NL; L++) { int n = L == R3F_NL - 1 ? w->ntf : w->nt; w->dir[L] = d; d += 5u * (uint32_t)n * (uint32_t)n; }
    return 0;
}
static uint32_t r3f_u24(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16; }

/* ---- bits, LSB first ---- */
typedef struct { const uint8_t *p; uint32_t n; } r3f_bits;
static unsigned r3f_get(r3f_bits *b, int k) {
    unsigned v = 0;
    int i;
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
    int64_t sy = r3f_sinq(F->yaw, F->yf), cy = r3f_sinq(F->yaw + 256, F->yf), sp = r3f_sinq(F->pitch, F->pf), cp = r3f_sinq(F->pitch + 256, F->pf);
    int64_t t = d2 - (int64_t)F->fall_r0 * F->fall_r0 * 65536, drop = (d2 * F->curv) >> 24, x1, z1;
    if (t > 0) drop += (t * F->fall) >> 24;
    dy -= drop;
    x1 = (dx * cy - dz * sy) >> 14;
    z1 = (dx * sy + dz * cy) >> 14;
    v->cx = x1; v->cy = (dy * cp + z1 * sp) >> 14; v->cz = (z1 * cp - dy * sp) >> 14;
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
/* a call (the model's vd_rec): the ground flag terr, the sea's and the land's, the material m (two and a share), the
   light s, the corners' camera-space places and shares; solid, no pattern */
static void r3f_call(const r3f_frame *F, r3f_out *o, const r3f_v *const *v, const int *mw, int m, int s, int sea, int land) {
    uint8_t *b;
    int k, mm = m & 15, m2 = (m >> 4) & 15, mwp = (F->sw & R3F_BLEND) && m2 && m2 != mm;
    int flat = (F->sw & R3F_FLATG) && (F->terr == 1 || F->terr == 3) && !sea;
    if (o->n == o->cap) { o->cap = o->cap ? o->cap * 2 : 8192; o->p = (uint8_t *)realloc(o->p, (size_t)o->cap * R3F_CALL); }
    b = o->p + (size_t)o->n++ * R3F_CALL;
    memset(b, 0, R3F_CALL);
    if ((F->sw & R3F_MERGE) && !((F->sw & R3F_GRAYM) && land)) { if (mm == 14) mm = 9; if (m2 == 14) m2 = 9; }
    b[1] = (uint8_t)(F->terr | flat << 4 | mwp << 5 | flat << 6);
    b[2] = (uint8_t)(mm | m2 << 4); b[3] = (uint8_t)(m >> 8); b[4] = (uint8_t)s; b[5] = 16; b[6] = 0;
    b[7] = (uint8_t)((F->sw & R3F_FAM) ? F->kind << 4 : F->kind);
    for (k = 0; k < 3; k++) {
        r3f_put(b + 8 + 11 * k, v[k]->cx, 3); r3f_put(b + 11 + 11 * k, v[k]->cy, 3); r3f_put(b + 14 + 11 * k, v[k]->cz, 3);
        r3f_put(b + 17 + 11 * k, mwp ? mw[k] : 4096, 2);
    }
}

/* a tile's blob, its ground's calls and its skirts'. (tx, tz): the 16-cell tile it is drawn from (a large one: its first) */
typedef struct { int a, b, c, pal; } r3f_pt;
typedef struct { int m, s, sea, dk; } r3f_pp;
static int r3f_tile(const r3f_world *w, const r3f_frame *F, const r3f_lev *V, int L, int tx, int tz, r3f_out *o) {
    int ts = L == R3F_NL - 1 ? w->tf : w->t, nts = w->gn / ts, f = ts / w->t;
    int ti = (r3f_fdiv(tz, f) & (nts - 1)) * nts + (r3f_fdiv(tx, f) & (nts - 1));
    const uint8_t *de = w->im + w->dir[L] + 5u * (uint32_t)ti;
    r3f_bits B = { w->im + r3f_u24(de), 0 };
    int big, nu, nt, np, ns = 0, fl, G, Wf, H, D, grouped, hlo, hb, db = 0, sb = 0, cb = r3f_nbits(ts * 16), bb = r3f_nbits(ts), ib, pb, tb;
    int bnt[4] = { 0, 0, 0, 0 }, i, k, q, g, gend, bigf = w->tf / w->t;
    static r3f_pv *pv; static r3f_v *cv; static r3f_pt *tr; static uint8_t *sfl, (*sfv)[3]; static int cap;
    r3f_pp pal[256];
    static const int LOWM[3] = { 3, 4, 7 };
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
            if (bnt[i]) r3f_get(&B, 4 * bb + 16);        /* (its box and its heights: the culling's, later) */
        }
    } else bnt[0] = nt;
    for (i = 0; i < np; i++) {
        pal[i].m = (int)r3f_get(&B, 12); pal[i].s = (int)r3f_get(&B, 6); pal[i].sea = (int)r3f_get(&B, 1);
        pal[i].dk = r3f_get(&B, 1) ? (int)r3f_get(&B, 8) : 255;
    }
    if (nu + nt + 8 > cap) {
        cap = nu + nt + 4096;
        pv = (r3f_pv *)realloc(pv, sizeof *pv * cap); cv = (r3f_v *)realloc(cv, sizeof *cv * cap); tr = (r3f_pt *)realloc(tr, sizeof *tr * cap);
        sfl = (uint8_t *)realloc(sfl, cap); sfv = (uint8_t (*)[3])realloc(sfv, 3 * (size_t)cap);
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
        sfl[i] = 0;
    }
    for (i = 0; i < ns; i++) {
        int t = (int)r3f_get(&B, tb);
        sfl[t] = (uint8_t)r3f_get(&B, 3); sfv[t][0] = (uint8_t)r3f_get(&B, 8); sfv[t][1] = (uint8_t)r3f_get(&B, 8); sfv[t][2] = (uint8_t)r3f_get(&B, 8);
        r3f_get(&B, 3);                                  /* (its corners on a cliff's top side: the flow patterns') */
    }
    for (i = 0; i < nt; i++) {                           /* the ground */
        const r3f_pp *p = &pal[tr[i].pal];
        int ci[3] = { tr[i].a, tr[i].b, tr[i].c }, m = p->m, A = p->m & 15, mw[3], kq[3];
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

/* a frame's ground: every tile in reach, as the model's gather walks them */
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
}
#endif
