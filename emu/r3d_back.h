/* ============================================================
 *  r3d_back.h -- the 3D core's back end, step 3a (docs/3d-core.md): a frame
 *  of set-up triangles (a scene, as r3d_ref -tridump writes it) rastered,
 *  depth-tested, shaded, dithered and encoded into a record in the 192hq
 *  player's layout, band by band, as hx_3d_rast.v does it. The
 *  specification for the RTL (its bench checks the second bus against
 *  this) and the PC emulator's back end. r3d_backcheck (fpga/hx422_3d/ref)
 *  checks it against the model's own records.
 *
 *  The scene (little-endian; the model's tridump has the details):
 *    [0] "R3T1"  [4] u16 nd, the triangles that draw  [6] u16 ns, the shadow
 *    casters  [8] parity  [16] 192 B the sky's light a row  [256] 256 B CGRAM
 *    [512] nd + ns triangles of 48 B. A triangle may be see-through: a/16 of
 *    its pixels, or by an opacity plane (the clouds' fade); the pattern decides.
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
#include <string.h>

#define R3B_W      240
#define R3B_H      192
#define R3B_BAND   32
#define R3B_TRI    48
#define R3B_HDR    512
#define R3B_REC    34816u
#define R3B_AMB    4          /* moonlight: a shadowed pixel keeps this and 6/16 of the rest */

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

/* the scene (len bytes) into rec (R3B_REC) in parity par's layout (-1: the scene's own; the core
   draws a static scene in the layout of the frame it's on); 0, or -1 if it isn't a scene */
static int r3b_render(const uint8_t *sc, uint32_t len, uint8_t *rec, int par) {
    static uint16_t Z[R3B_BAND][R3B_W];
    static uint8_t M[R3B_BAND][R3B_W], LL[R3B_BAND][R3B_W], LS[R3B_BAND][R3B_W], T1[R3B_BAND][R3B_W], MK[R3B_BAND][R3B_W];
    int nd, ns, parity, j, band, i, x, y;
    if (len < R3B_HDR || memcmp(sc, "R3T1", 4)) return -1;
    nd = sc[4] | sc[5] << 8; ns = sc[6] | sc[7] << 8; parity = par < 0 ? sc[8] & 1 : par & 1;
    if (len < R3B_HDR + (uint32_t)(nd + ns) * R3B_TRI) return -1;
    for (j = 0; j < 6; j++) {
        int y0, tr;
        band = parity ? (j + 1) % 6 : j;
        y0 = band * R3B_BAND;
        memset(Z, 0, sizeof Z); memset(M, 0, sizeof M); memset(LL, 0, sizeof LL);
        memset(LS, 0, sizeof LS); memset(T1, 0, sizeof T1); memset(MK, 0, sizeof MK);
        for (i = 0; i < nd + ns; i++) {
            r3b_tri t;
            int ya, yb;
            r3b_get(sc + R3B_HDR + (uint32_t)i * R3B_TRI, &t);
            if (t.py1 < y0 || t.py0 > y0 + R3B_BAND - 1) continue;   /* not this band's */
            ya = t.py0 > y0 ? t.py0 : y0;
            yb = t.py1 < y0 + R3B_BAND - 1 ? t.py1 : y0 + R3B_BAND - 1;
            for (y = ya; y <= yb; y++)
                for (x = t.px0; x <= t.px1; x++) {
                    int64_t px = (int64_t)x * 16 + 8, py = (int64_t)y * 16 + 8, iz;
                    int r = y - y0;
                    if (i < nd) {                                    /* a triangle that draws */
                        int s;
                        if (!r3b_inside(&t, px, py)) continue;
                        if (t.a < 16 && t.a <= R3B_B2T[(x + (t.pat >> 2)) & 1][(y + 3 * t.pat + 1) & 1]) continue;
                        if (t.aplane && r3b_plane(t.mw0, t.ma16, t.mb16, &t, px, py)
                                        <= R3B_B2T[(x + (t.pat >> 2)) & 1][(y + 3 * t.pat + 1) & 1] * 256 + 128) continue;
                        iz = r3b_plane(t.iz0, t.a16, t.b16, &t, px, py);
                        if (iz < 1) iz = 1;
                        if (iz > 65535) iz = 65535;
                        if (r3b_break == 1 ? iz < Z[r][x] : iz <= Z[r][x]) continue;
                        Z[r][x] = (uint16_t)iz;
                        if (t.mwplane) {
                            int64_t w = r3b_plane(t.mw0, t.ma16, t.mb16, &t, px, py);
                            M[r][x] = (uint8_t)(w > R3B_B2T[x & 1][y & 1] * 256 + 128 ? t.m2 : t.m);
                        } else
                            M[r][x] = (uint8_t)(t.f > R3B_B2T[x & 1][y & 1] ? t.m2 : t.m);
                        tr = M[r][x] == 1 || M[r][x] == 2 || t.fine;   /* water and the near ground: the 4 x 4 */
                        s = t.s;
                        LL[r][x] = (uint8_t)r3b_level(s, x, y, tr);
                        if (s > R3B_AMB) s = R3B_AMB + ((s - R3B_AMB) * 6 >> 4);
                        LS[r][x] = (uint8_t)r3b_level(s, x, y, tr);
                        T1[r][x] = t.terr == 1;
                    } else {                                         /* a caster */
                        int64_t zp = Z[r][x];
                        if (!zp || !r3b_inside(&t, px, py)) continue;
                        iz = r3b_plane(t.iz0, t.a16, t.b16, &t, px, py);
                        if (t.shadow == 2 && !T1[r][x] && r3b_break != 2) continue;
                        if (zp <= iz + (iz >> (r3b_break == 4 ? 3 : 4)) + 2 && zp >= iz - (iz >> 3) - 2) MK[r][x] = 1;
                    }
                }
        }
        /* the band's tiles */
        for (i = 0; i < 4 * 30; i++) {
            int p = band * 120 + i, tx = (p % 30) * 8, ty = (p / 30) * 8, rr, c;
            uint32_t o1, o3;
            r3b_at(parity, p, &o1, &o3);
            for (rr = 0; rr < 8; rr++) {
                uint8_t b0 = 0, b1 = 0, b2 = 0, b3 = 0, c0 = 0, c1 = 0;
                int yy = ty + rr, r = yy - y0;
                for (c = 0; c < 8; c++) {
                    int xx = tx + c, m = M[r][xx], l, bit = 0x80 >> c;
                    if (m) l = MK[r][xx] ? LS[r][xx] : LL[r][xx];
                    else { m = 15; l = r3b_level(sc[16 + yy], xx + (r3b_break == 3), yy, 0); }   /* the sky */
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
    memcpy(rec + 34560, sc + 256, 256);
    return 0;
}

#endif
