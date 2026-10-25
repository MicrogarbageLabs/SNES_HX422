/* ============================================================
 *  m7_ref.c -- golden model of the HX-422 mode 7 math unit. See m7_ref.h
 *  for the units and the rules.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#include <string.h>
#include "m7_ref.h"

/* round(atan(2^-i) * 2^20 / (2 pi)) */
const uint32_t m7_atan[M7_CORDIC_STEPS] = {
    131072, 77376, 40884, 20753, 10417, 5213, 2607, 1304, 652, 326, 163, 81, 41, 20, 10, 5, 3, 1
};

int64_t m7_rnd(int64_t x, unsigned k) {
    return (x + ((int64_t)1 << (k - 1))) >> k;
}

int64_t m7_rdiv(int64_t n, int64_t d) {
    const int neg = (n < 0) != (d < 0);
    const uint64_t un = n < 0 ? (uint64_t)-n : (uint64_t)n;
    const uint64_t ud = d < 0 ? (uint64_t)-d : (uint64_t)d;
    const int64_t q = (int64_t)((un + ud / 2) / ud);
    return neg ? -q : q;
}

static int16_t clamp16(int64_t v) {
    return (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
}

/* ---- CORDIC ------------------------------------------------------------- */

static void cordic_rot(uint16_t a, int32_t *s30, int32_t *c30) {
    int32_t z = (int16_t)a, x = M7_CORDIC_K30, y = 0;
    int neg = 0;
    if (z > 16384 || z < -16384) {                     /* the far half: turn 180 */
        z = (int16_t)(uint16_t)(z + 32768);
        neg = 1;
    }
    z *= 16;                                           /* 2^20 per turn */
    for (unsigned i = 0; i < M7_CORDIC_STEPS; ++i) {
        const int32_t xs = x >> i, ys = y >> i;
        if (z >= 0) { x -= ys; y += xs; z -= m7_atan[i]; }
        else        { x += ys; y -= xs; z += m7_atan[i]; }
    }
    if (neg) { x = -x; y = -y; }
    *s30 = y;
    *c30 = x;
}

void m7_sincos(uint16_t a, int16_t *s, int16_t *c) {
    int32_t s30, c30;
    cordic_rot(a, &s30, &c30);
    *s = (int16_t)m7_rnd(s30, 16);
    *c = (int16_t)m7_rnd(c30, 16);
}

void m7_sc16(uint16_t a, int32_t *s, int32_t *c) {
    int32_t s30, c30;
    cordic_rot(a, &s30, &c30);
    *s = (int32_t)m7_rnd(s30, 14);
    *c = (int32_t)m7_rnd(c30, 14);
}

uint16_t m7_atan2(int32_t y, int32_t x, uint32_t *mag) {
    int32_t z = 0, off = 0;
    if (x == 0 && y == 0) { if (mag) *mag = 0; return 0; }
    if (x < 0) { x = -x; y = -y; off = 32768; }
    unsigned sh = 0;                                   /* normalise */
    {
        const int32_t m = x > (y < 0 ? -y : y) ? x : (y < 0 ? -y : y);
        while ((m << sh) < (1 << 27)) ++sh;
    }
    int32_t X = x * (1 << sh), Y = y * (1 << sh);
    for (unsigned i = 0; i < M7_CORDIC_STEPS; ++i) {
        const int32_t xs = X >> i, ys = Y >> i;
        if (Y >= 0) { X += ys; Y -= xs; z += m7_atan[i]; }
        else        { X -= ys; Y += xs; z -= m7_atan[i]; }
    }
    if (mag) *mag = (uint32_t)m7_rnd((int64_t)X * M7_CORDIC_K16, 16 + sh);
    return (uint16_t)(m7_rnd(z, 4) + off);
}

void m7_rotate(int16_t x, int16_t y, uint16_t a, int16_t *xo, int16_t *yo) {
    int16_t s, c;
    m7_sincos(a, &s, &c);
    *xo = clamp16(m7_rnd((int32_t)x * c - (int32_t)y * s, 14));
    *yo = clamp16(m7_rnd((int32_t)x * s + (int32_t)y * c, 14));
}

void m7_point_at(M7Cam *cam, int16_t tx, int16_t ty, int16_t tz) {
    const int32_t dx = (int32_t)tx - cam->x, dy = (int32_t)ty - cam->y;
    const int32_t dz = (int32_t)cam->z - tz;
    uint32_t r;
    if (dx == 0 && dy == 0) {                          /* straight above or below: keep the yaw */
        r = 0;
    } else {
        cam->yaw = m7_atan2(dx, -dy, &r);
    }
    cam->pitch = m7_atan2(dz, (int32_t)r, NULL);
}

/* ---- the floor ---------------------------------------------------------------- */

typedef struct { int32_t sy, cy, sp, cp; } Trig;          /* s1.16 */

static void trig(const M7Cam *cam, Trig *t) {
    m7_sc16(cam->yaw, &t->sy, &t->cy);
    m7_sc16(cam->pitch, &t->sp, &t->cp);
}

/* the floor under screen row v = line - cy: s (u.16) and F (s.8), or 0: sky */
static int floor_row(const M7Cam *cam, const Trig *t, int v, int64_t *s, int64_t *F) {
    const int64_t den = (int64_t)v * t->cp + (int64_t)(cam->focal & 1023) * t->sp;
    if (cam->z <= 0 || den <= 0) return 0;
    *s = ((int64_t)cam->z << 28) / den;
    if (*s >= ((int64_t)128 << 16)) return 0;
    const int64_t fcv = (int64_t)(cam->focal & 1023) * t->cp - (int64_t)v * t->sp;
    *F = m7_rnd(fcv * *s, 24);
    if (*F > ((int64_t)cam->far << 8)) return 0;
    return 1;
}

static void put_hdma(uint8_t *h, unsigned base, const int16_t *v) {
    h[base] = 0xF0;
    for (unsigned L = 0; L < 112; ++L) {
        h[base + 1 + 2 * L] = (uint8_t)v[L];
        h[base + 2 + 2 * L] = (uint8_t)((uint16_t)v[L] >> 8);
    }
    h[base + 225] = 0xF0;
    for (unsigned L = 0; L < 112; ++L) {
        h[base + 226 + 2 * L] = (uint8_t)v[112 + L];
        h[base + 227 + 2 * L] = (uint8_t)((uint16_t)v[112 + L] >> 8);
    }
    h[base + 450] = 0x00;
}

void m7_table(const M7Cam *cam, M7Table *t) {
    Trig g;
    trig(cam, &g);
    const int64_t fx = cam->x & 15, fy = cam->y & 15;
    t->m7x  = (int16_t)(cam->x >> 4);
    t->m7y  = (int16_t)(cam->y >> 4);
    t->hofs = (int16_t)(t->m7x - 128);
    t->vofs = (int16_t)(t->m7y - 256);
    t->floor_line = M7_LINES;
    for (unsigned L = 0; L < M7_LINES; ++L) {
        int64_t s, F;
        if (!floor_row(cam, &g, (int)L - cam->cy, &s, &F)) {
            t->sky[L] = 1;
            t->a[L] = t->b[L] = t->c[L] = t->d[L] = 0;
            continue;
        }
        t->sky[L] = 0;
        if (t->floor_line == M7_LINES) t->floor_line = (uint16_t)L;
        const int64_t tt = ((int64_t)(M7_YB + L) - 256) << 16;
        t->a[L] = clamp16(m7_rnd(s * g.cy, 24));
        t->c[L] = clamp16(m7_rnd(s * g.sy, 24));
        t->b[L] = clamp16(m7_rdiv(F * g.sy + (fx << 20), tt));
        t->d[L] = clamp16(m7_rdiv(-F * g.cy + (fy << 20), tt));
    }
    memset(t->hdma, 0, sizeof t->hdma);
    put_hdma(t->hdma, 0, t->a);
    put_hdma(t->hdma, 512, t->b);
    put_hdma(t->hdma, 1024, t->c);
    put_hdma(t->hdma, 1536, t->d);
    const uint16_t tail[5] = { t->floor_line, (uint16_t)t->m7x, (uint16_t)t->m7y,
                               (uint16_t)t->hofs, (uint16_t)t->vofs };
    for (unsigned k = 0; k < 5; ++k) {
        t->hdma[2036 + 2 * k] = (uint8_t)tail[k];
        t->hdma[2037 + 2 * k] = (uint8_t)(tail[k] >> 8);
    }
}

int m7_pick(const M7Cam *cam, int sx, int sy, int16_t *wx, int16_t *wy) {
    Trig g;
    int64_t s, F;
    trig(cam, &g);
    sx = ((sx & 1023) ^ 512) - 512;                    /* 10 bits, signed */
    sy = ((sy & 1023) ^ 512) - 512;
    if (!floor_row(cam, &g, sy - cam->cy, &s, &F)) return 0;
    const int64_t us = ((int64_t)(sx - 128) * s) >> 8;          /* s.8 */
    *wx = clamp16(cam->x + m7_rnd(F * g.sy + us * g.cy, 20));
    *wy = clamp16(cam->y + m7_rnd(-F * g.cy + us * g.sy, 20));
    return 1;
}

/* ---- points --------------------------------------------------------------------- */

void m7_project(const M7Cam *cam, const M7Point *p, unsigned n, M7Proj *out) {
    Trig g;
    trig(cam, &g);
    for (unsigned k = 0; k < n; ++k) {
        const int64_t dx = (int32_t)p[k].x - cam->x, dy = (int32_t)p[k].y - cam->y;
        const int64_t dz8 = ((int64_t)p[k].z - cam->z) * 16;              /* s.8 */
        const int64_t r8 = m7_rnd(dx * g.cy + dy * g.sy, 12);              /* right, s.8 */
        const int64_t w8 = m7_rnd(dx * g.sy - dy * g.cy, 12);              /* forward, s.8 */
        const int64_t zc = m7_rnd(w8 * g.cp - dz8 * g.sp, 16);             /* depth */
        const int64_t yd = m7_rnd(-w8 * g.sp - dz8 * g.cp, 16);            /* down */
        M7Proj *o = &out[k];
        memset(o, 0, sizeof *o);
        if (zc < M7_NEAR) continue;
        o->flags = M7_P_FRONT;
        o->sx = clamp16(128 + m7_rdiv((int64_t)(cam->focal & 1023) * r8, zc));
        o->sy = clamp16(cam->cy + m7_rdiv((int64_t)(cam->focal & 1023) * yd, zc));
        const int64_t sc = m7_rdiv((int64_t)(cam->focal & 1023) << 16, zc);
        o->scale = (uint16_t)(sc > 65535 ? 65535 : sc);
        if (o->sx >= 0 && o->sx < 256 && o->sy >= 0 && o->sy < M7_LINES) o->flags |= M7_P_VISIBLE;
    }
}
