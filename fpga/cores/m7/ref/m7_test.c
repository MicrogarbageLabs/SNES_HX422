/* ============================================================
 *  m7_test.c -- self-test of the mode 7 unit's golden model.
 *
 *  Everything is checked against floating-point geometry written out
 *  again here, never against the model's own intermediate values:
 *    - the CORDIC table, sine and cosine at every angle, atan2 and the
 *      magnitude, rotation;
 *    - the line table: the PPU's mode 7 formula (bsnes's, with its 10-bit
 *      clip and quarter-texel truncation) run on the unit's A-D and frame
 *      registers must land on the ideal floor point; sky exactly where the
 *      geometry says, the first floor line, the HDMA bytes;
 *    - PICK lands where the PPU draws; PROJECT of a picked floor point
 *      comes back to its pixel; POINT_AT puts the target at the centre.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "m7_ref.h"

#define PI 3.14159265358979323846

static unsigned checks, fails;
#define CHECK(c, ...) do { ++checks; if (!(c)) { if (fails++ < 25) { printf("FAIL: "); printf(__VA_ARGS__); printf("\n"); } } } while (0)

static uint32_t rs = 12345;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5; return rs; }
static int rr(int lo, int hi) { return lo + (int)(rnd() % (uint32_t)(hi - lo + 1)); }

static double ang(uint16_t a) { return a * 2.0 * PI / 65536.0; }

/* ---- CORDIC --------------------------------------------------------------------- */

static void test_cordic(void) {
    for (unsigned i = 0; i < M7_CORDIC_STEPS; ++i) {
        const long w = lround(atan(ldexp(1.0, -(int)i)) * 1048576.0 / (2.0 * PI));
        CHECK(m7_atan[i] == w, "atan[%u] = %lu, want %ld", i, (unsigned long)m7_atan[i], w);
    }
    int worst = 0;
    for (unsigned a = 0; a < 65536; ++a) {
        int16_t s, c;
        m7_sincos((uint16_t)a, &s, &c);
        const int es = abs(s - (int)lround(sin(ang((uint16_t)a)) * M7_ONE));
        const int ec = abs(c - (int)lround(cos(ang((uint16_t)a)) * M7_ONE));
        if (es > worst) worst = es;
        if (ec > worst) worst = ec;
    }
    CHECK(worst <= 1, "sincos off by %d", worst);
    printf("sincos: every angle within %d of round(2^14 sin, cos)\n", worst);

    double wa = 0, wm = 0;
    for (unsigned k = 0; k < 200000; ++k) {
        const int sh = rr(0, 16);
        const int32_t x = (int32_t)(rnd() % (2u << sh)) - (1 << sh), y = (int32_t)(rnd() % (2u << sh)) - (1 << sh);
        uint32_t m;
        const uint16_t a = m7_atan2(y, x, &m);
        const double r = sqrt((double)x * x + (double)y * y);
        if (r == 0) { CHECK(a == 0 && m == 0, "atan2(0, 0)"); continue; }
        double da = (double)a - atan2((double)y, (double)x) * 65536.0 / (2.0 * PI);
        da = fmod(da + 65536.0 * 1.5, 65536.0) - 32768.0;
        const double tol_a = 1.0;
        CHECK(fabs(da) <= tol_a, "atan2(%d, %d) = %u, off %.1f", y, x, a, da);
        CHECK(fabs(m - r) <= 1.0 + r / 30000.0, "|%d, %d| = %u, want %.1f", x, y, m, r);
        if (r >= 256 && fabs(da) > wa) wa = fabs(da);
        if (fabs(m - r) / r > wm && r >= 256) wm = fabs(m - r) / r;
    }
    printf("atan2: within %.1f / 65536 turn, magnitude within %.5f%% (vectors >= 256)\n", wa, 100 * wm);

    for (unsigned k = 0; k < 20000; ++k) {
        const int16_t x = (int16_t)rr(-20000, 20000), y = (int16_t)rr(-20000, 20000);
        const uint16_t a = (uint16_t)rnd();
        int16_t xo, yo;
        m7_rotate(x, y, a, &xo, &yo);
        const double ex = x * cos(ang(a)) - y * sin(ang(a)), ey = x * sin(ang(a)) + y * cos(ang(a));
        CHECK(fabs(xo - ex) <= 2.0 + fabs(ex) / 2000.0 && fabs(yo - ey) <= 2.0 + fabs(ey) / 2000.0,
              "rotate(%d, %d, %u) = (%d, %d), want (%.1f, %.1f)", x, y, a, xo, yo, ex, ey);
    }
}

/* ---- the floor, by geometry ------------------------------------------------------------ */

/* the ideal floor point under pixel (sx, L), in texels; 0 if the ray misses */
static int ideal(const M7Cam *c, double sx, double L, double *X, double *Y, double *F, double *s) {
    const double th = ang(c->yaw), ph = ang(c->pitch);
    const double u = sx - 128, v = L - c->cy, z = c->z / 16.0;
    const double den = v * cos(ph) + c->focal * sin(ph);
    if (z <= 0 || den <= 0) return 0;
    *s = z / den;
    *F = (c->focal * cos(ph) - v * sin(ph)) * *s;
    *X = c->x / 16.0 + *F * sin(th) + u * *s * cos(th);
    *Y = c->y / 16.0 - *F * cos(th) + u * *s * sin(th);
    return 1;
}

/* where a floor point (texels) shows on the ideal screen */
static void screen_of(const M7Cam *c, double X, double Y, double *sx, double *sy) {
    const double th = ang(c->yaw), ph = ang(c->pitch);
    const double dx = X - c->x / 16.0, dy = Y - c->y / 16.0, dz = -c->z / 16.0;
    const double rt = dx * cos(th) + dy * sin(th), fw = dx * sin(th) - dy * cos(th);
    const double zc = fw * cos(ph) - dz * sin(ph), yd = -fw * sin(ph) - dz * cos(ph);
    *sx = 128 + c->focal * rt / zc;
    *sy = c->cy + c->focal * yd / zc;
}

/* the PPU: bsnes's mode 7 (a quarter-texel truncation on the origin terms) */
static int clip10(int n) { return (n & 0x2000) ? (n | ~1023) : (n & 1023); }
static void ppu(const M7Table *t, unsigned L, int sx, int trunc, double *X, double *Y) {
    const int a = t->a[L], b = t->b[L], c = t->c[L], d = t->d[L];
    const int hc = t->m7x, vc = t->m7y, y = M7_YB + (int)L;
    const int m = trunc ? ~63 : ~0;
    const int ox = (a * clip10(t->hofs - hc) & m) + (b * clip10(t->vofs - vc) & m) + (b * y & m) + hc * 256;
    const int oy = (c * clip10(t->hofs - hc) & m) + (d * clip10(t->vofs - vc) & m) + (d * y & m) + vc * 256;
    *X = (ox + a * sx) / 256.0;
    *Y = (oy + c * sx) / 256.0;
}

static M7Cam random_cam(void) {
    M7Cam c;
    c.x = (int16_t)rr(-16000, 16000);
    c.y = (int16_t)rr(-16000, 16000);
    c.z = (int16_t)(rnd() % 4 == 0 ? rr(16, 400) : rr(16, 4000));     /* 1-250 texels up */
    c.yaw = (uint16_t)rnd();
    c.pitch = (uint16_t)(rnd() % 3 == 0 ? rr(0, 16000) : rr(-2000, 6000));
    c.focal = (uint16_t)rr(128, 600);
    c.cy = (uint8_t)rr(60, 160);
    c.far = (uint16_t)rr(200, 3000);
    return c;
}

static double worst_own = 0, worst_ppu = 0, worst_px = 0, worst_far_px = 0;
static unsigned floor_lines = 0;

static void check_table(const M7Cam *c, const char *tag) {
    static M7Table t;
    m7_table(c, &t);
    unsigned first = M7_LINES;
    CHECK(t.m7x == (c->x >> 4) && t.m7y == (c->y >> 4) && t.hofs == t.m7x - 128 && t.vofs == t.m7y - 256,
          "%s: frame registers", tag);
    for (unsigned L = 0; L < M7_LINES; ++L) {
        double X, Y, F, s;
        const int hit = ideal(c, 128, L, &X, &Y, &F, &s);
        /* sky where the geometry says; a line within a hair of an edge may go either way */
        const int geo_floor = hit && s < 128.0 && F <= c->far;
        /* grazing rows carry the trig's error in F (a few percent at the worst) */
        const int edge = hit && (fabs(s - 128.0) < 0.05 * 128 || fabs(F - c->far) < 0.05 * c->far + 1);
        if (!edge) CHECK(t.sky[L] == !geo_floor, "%s: line %u sky %u, geometry %s (s %.3f F %.1f)", tag, L,
                         t.sky[L], geo_floor ? "floor" : "sky", s, F);
        if (t.sky[L]) {
            CHECK(t.a[L] == 0 && t.b[L] == 0 && t.c[L] == 0 && t.d[L] == 0, "%s: sky line %u not zero", tag, L);
            continue;
        }
        if (first == M7_LINES) first = L;
        ++floor_lines;
        for (int sx = 0; sx < 256; sx += 51) {
            double Xi, Yi, Fi, si, Xo, Yo, Xp, Yp;
            ideal(c, sx, L, &Xi, &Yi, &Fi, &si);
            ppu(&t, L, sx, 0, &Xo, &Yo);                       /* the unit's numbers, exactly */
            ppu(&t, L, sx, 1, &Xp, &Yp);                       /* what the PPU makes of them */
            const double eo = hypot(Xo - Xi, Yo - Yi), ep = hypot(Xp - Xi, Yp - Yi);
            /* on screen: where the texel the unit's numbers pick really is */
            double qx, qy, px_o;
            screen_of(c, Xo, Yo, &qx, &qy);
            px_o = hypot(qx - sx, qy - (double)L);
            /* the unit: within the registers' own precision (A, C 1/512 over 128 pixels,
               B, D 1/512 over |t| <= 255 lines, plus the trig over the distance), or
               within a pixel on screen (the far rows, where a texel is a speck) */
            const double tol = 1.0 + 6e-5 * (fabs(Fi) + 128 * si);
            CHECK(eo <= tol || px_o <= 1.0, "%s: line %u pixel %d off %.3f texels, %.2f px (tol %.3f; F %.0f s %.3f)",
                  tag, L, sx, eo, px_o, tol, Fi, si);
            CHECK(ep <= tol + 0.75 || px_o <= 1.0 + 0.75 / si, "%s: line %u pixel %d on the PPU off %.3f texels", tag, L, sx, ep);
            if (eo > tol && px_o > worst_far_px) {
                worst_far_px = px_o;
                if (getenv("M7_WORST"))
                    printf("  px worst %.2f: line %u px %d eo %.2f F %.1f s %.3f ideal (%.2f, %.2f) unit (%.2f, %.2f) back on screen (%.2f, %.2f) | z %d pitch %u f %u cy %u\n",
                           px_o, L, sx, eo, Fi, si, Xi, Yi, Xo, Yo, qx, qy, c->z, c->pitch, c->focal, c->cy);
            }
            if (eo > worst_own) {
                worst_own = eo;
                if (getenv("M7_WORST")) printf("  worst so far %.2f: line %u px %d F %.1f s %.3f | cam x %d y %d z %d yaw %u pitch %u f %u cy %u far %u | A %d B %d C %d D %d\n",
                       eo, L, sx, Fi, si, c->x, c->y, c->z, c->yaw, c->pitch, c->focal, c->cy, c->far, t.a[L], t.b[L], t.c[L], t.d[L]);
            }
            if (ep > worst_ppu) worst_ppu = ep;
            if (si > 0.5 && ep / si > worst_px) worst_px = ep / si;
        }
        /* PICK: the ideal floor point (PICK skips the registers' 8.8, so it's the
           better of the two), within a 1/16 texel and the trig over the distance,
           or within a pixel on screen */
        int16_t wx, wy;
        CHECK(m7_pick(c, 200, (int)L, &wx, &wy), "%s: pick on floor line %u says sky", tag, L);
        double Xi, Yi, Fi, si;
        ideal(c, 200, L, &Xi, &Yi, &Fi, &si);
        if (fabs(Xi) > 2040 || fabs(Yi) > 2040) continue;      /* past the s12.4 range */
        {
            double qx, qy;
            const double e = hypot(wx / 16.0 - Xi, wy / 16.0 - Yi);
            screen_of(c, wx / 16.0, wy / 16.0, &qx, &qy);
            CHECK(e <= 0.1 + 6e-5 * (fabs(Fi) + 128 * si) || hypot(qx - 200, qy - (double)L) <= 1.0,
                  "%s: pick (200, %u) = (%.2f, %.2f), want (%.2f, %.2f)", tag, L, wx / 16.0, wy / 16.0, Xi, Yi);
        }
        /* PROJECT the picked point back (pixels: a texel is 1/s of them) */
        M7Point p = { wx, wy, 0 };
        M7Proj o;
        m7_project(c, &p, 1, &o);
        if (o.flags & M7_P_FRONT) {
            const double tl = 1.0 + 0.6 / s;
            CHECK(fabs(o.sx - 200) <= tl && fabs(o.sy - (int)L) <= tl,
                  "%s: project(pick(200, %u)) = (%d, %d)", tag, L, o.sx, o.sy);
            const double want = c->focal * 256.0 / ((c->focal) * s);   /* = 256 / s */
            if (want < 65000) CHECK(fabs(o.scale - want) <= 2.0 + want * (0.005 + 0.07 / (s * c->focal)), "%s: scale %u at line %u, want %.1f", tag, o.scale, L, want);
        } else {
            CHECK(s * c->focal < 1.05, "%s: a floor point at line %u (depth %.2f) projects behind", tag, L, s * c->focal);
        }
    }
    CHECK(t.floor_line == first, "%s: floor line %u, want %u", tag, t.floor_line, first);
    /* the HDMA bytes say the same, and the tail carries the frame's registers */
    {
        const int16_t want[5] = { (int16_t)t.floor_line, t.m7x, t.m7y, t.hofs, t.vofs };
        for (unsigned k = 0; k < 5; ++k)
            CHECK((int16_t)(t.hdma[2036 + 2 * k] | (t.hdma[2037 + 2 * k] << 8)) == want[k], "%s: tail %u", tag, k);
    }
    const int16_t *v[4] = { t.a, t.b, t.c, t.d };
    for (unsigned k = 0; k < 4; ++k) {
        const uint8_t *h = t.hdma + 512 * k;
        CHECK(h[0] == 0xF0 && h[225] == 0xF0 && h[450] == 0, "%s: HDMA %u headers", tag, k);
        for (unsigned L = 0; L < M7_LINES; ++L) {
            const unsigned o = L < 112 ? 1 + 2 * L : 226 + 2 * (L - 112);
            CHECK((int16_t)(h[o] | (h[o + 1] << 8)) == v[k][L], "%s: HDMA %u line %u", tag, k, L);
        }
    }
}

static void test_table(void) {
    /* a few by hand: level, looking down, straight down, a turn, below the floor */
    M7Cam c = { 0, 0, 32 * 16, 0, 2000, 256, 112, 2000 };
    check_table(&c, "level-ish");
    c.pitch = 8192;  check_table(&c, "45 down");
    c.pitch = 16384; check_table(&c, "straight down");
    c.yaw = 12345;   c.pitch = 3000; c.x = 1000; c.y = -777; check_table(&c, "turned");
    c.z = 0;         { M7Table t; m7_table(&c, &t); CHECK(t.floor_line == M7_LINES, "z = 0: floor"); }
    c.z = 512; c.pitch = (uint16_t)-3000; check_table(&c, "looking up");
    { M7Cam w = { 0, 0, 16000, 0, 0, 24, 112, 4095 };        /* wide and high: rows past 128 texels a pixel */
      check_table(&w, "wide, high"); }
    for (unsigned k = 0; k < 3000; ++k) {
        M7Cam r = random_cam();
        check_table(&r, "random");
    }
    printf("table: %u floor lines; worst %.3f texels from the unit, %.3f on the PPU (%.2f px where s > 0.5);\n"
           "       past the registers' precision, at most %.2f px on screen\n",
           floor_lines, worst_own, worst_ppu, worst_px, worst_far_px);
}

/* ---- PROJECT and POINT_AT ---------------------------------------------------------------- */

static void test_project(void) {
    unsigned n = 0;
    for (unsigned k = 0; k < 20000; ++k) {
        M7Cam c = random_cam();
        M7Point p = { (int16_t)rr(-16000, 16000), (int16_t)rr(-16000, 16000), (int16_t)rr(-500, 3000) };
        M7Proj o;
        m7_project(&c, &p, 1, &o);
        const double th = ang(c.yaw), ph = ang(c.pitch);
        const double dx = (p.x - c.x) / 16.0, dy = (p.y - c.y) / 16.0, dz = (p.z - c.z) / 16.0;
        const double rt = dx * cos(th) + dy * sin(th), fw = dx * sin(th) - dy * cos(th);
        const double zc = fw * cos(ph) - dz * sin(ph), yd = -fw * sin(ph) - dz * cos(ph);
        if (zc < 0.98) { CHECK(!(o.flags & M7_P_FRONT), "project: depth %.2f in front", zc); continue; }
        if (zc < 1.02) continue;                                /* either way */
        CHECK(o.flags & M7_P_FRONT, "project: depth %.2f not in front", zc);
        if (!(o.flags & M7_P_FRONT)) continue;
        const double sx = 128 + c.focal * rt / zc, sy = c.cy + c.focal * yd / zc;
        if (fabs(sx) > 2000 || fabs(sy) > 2000) continue;        /* near the screen */
        const double tol = 1.0 + (fabs(sx - 128) + fabs(sy - c.cy)) / 1000.0 + 0.5 * c.focal / zc / 16.0;
        CHECK(fabs(o.sx - sx) <= tol && fabs(o.sy - sy) <= tol, "project: (%d, %d), want (%.1f, %.1f)", o.sx, o.sy, sx, sy);
        const int vis = o.sx >= 0 && o.sx < 256 && o.sy >= 0 && o.sy < 224;
        CHECK(!!(o.flags & M7_P_VISIBLE) == vis, "project: visible flag");
        ++n;
    }
    printf("project: %u points in front checked\n", n);

    for (unsigned k = 0; k < 20000; ++k) {
        M7Cam c = random_cam();
        const int16_t tx = (int16_t)(c.x + rr(-8000, 8000)), ty = (int16_t)(c.y + rr(-8000, 8000));
        const int16_t tz = (int16_t)rr(-200, 1000);
        m7_point_at(&c, tx, ty, tz);
        M7Point p = { tx, ty, tz };
        M7Proj o;
        m7_project(&c, &p, 1, &o);
        const double dist = hypot(tx - c.x, ty - c.y) / 16.0;
        if (dist < 4) continue;
        CHECK((o.flags & M7_P_FRONT) && abs(o.sx - 128) <= 1 + (int)(c.focal / 300) && abs(o.sy - c.cy) <= 1 + (int)(c.focal / 300),
              "point_at: target at (%d, %d), flags %u (dist %.0f)", o.sx, o.sy, o.flags, dist);
    }
    /* straight below: the yaw stays */
    M7Cam c = { 100, 200, 800, 4321, 0, 256, 112, 1000 };
    m7_point_at(&c, 100, 200, 0);
    CHECK(c.yaw == 4321 && abs((int)c.pitch - 16384) <= 2, "point_at below: yaw %u pitch %u", c.yaw, c.pitch);
}

int main(void) {
    test_cordic();
    test_table();
    test_project();
    if (fails) { printf("M7 REF FAIL: %u of %u checks\n", fails, checks); return 1; }
    printf("M7 REF PASS: %u checks\n", checks);
    return 0;
}
