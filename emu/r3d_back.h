/* ============================================================
 *  r3d_back.h -- the 3D core's renderer as the RTL does it (docs/3d-core.md):
 *  step 3a's back end (a frame of set-up triangles rastered, depth-tested,
 *  shaded, dithered and encoded into a record in the 192hq player's layout,
 *  band by band) and step 3b's setup in front of it (a frame of camera-space
 *  triangles clipped at the near plane, projected and set up). The
 *  specification for the RTL (its benches check the second bus against this)
 *  and the PC emulator's renderer. r3d_backcheck (fpga/hx422_3d/ref) checks
 *  it against the model's own triangles and records.
 *
 *  Two kinds of scene, as r3d_ref -tridump writes them (little-endian; the
 *  model's tridump has the details):
 *    R3T1 (.tri, step 3a): [0] "R3T1"  [4] u16 nd, the triangles that draw
 *      [6] u16 ns, the shadow casters  [8] parity  [16] 192 B the sky's light
 *      a row  [256] 256 B CGRAM  [512] nd + ns triangles of 48 B, set up. A
 *      triangle may be see-through: a/16 of its pixels, or by an opacity
 *      plane (the clouds' fade); the pattern decides.
 *    R3V1 (.vtx, step 3b): the same header, [10] u16 haze_k, [12] u16 the
 *      focal length x 16; [512] nd + ns triangle() calls of 41 B: the bands
 *      they touch, flags, material, light, three camera-space vertices.
 *
 *    R3T2 (.tri, the colour families: r3d_ref -fam -skytab -noflowpat): as R3T1, then at [512] 2,624 B, the
 *      families' tables this frame (R3F_*), then the triangles. The band keeps the material, the light (6 bits),
 *      the triangle's kind and its fine bit, and the shadow marks; the encode resolves them to BG1's family and
 *      BG3's shade (r3b_encode_fam).
 *    R3F1 (.vtx, the families in camera space): R3V1's header, the tables at [512], then R3V1's calls. Its bands
 *      are 16 lines, twelve (the core's memory: the pixel's state is 15 bits, not 10): a call's bands 0-7 in its
 *      byte 0, 8-11 in byte 7's low half (its kind, for measuring, in the high half). R3F2: the same with its
 *      corners numbered (as R3V2: the vertices after the tables, then the calls).
 *    The families' record as the player takes it (r3b_pack_fam): 34,820 B: 4 bytes after V2's runs, at 24576
 *      (COLDATA's three writes and the brightness, from CGRAM's words 126 and 127), the rest moved up by them.
 *
 *  A band is 32 lines (six, in the order the SNES needs them: even frames
 *  rows 0-5, odd 1-5 then 0). Per band, on chip: Z (16 bits a pixel) and
 *  the colour: the material (4), the lit and shadowed light levels (2 + 2,
 *  each already dithered), the plain-ground bit (a forest crease darkens
 *  only that) and the shadow mark. Two passes over the scene: the triangles
 *  that draw (Z test, strictly nearer wins, so the first of a tie), then the
 *  casters (mark what lies at their depth). Then the band's 120 tiles are
 *  encoded; a pixel no triangle won is the sky, colour 15, the row's light.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef R3D_BACK_H
#define R3D_BACK_H
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define R3B_W      240
#define R3B_H      192
#define R3B_BAND   32
#define R3B_TRI    48
#define R3B_HDR    512
#define R3B_REC    34816u
#define R3B_AMB    4          /* moonlight: a shadowed pixel keeps this and 6/16 of the rest */
#define R3B_FREC   34820u
/* the families' tables a frame, laid out as the core indexes them (no multiply, one lookup each):
     R3F_COL    32: by variant (0 plain, 1 flat: -flatground's land) x 16 + material: BG1's colour for its dark
                shades (0-3) in the low half, for its bright ones (4-7) in the high
     R3F_WAT    2: the two waters' shade in half steps (materials 1, 2)
     R3F_FLAT   u16: the materials that take the flat variant
     R3F_FAR    u16: far snow: a pixel of a triangle with snow (12) whose 1/z is this or less takes the triangle's
                larger share, no dither (0: off)
     R3F_SKYOFF 120: the sky: a column's rows further down, by its distance from the middle
     R3F_SKYROW 320: the sky's level in 16ths by row (+ the column's offset)
     R3F_V4     2,048: the shade in 16ths (0-127) by variant x 1024 + material x 64 + light (0-48) */
#define R3F_LEN    2624
#define R3F_COL    0
#define R3F_WAT    32
#define R3F_FLAT   34
#define R3F_FAR    36
#define R3F_SKYOFF 112
#define R3F_SKYROW 256
#define R3F_V4     576
#define R3V_REC    41
#define R3V_ZNEAR  256
#define R3V_GUARD  (16384 * 16)

static const uint8_t R3B_BAYER[4][4] = { { 0, 8, 2, 10 }, { 12, 4, 14, 6 }, { 3, 11, 1, 9 }, { 15, 7, 13, 5 } };
static const uint8_t R3B_B2T[2][2] = { { 2, 10 }, { 14, 6 } };
static int r3b_break;     /* r3d_backcheck -break K: a planted fault, which the check must catch (0 none) */

static int32_t r3b_s(const uint8_t *p, int n) {          /* n bytes, signed */
    uint32_t v = 0;
    int i;
    for (i = 0; i < n; i++) v |= (uint32_t)p[i] << (8 * i);
    if (n < 4 && (v >> (8 * n - 1)) & 1) v |= ~0u << (8 * n);
    return (int32_t)v;
}

/* the level, 0-3, of light s (16ths) at a pixel: the 4 x 4 for water and the near ground (fine),
   else to the nearest half level, a half a checkerboard */
static int r3b_level(int s, int x, int y, int fourby) {
    int l;
    if (fourby) l = (s >> 4) + ((s & 15) > R3B_BAYER[y & 3][x & 3]);
    else { int q = (s + 4) >> 3; l = (q >> 1) + ((q & 1) && ((x + y) & 1)); }
    return l > 3 ? 3 : l;
}

/* a screen tile's bytes in a record: BG1 (32 B) and BG3 (16 B) */
static void r3b_at(int parity, int p, uint32_t *o1, uint32_t *o3) {
    int shared = parity ? p < 208 : p >= 512, k = parity ? p - 208 : p, s = parity ? p : p - 512;
    if (shared) { *o1 = 24576 + 32 * s; *o3 = 31232 + 16 * s; }
    else if (k < 256) { *o1 = 4096 + 32 * k; *o3 = 16 * k; }
    else { *o1 = 16384 + 32 * (k - 256); *o3 = 12288 + 16 * (k - 256); }
}

typedef struct {
    int px0, px1, py0, py1;
    int64_t x[3], y[3];
    int64_t iz0, a16, b16, mw0, ma16, mb16;
    int m, m2, f, s, a, pat, terr, shadow, fine, mwplane, aplane;
} r3b_tri;

static void r3b_get(const uint8_t *b, r3b_tri *t) {
    int k;
    t->px0 = b[0]; t->px1 = b[1]; t->py0 = b[2]; t->py1 = b[3];
    for (k = 0; k < 3; k++) { t->x[k] = r3b_s(b + 4 + 6 * k, 3); t->y[k] = r3b_s(b + 7 + 6 * k, 3); }
    t->iz0 = b[22] | b[23] << 8;
    t->a16 = r3b_s(b + 24, 4); t->b16 = r3b_s(b + 28, 4);
    t->mw0 = r3b_s(b + 32, 2); t->ma16 = r3b_s(b + 34, 4); t->mb16 = r3b_s(b + 38, 4);
    t->m = b[42] & 15; t->m2 = b[42] >> 4; t->f = b[43]; t->s = b[44]; t->a = b[45]; t->pat = b[46];
    t->terr = b[47] & 3; t->shadow = (b[47] >> 2) & 3; t->fine = (b[47] >> 4) & 1; t->mwplane = (b[47] >> 5) & 1;
    t->aplane = (b[47] >> 6) & 1;   /* (then the plane at 32-41 is the opacity's: never both) */
}

/* the inverse, a set-up triangle into the .tri's 48 B (the check compares the setup's with the model's) */
static void r3b_put(const r3b_tri *t, uint8_t *b) {
    int k, i;
    int64_t f[4];
    memset(b, 0, R3B_TRI);
    b[0] = (uint8_t)t->px0; b[1] = (uint8_t)t->px1; b[2] = (uint8_t)t->py0; b[3] = (uint8_t)t->py1;
    for (k = 0; k < 3; k++)
        for (i = 0; i < 3; i++) { b[4 + 6 * k + i] = (uint8_t)(t->x[k] >> (8 * i)); b[7 + 6 * k + i] = (uint8_t)(t->y[k] >> (8 * i)); }
    b[22] = (uint8_t)t->iz0; b[23] = (uint8_t)(t->iz0 >> 8);
    f[0] = t->a16; f[1] = t->b16; f[2] = t->ma16; f[3] = t->mb16;
    for (i = 0; i < 4; i++) {
        int o = i < 2 ? 24 + 4 * i : 34 + 4 * (i - 2);
        for (k = 0; k < 4; k++) b[o + k] = (uint8_t)(f[i] >> (8 * k));
    }
    b[32] = (uint8_t)t->mw0; b[33] = (uint8_t)(t->mw0 >> 8);
    b[42] = (uint8_t)(t->m | t->m2 << 4); b[43] = (uint8_t)t->f; b[44] = (uint8_t)t->s; b[45] = (uint8_t)t->a;
    b[46] = (uint8_t)t->pat;
    b[47] = (uint8_t)(t->terr | t->shadow << 2 | t->fine << 4 | t->mwplane << 5 | t->aplane << 6);
}

/* the pixel centre (x, y) inside: each edge's function >= 0, 0 only on a top or left edge */
static int r3b_inside(const r3b_tri *t, int64_t px, int64_t py) {
    int e;
    for (e = 0; e < 3; e++) {
        int a = e, b = e == 2 ? 0 : e + 1;
        int64_t dx = t->x[b] - t->x[a], dy = t->y[b] - t->y[a];
        int64_t E = dx * (py - t->y[a]) - dy * (px - t->x[a]);
        int tl = dy < 0 || (dy == 0 && dx > 0);
        if (E < 0 || (E == 0 && !tl)) return 0;
    }
    return 1;
}

static int64_t r3b_plane(int64_t v0, int64_t a16, int64_t b16, const r3b_tri *t, int64_t px, int64_t py) {
    return v0 + ((a16 * (px - t->x[0]) + b16 * (py - t->y[0])) >> 16);   /* (floor: an arithmetic shift) */
}

/* ---- a band ---- */
static uint16_t r3b_Z[R3B_BAND][R3B_W];
static uint8_t r3b_M[R3B_BAND][R3B_W], r3b_LL[R3B_BAND][R3B_W], r3b_LS[R3B_BAND][R3B_W];
static uint8_t r3b_T1[R3B_BAND][R3B_W], r3b_MK[R3B_BAND][R3B_W];
static int r3b_farclean;                                  /* (the families: far snow's 1/z, 0 off) */
static int r3b_bh = R3B_BAND;                              /* the band's lines: 32, or the families' camera-space scenes' 16 */
static uint8_t r3b_S[R3B_BAND][R3B_W], r3b_TW[R3B_BAND][R3B_W], r3b_FN[R3B_BAND][R3B_W];   /* (R3T2: the light, the kind, fine) */

static void r3b_clear(void) {
    memset(r3b_Z, 0, sizeof r3b_Z); memset(r3b_M, 0, sizeof r3b_M); memset(r3b_LL, 0, sizeof r3b_LL);
    memset(r3b_LS, 0, sizeof r3b_LS); memset(r3b_T1, 0, sizeof r3b_T1); memset(r3b_MK, 0, sizeof r3b_MK);
    memset(r3b_S, 0, sizeof r3b_S); memset(r3b_TW, 0, sizeof r3b_TW); memset(r3b_FN, 0, sizeof r3b_FN);
}

/* one set-up triangle into the band at y0: one that draws, or a caster */
static void r3b_draw(const r3b_tri *t, int caster, int y0) {
    int ya, yb, x, y;
    if (t->py1 < y0 || t->py0 > y0 + r3b_bh - 1) return;      /* not this band's */
    ya = t->py0 > y0 ? t->py0 : y0;
    yb = t->py1 < y0 + r3b_bh - 1 ? t->py1 : y0 + r3b_bh - 1;
    for (y = ya; y <= yb; y++)
        for (x = t->px0; x <= t->px1; x++) {
            int64_t px = (int64_t)x * 16 + 8, py = (int64_t)y * 16 + 8, iz;
            int r = y - y0;
            if (!caster) {
                int s, tr;
                if (!r3b_inside(t, px, py)) continue;
                if (t->a < 16 && t->a <= R3B_B2T[(x + (t->pat >> 2)) & 1][(y + 3 * t->pat + 1) & 1]) continue;
                if (t->aplane && r3b_plane(t->mw0, t->ma16, t->mb16, t, px, py)
                                 <= R3B_B2T[(x + (t->pat >> 2)) & 1][(y + 3 * t->pat + 1) & 1] * 256 + 128) continue;
                iz = r3b_plane(t->iz0, t->a16, t->b16, t, px, py);
                if (iz < 1) iz = 1;
                if (iz > 65535) iz = 65535;
                if (r3b_break == 1 ? iz < r3b_Z[r][x] : iz <= r3b_Z[r][x]) continue;
                r3b_Z[r][x] = (uint16_t)iz;
                {
                    int farsnow = (t->m == 12 || t->m2 == 12) && iz <= r3b_farclean;   /* far snow: the larger share, no dither */
                    if (t->mwplane) {
                        int64_t w = r3b_plane(t->mw0, t->ma16, t->mb16, t, px, py);
                        r3b_M[r][x] = (uint8_t)((farsnow ? w >= 2048 : w > R3B_B2T[x & 1][y & 1] * 256 + 128) ? t->m2 : t->m);
                    } else
                        r3b_M[r][x] = (uint8_t)((farsnow ? t->f >= 8 : t->f > R3B_B2T[x & 1][y & 1]) ? t->m2 : t->m);
                }
                tr = r3b_M[r][x] == 1 || r3b_M[r][x] == 2 || t->fine;   /* water and the near ground: the 4 x 4 */
                s = t->s;
                r3b_LL[r][x] = (uint8_t)r3b_level(s, x, y, tr);
                if (s > R3B_AMB) s = R3B_AMB + ((s - R3B_AMB) * 6 >> 4);
                r3b_LS[r][x] = (uint8_t)r3b_level(s, x, y, tr);
                r3b_T1[r][x] = t->terr == 1;
                r3b_S[r][x] = (uint8_t)t->s; r3b_TW[r][x] = (uint8_t)t->terr; r3b_FN[r][x] = (uint8_t)t->fine;
            } else {
                int64_t zp = r3b_Z[r][x];
                if (!zp || !r3b_inside(t, px, py)) continue;
                iz = r3b_plane(t->iz0, t->a16, t->b16, t, px, py);
                if (t->shadow == 2 && !r3b_T1[r][x] && r3b_break != 2) continue;
                if (zp <= iz + (iz >> (r3b_break == 4 ? 3 : 4)) + 2 && zp >= iz - (iz >> 3) - 2) r3b_MK[r][x] |= (uint8_t)t->shadow;   /* (1 a model's, 2 a crease) */
            }
        }
}

/* the band's 120 tiles into the record; sky: the scene's 192 rows of light */
static void r3b_encode(const uint8_t *sky, int parity, int band, uint8_t *rec) {
    int i, y0 = band * r3b_bh, nt = r3b_bh / 8 * 30;
    for (i = 0; i < nt; i++) {
        int p = band * nt + i, tx = (p % 30) * 8, ty = (p / 30) * 8, rr, c;
        uint32_t o1, o3;
        r3b_at(parity, p, &o1, &o3);
        for (rr = 0; rr < 8; rr++) {
            uint8_t b0 = 0, b1 = 0, b2 = 0, b3 = 0, c0 = 0, c1 = 0;
            int yy = ty + rr, r = yy - y0;
            for (c = 0; c < 8; c++) {
                int xx = tx + c, m = r3b_M[r][xx], l, bit = 0x80 >> c;
                if (m) l = r3b_MK[r][xx] ? r3b_LS[r][xx] : r3b_LL[r][xx];
                else { m = 15; l = r3b_level(sky[yy], xx + (r3b_break == 3), yy, 0); }   /* the sky */
                if (m & 1) b0 |= bit;
                if (m & 2) b1 |= bit;
                if (m & 4) b2 |= bit;
                if (m & 8) b3 |= bit;
                if (l & 1) c0 |= bit;
                if (l & 2) c1 |= bit;
            }
            rec[o1 + 2 * rr] = b0; rec[o1 + 2 * rr + 1] = b1;
            rec[o1 + 16 + 2 * rr] = b2; rec[o1 + 16 + 2 * rr + 1] = b3;
            rec[o3 + 2 * rr] = c0; rec[o3 + 2 * rr + 1] = c1;
        }
    }
}

/* the band's tiles, the colour families: each pixel resolved to BG1's colour (its family's, dark or bright) and
   BG3's shade (3 - its low two bits), by the frame's tables F */
static void r3b_encode_fam(const uint8_t *F, int parity, int band, uint8_t *rec) {
    int i, y0 = band * r3b_bh, nt = r3b_bh / 8 * 30, flat = F[R3F_FLAT] | F[R3F_FLAT + 1] << 8;
    for (i = 0; i < nt; i++) {
        int p = band * nt + i, tx = (p % 30) * 8, ty = (p / 30) * 8, rr, c;
        uint32_t o1, o3;
        r3b_at(parity, p, &o1, &o3);
        for (rr = 0; rr < 8; rr++) {
            uint8_t b0 = 0, b1 = 0, b2 = 0, b3 = 0, c0 = 0, c1 = 0;
            int yy = ty + rr, r = yy - y0;
            for (c = 0; c < 8; c++) {
                int xx = tx + c, m = r3b_M[r][xx], e1, e3, bit = 0x80 >> c, by = R3B_BAYER[yy & 3][(xx + (r3b_break == 3)) & 3];
                if (!m || m == 15) {                     /* the sky (and material 15, the sky's own colour: a cloud's see-through part is the sky's dither): its shade by the two tables, its level dithered 4 x 4 */
                    int u = F[R3F_SKYROW + yy + F[R3F_SKYOFF + (xx < 120 ? 119 - xx : xx - 120)]];
                    int k3 = (u >> 4) + ((u & 15) > by);
                    e1 = 0; e3 = k3 > 3 ? 3 : k3;
                } else {
                    int s = r3b_S[r][xx], var, col, v;
                    if (r3b_MK[r][xx] && s > R3B_AMB) s = R3B_AMB + ((s - R3B_AMB) * 6 >> 4);
                    if (s > 48) s = 48;
                    var = ((flat >> m) & 1) && (r3b_TW[r][xx] == 1 || r3b_TW[r][xx] == 3);
                    col = F[R3F_COL + var * 16 + m];
                    if (m == 1 || m == 2) {               /* water: its one shade, a model's shadow one down */
                        int h = F[R3F_WAT + m - 1];
                        v = (h >> 1) + ((h & 1) && ((xx + yy) & 1)) - (r3b_MK[r][xx] & 1);
                    } else {
                        int v4 = F[R3F_V4 + ((var * 16 + m) << 6) + s];
                        if (r3b_FN[r][xx]) v = (v4 + by) >> 4;
                        else { int h = (v4 + 4) >> 3; v = (h >> 1) + ((h & 1) && ((xx + yy) & 1)); }
                    }
                    if (v > 7) v = 7;
                    if (v < 0) v = 0;
                    e1 = v < 4 ? col & 15 : col >> 4; e3 = 3 - (v & 3);
                }
                if (e1 & 1) b0 |= bit;
                if (e1 & 2) b1 |= bit;
                if (e1 & 4) b2 |= bit;
                if (e1 & 8) b3 |= bit;
                if (e3 & 1) c0 |= bit;
                if (e3 & 2) c1 |= bit;
            }
            rec[o1 + 2 * rr] = b0; rec[o1 + 2 * rr + 1] = b1;
            rec[o1 + 16 + 2 * rr] = b2; rec[o1 + 16 + 2 * rr + 1] = b3;
            rec[o3 + 2 * rr] = c0; rec[o3 + 2 * rr + 1] = c1;
        }
    }
}

/* ---- step 3b: the setup, from camera space (the model's triangle(), project(), cut(), setup()) ---- */
static uint16_t r3v_rtab[512];                             /* 2^20 / m, m = 512..1023 (12 bits) */
static int64_t r3v_recip30(int64_t z) {                    /* ~2^30 / z, z > 0 */
    int k = 0;
    int64_t m = z, t;
    if (!r3v_rtab[0]) { int i; for (i = 0; i < 512; i++) r3v_rtab[i] = (uint16_t)((1u << 20) / (512u + (unsigned)i)); }
    while (m >= 1024) { m >>= 1; k++; }
    while (m < 512)   { m <<= 1; k--; }
    t = r3v_rtab[m - 512];
    return (10 - k) >= 0 ? (t << (10 - k)) : (t >> (k - 10));
}

typedef struct { int64_t cx, cy, cz, w, x, y, iz; } r3v_v;   /* camera space, then Q4 screen */
static long r3v_n_clip, r3v_n_clipw, r3v_n_guard, r3v_n_back;   /* what a check exercised: calls cut at the
                                                                   near plane (with a w changing), pieces
                                                                   off the guard band, facing away */

static void r3v_project(r3v_v *v, int64_t f16) {
    int64_t r = r3v_recip30(v->cz);
    v->x = 120 * 16 + ((v->cx * f16 * r) >> 30);
    v->y = 96 * 16 - ((v->cy * f16 * r) >> 30);
    r >>= 6;
    v->iz = r < 1 ? 1 : r > 65535 ? 65535 : r;
}

/* where the edge a (in front) -> b (behind) crosses z = ZNEAR */
static r3v_v r3v_cut(const r3v_v *a, const r3v_v *b, int64_t f16) {
    r3v_v p;
    int64_t t16 = ((a->cz - R3V_ZNEAR) * r3v_recip30(a->cz - b->cz)) >> 14;
    if (t16 > 65536) t16 = 65536;
    p.cx = a->cx + (((b->cx - a->cx) * t16) >> 16);
    p.cy = a->cy + (((b->cy - a->cy) * t16) >> 16);
    p.cz = R3V_ZNEAR;
    p.w = r3b_break == 6 ? a->w : a->w + (((b->w - a->w) * t16) >> 16);
    r3v_project(&p, f16);
    return p;
}

static int r3b_bitlen(int64_t n) {                         /* the bits of n's size (a negative's: of its complement) */
    int k = 0;
    if (n < 0) n = ~n;
    while (n) { k++; n >>= 1; }
    return k;
}
/* three projected vertices of call r (41 B) into t; 1 if it's kept (not facing away, a sliver or off) */
static int r3v_setup(const r3v_v *v0, const r3v_v *v1, const r3v_v *v2, const uint8_t *r, int haze_k, r3b_tri *t) {
    int64_t D, mnx, mxx, mny, mxy, na, nb, rD, haze;
    int s, mwp = (r[1] >> 5) & 1;
    D = (v1->x - v0->x) * (v2->y - v0->y) - (v2->x - v0->x) * (v1->y - v0->y);
    if (D < 16) { r3v_n_back++; return 0; }                     /* facing away, or a sliver */
    mnx = v0->x; if (v1->x < mnx) mnx = v1->x; if (v2->x < mnx) mnx = v2->x;
    mxx = v0->x; if (v1->x > mxx) mxx = v1->x; if (v2->x > mxx) mxx = v2->x;
    mny = v0->y; if (v1->y < mny) mny = v1->y; if (v2->y < mny) mny = v2->y;
    mxy = v0->y; if (v1->y > mxy) mxy = v1->y; if (v2->y > mxy) mxy = v2->y;
    if (mnx < -R3V_GUARD || mxx > R3V_GUARD || mny < -R3V_GUARD || mxy > R3V_GUARD) {   /* the guard band */
        r3v_n_guard++;
        if (r3b_break != 7) return 0;
    }
    t->px0 = (int)((mnx - 8 + 15) >> 4); t->px1 = (int)((mxx - 8) >> 4);   /* pixel centres inside */
    t->py0 = (int)((mny - 8 + 15) >> 4); t->py1 = (int)((mxy - 8) >> 4);
    if (t->px0 < 0) t->px0 = 0;
    if (t->py0 < 0) t->py0 = 0;
    if (t->px1 > R3B_W - 1) t->px1 = R3B_W - 1;
    if (t->py1 > R3B_H - 1) t->py1 = R3B_H - 1;
    if (t->px0 > t->px1 || t->py0 > t->py1) return 0;
    t->x[0] = v0->x; t->x[1] = v1->x; t->x[2] = v2->x;
    t->y[0] = v0->y; t->y[1] = v1->y; t->y[2] = v2->y;
    t->iz0 = v0->iz;
    na = (v1->iz - v0->iz) * (v2->y - v0->y) - (v2->iz - v0->iz) * (v1->y - v0->y);
    nb = (v2->iz - v0->iz) * (v1->x - v0->x) - (v1->iz - v0->iz) * (v2->x - v0->x);
    rD = r3v_recip30(D);
    t->a16 = (int32_t)((na * rD) >> 14);                         /* (the back end's planes are 32 bits) */
    t->b16 = (int32_t)((nb * rD) >> 14);
    t->mwplane = mwp;
    t->aplane = !mwp && (v0->w < 4096 || v1->w < 4096 || v2->w < 4096);
    t->mw0 = t->ma16 = t->mb16 = 0;
    if (t->mwplane || t->aplane) {                               /* the blend plane, or the opacity's */
        int64_t qa = (v1->w - v0->w) * (v2->y - v0->y) - (v2->w - v0->w) * (v1->y - v0->y);
        int64_t qb = (v2->w - v0->w) * (v1->x - v0->x) - (v1->w - v0->w) * (v2->x - v0->x);
        int64_t ma = (qa * rD) >> 14, mb = (qb * rD) >> 14;
        t->mw0 = (int16_t)v0->w;
        t->ma16 = (int32_t)ma; t->mb16 = (int32_t)mb;
        /* a sliver's blend plane that may be steeper than the 32-bit fields is no plane: the first corner's
           share, flat. By the factors' lengths (the core has those without the whole product): a numerator and
           1/D of 46 bits or more together */
        if (mwp && (r3b_bitlen(qa) + r3b_bitlen(rD) >= 46 || r3b_bitlen(qb) + r3b_bitlen(rD) >= 46)) {
            int64_t w = v0->w;
            t->mwplane = 0; t->mw0 = t->ma16 = t->mb16 = 0;
            t->f = w < 0 ? 0 : w > 15 * 256 ? 15 : (int)((w + 128) >> 8);
        }
    }
    haze = (r[1] >> 6) & 1 ? 0 : (((v0->cz + v1->cz + v2->cz) >> (r3b_break == 5 ? 9 : 8)) * haze_k) >> 8;
    s = r[4] + (int)haze;
    t->s = s > 48 ? 48 : s;
    t->m = r[2] & 15; t->m2 = r[2] >> 4; if (mwp == t->mwplane) t->f = r[3];
    t->a = r[5]; t->pat = r[6];
    t->terr = r[1] & 3; t->shadow = (r[1] >> 2) & 3; t->fine = (r[1] >> 4) & 1;
    return 1;
}

/* call r into its set-up pieces (0-2), in the model's order: all three in front, set up; all behind,
   none; across the near plane, the 3 or 4 corners in front in order, one or two triangles */
static int r3v_tris(const uint8_t *r, int haze_k, int f16, r3b_tri out[2]) {
    r3v_v v[3], p[4];
    int i, n = 0, in = 0, k = 0;
    for (i = 0; i < 3; i++) {
        v[i].cx = r3b_s(r + 8 + 11 * i, 3); v[i].cy = r3b_s(r + 11 + 11 * i, 3); v[i].cz = r3b_s(r + 14 + 11 * i, 3);
        v[i].w = r3b_s(r + 17 + 11 * i, 2);
        in += v[i].cz >= R3V_ZNEAR;
    }
    if (in == 0) return 0;
    if (in == 3) {
        for (i = 0; i < 3; i++) { p[i] = v[i]; r3v_project(&p[i], f16); }
        return r3v_setup(&p[0], &p[1], &p[2], r, haze_k, &out[0]);
    }
    r3v_n_clip++;
    if (v[0].w != v[1].w || v[1].w != v[2].w) r3v_n_clipw++;
    for (i = 0; i < 3; i++) {
        const r3v_v *u = &v[i], *w = &v[i == 2 ? 0 : i + 1];
        int ui = u->cz >= R3V_ZNEAR, wi = w->cz >= R3V_ZNEAR;
        if (ui) { p[n] = *u; r3v_project(&p[n], f16); n++; }
        if (ui && !wi) p[n++] = r3v_cut(u, w, f16);
        if (!ui && wi) p[n++] = r3v_cut(w, u, f16);
    }
    k += r3v_setup(&p[0], &p[1], &p[2], r, haze_k, &out[k]);
    if (n == 4) k += r3v_setup(&p[0], &p[2], &p[3], r, haze_k, &out[k]);
    return k;
}

/* ---- R3V2 (.vt2): the same calls with their corners numbered, for the core's cache of projected
   corners. The header as R3V1's, [14] u16 nv; [512] nv vertices of 9 B (cx, cy, cz s24, camera
   space); then the calls, 20 B each: 0-7 as R3V1's (band byte, flags, m | m2 << 4, f, s, a, pat, the
   kind), 8-13 three u16 vertex numbers, 14-19 three s16 w (a corner's w is the call's: shared corners
   blend differently). Made from an R3V1 by r3v_to_v2 (corners at the same position are one vertex,
   numbered in the order the calls first use them) ---- */
#define R3V2_REC   20
#define R3V2_VTX   9
static uint32_t r3v2_nv(const uint8_t *sc) { return (uint32_t)(sc[14] | sc[15] << 8); }
static uint32_t r3v_base(const uint8_t *sc) { return R3B_HDR + (sc[2] == 'F' ? R3F_LEN : 0); }   /* (R3F1, R3F2: past the tables) */
static const uint8_t *r3v2_call(const uint8_t *sc, uint32_t i) { return sc + r3v_base(sc) + R3V2_VTX * r3v2_nv(sc) + R3V2_REC * i; }
/* a call's band bit: R3V's byte 0 (six bands of 32 lines), the families' bytes 0 and 7 (twelve of 16) */
static int r3v_inband(const uint8_t *sc, const uint8_t *r, int band) {
    return sc[2] == 'F' ? ((r[0] | (r[7] & 15) << 8) >> band) & 1 : (r[0] >> band) & 1;
}
static void r3v_setband(const uint8_t *sc, uint8_t *r, int py0, int py1) {   /* the bands rows py0..py1 touch, ORed in */
    int y;
    if (sc[2] == 'F') for (y = py0 >> 4; y <= py1 >> 4; y++) { if (y < 8) r[0] |= (uint8_t)(1 << y); else r[7] |= (uint8_t)(1 << (y - 8)); }
    else for (y = py0 >> 5; y <= py1 >> 5; y++) r[0] |= (uint8_t)(1 << y);
}
/* a record (the .prec's layout, 34,816 B) as the families' player takes it (R3B_FREC) */
static void r3b_pack_fam(const uint8_t *prec, uint8_t *out) {
    uint32_t v = prec[34560 + 252] | (uint32_t)prec[34560 + 253] << 8;
    memcpy(out, prec, 24576);
    out[24576] = (uint8_t)(0x20 | (v & 31)); out[24577] = (uint8_t)(0x40 | ((v >> 5) & 31));
    out[24578] = (uint8_t)(0x80 | ((v >> 10) & 31)); out[24579] = (uint8_t)(prec[34560 + 254] & 15);
    memcpy(out + 24580, prec + 24576, R3B_REC - 24576);
}
/* a call as its R3V1 record (the spec renders that) */
static void r3v2_expand(const uint8_t *sc, const uint8_t *c, uint8_t *r) {
    int k;
    memcpy(r, c, 8);
    for (k = 0; k < 3; k++) {
        uint32_t ix = (uint32_t)(c[8 + 2 * k] | c[9 + 2 * k] << 8);
        memcpy(r + 8 + 11 * k, sc + r3v_base(sc) + R3V2_VTX * ix, 9);
        r[17 + 11 * k] = c[14 + 2 * k]; r[18 + 11 * k] = c[15 + 2 * k];
    }
}
/* R3V1 (len bytes) into a new R3V2 (*out, malloc'd; its length); 0, or -1 (not R3V1, or past 65,535
   vertices) */
static int r3v_to_v2(const uint8_t *sc, uint32_t len, uint8_t **out, uint32_t *olen) {
    uint32_t n, i, cap = 1u << 17, nv = 0, *slot, hb;
    uint8_t *vt, *o;
    if (len < R3B_HDR || (memcmp(sc, "R3V1", 4) && memcmp(sc, "R3F1", 4))) return -1;
    hb = r3v_base(sc);
    n = (uint32_t)((sc[4] | sc[5] << 8) + (sc[6] | sc[7] << 8));
    if (len < hb + n * R3V_REC) return -1;
    slot = (uint32_t *)malloc(sizeof(uint32_t) * cap);
    vt = (uint8_t *)malloc((size_t)R3V2_VTX * 3 * n + 1);
    o = (uint8_t *)malloc(hb + (size_t)R3V2_VTX * 3 * n + (size_t)R3V2_REC * n);
    memset(slot, 0xFF, sizeof(uint32_t) * cap);
    memcpy(o, sc, hb);
    o[3] = '2';
    for (i = 0; i < n; i++) {
        const uint8_t *r = sc + hb + i * R3V_REC;
        uint8_t *c = o + hb + R3V2_REC * i;   /* (moved past the vertices at the end) */
        int k;
        memcpy(c, r, 8);
        for (k = 0; k < 3; k++) {
            const uint8_t *p = r + 8 + 11 * k;
            uint32_t h = 2166136261u, j, ix;
            for (j = 0; j < 9; j++) h = (h ^ p[j]) * 16777619u;
            for (j = h & (cap - 1); ; j = (j + 1) & (cap - 1)) {
                if (slot[j] == 0xFFFFFFFFu) {
                    if (nv == 65535) { free(slot); free(vt); free(o); return -1; }
                    slot[j] = nv; memcpy(vt + R3V2_VTX * nv, p, 9); ix = nv++;
                    break;
                }
                if (!memcmp(vt + R3V2_VTX * slot[j], p, 9)) { ix = slot[j]; break; }
            }
            c[8 + 2 * k] = (uint8_t)ix; c[9 + 2 * k] = (uint8_t)(ix >> 8);
            c[14 + 2 * k] = r[17 + 11 * k]; c[15 + 2 * k] = r[18 + 11 * k];
        }
    }
    memmove(o + hb + R3V2_VTX * nv, o + hb, (size_t)R3V2_REC * n);
    memcpy(o + hb, vt, (size_t)R3V2_VTX * nv);
    o[14] = (uint8_t)nv; o[15] = (uint8_t)(nv >> 8);
    *out = o; *olen = hb + R3V2_VTX * nv + R3V2_REC * n;
    free(slot); free(vt);
    return 0;
}

/* ---- a scaled stamp (a far pine: r3d_ref -treescale; fpga/hx422_3d/ref/r3d_ref.c, pine_scaled, has the record
   and the rule): a record of a call's size with bit 7 of its flags, in the calls' order. Set up (r3v_stamp, the
   engine's part: no division, the reciprocal unit and the master's constants) and drawn into the band
   (r3b_stamp_draw, the raster's): a rectangle of the master's texels, one depth, strictly nearer wins as a
   triangle's pixel does; a texel is a crown's face (its light the record's, by the quarter turn) or clear, and
   under the crown's lower half its trunk's columns ---- */
#include "r3d_masters.h"
typedef struct { int m, q, px0, py0, dw, dh, iz, tx0, tx1, ty1, xa, xb, ya, yb; int64_t su, sv; int l[5]; } r3b_stamp;   /* (xa..yb: its box on the screen) */
static int r3v_stamp(const uint8_t *r, int haze_k, int f16, r3b_stamp *s) {   /* 0: nothing to draw */
    r3v_v p[3];
    int k, m = r[2], ht8 = r[4] | r[5] << 8, w8 = r[6] | r[40] << 8, hz;
    int64_t ccz, rr, ppc, dh, dw;
    for (k = 0; k < 3; k++) { p[k].cx = r3b_s(r + 8 + 11 * k, 3); p[k].cy = r3b_s(r + 11 + 11 * k, 3); p[k].cz = r3b_s(r + 14 + 11 * k, 3); }
    if (m >= R3M_N) return 0;
    ccz = p[1].cz;                                        /* (the second point: the crown's depth alone) */
    rr = r3v_recip30(ccz);
    ppc = (256 * (int64_t)f16 * rr) >> 30;
    dh = ((int64_t)R3M_KH[m] * ht8 * ppc + (1 << 23)) >> 24;
    dw = ((int64_t)R3M_KW[m] * w8 * ppc + (1 << 23)) >> 24;
    if (dh < 1 || dw < 1) return 0;
    if (dh > 255) dh = 255;
    if (dw > 255) dw = 255;
    r3v_project(&p[0], f16);
    s->m = m; s->q = r[3] & 3; s->dh = (int)dh; s->dw = (int)dw;
    s->px0 = (int)(p[0].x >> 4) - (int)((dw * R3M_ACQ[m] + 32768) >> 16);
    s->py0 = (int)((p[0].y + 8) >> 4) - (int)((dh * R3M_TRQ[m]) >> 16) - (r3b_break == 8);
    s->su = (R3M_W[m] * r3v_recip30(dw)) >> 14; s->sv = (R3M_ROWS[m] * r3v_recip30(dh)) >> 14;
    rr >>= 6;
    s->iz = (int)(rr < 1 ? 1 : rr > 65535 ? 65535 : rr);
    hz = (int)(((((int64_t)(3 * ccz)) >> 8) * haze_k) >> 8);
    s->l[0] = r[17]; s->l[1] = r[18]; s->l[2] = r[28]; s->l[3] = r[29]; s->l[4] = r[39];
    for (k = 0; k < 5; k++) { s->l[k] += hz; if (s->l[k] > 48) s->l[k] = 48; }
    s->tx0 = 1; s->tx1 = 0; s->ty1 = 0;
    if ((r[3] & 4) && dh >= 5 && p[2].cz >= R3V_ZNEAR) {
        int64_t hw = (48 * (int64_t)f16 * r3v_recip30(p[2].cz)) >> 30;
        r3v_project(&p[2], f16);
        s->tx0 = (int)((p[2].x - hw + 8) >> 4); s->tx1 = (int)((p[2].x + hw - 8) >> 4);
        if (s->tx1 < s->tx0) s->tx0 = s->tx1 = (int)(p[2].x >> 4);
        s->ty1 = (int)((p[2].y - 8) >> 4);
    }
    s->xa = s->px0 > 0 ? s->px0 : 0; s->xb = s->px0 + s->dw - 1 < R3B_W - 1 ? s->px0 + s->dw - 1 : R3B_W - 1;
    s->yb = s->py0 + s->dh - 1;
    if (s->tx1 >= s->tx0 && s->ty1 > s->yb) s->yb = s->ty1;
    if (s->yb > R3B_H - 1) s->yb = R3B_H - 1;
    s->ya = s->py0 > 0 ? s->py0 : 0;
    return s->xb >= s->xa && s->yb >= s->ya;
}
static void r3b_stamp_draw(const r3b_stamp *s, int y0) {
    int ya = s->ya > y0 ? s->ya : y0, yb = s->yb < y0 + r3b_bh - 1 ? s->yb : y0 + r3b_bh - 1;
    int xa = s->xa, xb = s->xb, x, y;
    const uint8_t *px = R3M_PX + R3M_OFF[s->m];
    for (y = ya; y <= yb; y++)
        for (x = xa; x <= xb; x++) {
            int r = y - y0, p = 0, lt, sh;
            if (y - s->py0 < s->dh) {
                int tu = (int)(((x - s->px0) * s->su) >> 16), tv = (int)(((y - s->py0) * s->sv) >> 16);
                if (tu > R3M_W[s->m] - 1) tu = R3M_W[s->m] - 1;
                if (tv > R3M_ROWS[s->m] - 1) tv = R3M_ROWS[s->m] - 1;
                p = px[tv * R3M_W[s->m] + tu];
            }
            if (!p && x >= s->tx0 && x <= s->tx1 && y <= s->ty1 && y >= s->py0 + s->dh / 2) p = 5;   /* the trunk, where the crown's clear */
            if (!p) continue;
            if (r3b_break == 1 ? s->iz < r3b_Z[r][x] : s->iz <= r3b_Z[r][x]) continue;
            r3b_Z[r][x] = (uint16_t)s->iz;
            lt = p == 5 ? s->l[4] : s->l[(p - 1 + s->q) & 3];
            r3b_M[r][x] = (uint8_t)(p == 5 ? 9 : 7);
            r3b_LL[r][x] = (uint8_t)r3b_level(lt, x, y, 0);
            sh = lt > R3B_AMB ? R3B_AMB + ((lt - R3B_AMB) * 6 >> 4) : lt;
            r3b_LS[r][x] = (uint8_t)r3b_level(sh, x, y, 0);
            r3b_T1[r][x] = 0;
            r3b_S[r][x] = (uint8_t)lt; r3b_TW[r][x] = 2; r3b_FN[r][x] = 0;
        }
}

/* the scene (len bytes) into rec (R3B_REC) in parity par's layout (-1: the scene's own; the core
   draws a static scene in the layout of the frame it's on); 0, or -1 if it isn't a scene. An R3V1 or
   R3V2 scene's band bytes skip the calls outside a band unless nomask (the picture must be the same) */
static int r3b_render_x(const uint8_t *sc, uint32_t len, uint8_t *rec, int par, int nomask) {
    int nd, ns, parity, j, band, i, v, fam = 0, nb;
    uint32_t hdr = R3B_HDR;
    if (len < R3B_HDR) return -1;
    if (!memcmp(sc, "R3T1", 4)) v = 0;
    else if (!memcmp(sc, "R3T2", 4)) { v = 0; fam = 1; }
    else if (!memcmp(sc, "R3V1", 4)) v = 1;
    else if (!memcmp(sc, "R3V2", 4)) v = 2;
    else if (!memcmp(sc, "R3F1", 4)) { v = 1; fam = 1; }
    else if (!memcmp(sc, "R3F2", 4)) { v = 2; fam = 1; }
    else return -1;
    if (fam) hdr = R3B_HDR + R3F_LEN;
    nd = sc[4] | sc[5] << 8; ns = sc[6] | sc[7] << 8; parity = par < 0 ? sc[8] & 1 : par & 1;
    r3b_farclean = fam && len >= hdr ? sc[R3B_HDR + R3F_FAR] | sc[R3B_HDR + R3F_FAR + 1] << 8 : 0;
    if (len < hdr + (uint32_t)(nd + ns) * (v == 2 ? R3V2_REC : v ? R3V_REC : R3B_TRI)
              + (v == 2 ? R3V2_VTX * r3v2_nv(sc) : 0)) return -1;
    r3b_bh = fam && v ? 16 : R3B_BAND; nb = R3B_H / r3b_bh;
    for (j = 0; j < nb; j++) {
        band = parity ? (j + nb / 6) % nb : j;
        r3b_clear();
        for (i = 0; i < nd + ns; i++) {
            if (!v) {
                r3b_tri t;
                r3b_get(sc + hdr + (uint32_t)i * R3B_TRI, &t);
                r3b_draw(&t, i >= nd, band * r3b_bh);
            } else {
                const uint8_t *r = sc + hdr + (uint32_t)i * R3V_REC;
                uint8_t ex[R3V_REC];
                r3b_tri t[2];
                int k, n;
                if (v == 2) { r3v2_expand(sc, r3v2_call(sc, (uint32_t)i), ex); r = ex; }
                if (!nomask && !r3v_inband(sc, r, band)) continue;
                if (r[1] & 0x80) {                       /* a scaled stamp's record */
                    r3b_stamp s;
                    if (i < nd && r3v_stamp(r, sc[10] | sc[11] << 8, sc[12] | sc[13] << 8, &s)) r3b_stamp_draw(&s, band * r3b_bh);
                    continue;
                }
                n = r3v_tris(r, sc[10] | sc[11] << 8, sc[12] | sc[13] << 8, t);
                for (k = 0; k < n; k++) r3b_draw(&t[k], i >= nd, band * r3b_bh);
            }
        }
        if (fam) r3b_encode_fam(sc + R3B_HDR, parity, band, rec);
        else r3b_encode(sc + 16, parity, band, rec);
    }
    memcpy(rec + 34560, sc + 256, 256);
    return 0;
}
static int r3b_render(const uint8_t *sc, uint32_t len, uint8_t *rec, int par) { return r3b_render_x(sc, len, rec, par, 0); }

#endif
