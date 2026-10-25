/* ============================================================
 *  gen_vectors.c -- cases and golden results for the hx_m7 co-sim
 *
 *  Each case is 3,904 bytes in vec/cases.hex:
 *     0-31     the registers to write (0 = the command, written last)
 *     32-799   points 0-127, x y z (6 bytes each), written while idle
 *     800-831  the registers after (golden)
 *     832-2879 the table image after a LATCH (golden; TABLE cases)
 *     2880-3903 points 0-127's results, 8 bytes each (golden; PROJECT)
 *  The model's state carries from case to case as the unit's does: the
 *  output registers, POINT_AT's yaw and pitch, the point results.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "m7_ref.h"

#define CASE_BYTES 3904

static uint32_t rs = 777;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5; return rs; }
static int rr(int lo, int hi) { return lo + (int)(rnd() % (uint32_t)(hi - lo + 1)); }

static uint8_t  regs[32];
static M7Point  pts[128];
static uint8_t  pres[128][8];
static uint8_t  img[2048];

static void put16(uint8_t *p, unsigned i, uint16_t v) { p[i] = (uint8_t)v; p[i + 1] = (uint8_t)(v >> 8); }
static uint16_t get16(const uint8_t *p, unsigned i) { return (uint16_t)(p[i] | (p[i + 1] << 8)); }

static void cam_from_regs(M7Cam *c) {
    c->x = (int16_t)get16(regs, 2);  c->y = (int16_t)get16(regs, 4);  c->z = (int16_t)get16(regs, 6);
    c->yaw = get16(regs, 8);         c->pitch = get16(regs, 10);       c->focal = get16(regs, 12);
    c->cy = regs[14];                c->far = get16(regs, 16);
}

static FILE *out;
static unsigned ncase;

static void emit_case(uint8_t cmd, int new_points) {
    uint8_t w[32], buf[CASE_BYTES];
    memcpy(w, regs, 32);
    w[0] = cmd;
    memset(buf, 0, sizeof buf);
    memcpy(buf, w, 32);
    for (unsigned k = 0; k < 128; ++k) {
        put16(buf, 32 + 6 * k, (uint16_t)pts[k].x);
        put16(buf, 34 + 6 * k, (uint16_t)pts[k].y);
        put16(buf, 36 + 6 * k, (uint16_t)pts[k].z);
    }
    (void)new_points;

    /* run it on the model, in the unit's order */
    M7Cam c;
    cam_from_regs(&c);
    const int16_t i0 = (int16_t)get16(regs, 18), i1 = (int16_t)get16(regs, 20), i2 = (int16_t)get16(regs, 22);
    if (cmd & 0x01) {
        m7_point_at(&c, i0, i1, i2);
        put16(regs, 8, c.yaw);
        put16(regs, 10, c.pitch);
    }
    if (cmd & 0x02) {
        static M7Table t;
        m7_table(&c, &t);
        memcpy(img, t.hdma, 2048);
    }
    if (cmd & 0x04) {
        unsigned n = regs[1] == 0 || regs[1] > 128 ? 128 : regs[1];
        M7Proj o[128];
        m7_project(&c, pts, n, o);
        for (unsigned k = 0; k < n; ++k) {
            put16(pres[k], 0, (uint16_t)o[k].sx);
            put16(pres[k], 2, (uint16_t)o[k].sy);
            put16(pres[k], 4, o[k].scale);
            pres[k][6] = o[k].flags;
            pres[k][7] = 0;
        }
    }
    if (cmd & 0x08) {
        int16_t wx = 0, wy = 0;
        const int ok = m7_pick(&c, i0, i1, &wx, &wy);
        if (!ok) wx = wy = 0;
        put16(regs, 24, (uint16_t)wx);
        put16(regs, 26, (uint16_t)wy);
        regs[30] = (uint8_t)ok;
    }
    if (cmd & 0x10) {
        int16_t s, co;
        m7_sincos((uint16_t)i0, &s, &co);
        put16(regs, 24, (uint16_t)s);
        put16(regs, 26, (uint16_t)co);
    }
    if (cmd & 0x20) {
        uint32_t m;
        put16(regs, 24, m7_atan2(i0, i1, &m));
        put16(regs, 26, (uint16_t)m);
    }
    if (cmd & 0x40) {
        int16_t xo, yo;
        m7_rotate(i0, i1, (uint16_t)i2, &xo, &yo);
        put16(regs, 24, (uint16_t)xo);
        put16(regs, 26, (uint16_t)yo);
    }
    memcpy(buf + 800, regs, 32);
    buf[800] = 0;                                  /* status: not compared */
    memcpy(buf + 832, img, 2048);
    for (unsigned k = 0; k < 128; ++k) memcpy(buf + 2880 + 8 * k, pres[k], 8);
    for (unsigned k = 0; k < CASE_BYTES; ++k) fprintf(out, "%02x\n", buf[k]);
    ++ncase;
}

static void random_cam(void) {
    put16(regs, 2, (uint16_t)rr(-16000, 16000));
    put16(regs, 4, (uint16_t)rr(-16000, 16000));
    put16(regs, 6, (uint16_t)(rnd() % 8 == 0 ? rr(-100, 30) : rnd() % 4 == 0 ? rr(16, 400) : rr(16, 4000)));
    put16(regs, 8, (uint16_t)rnd());
    put16(regs, 10, (uint16_t)(rnd() % 3 == 0 ? rr(0, 16384) : rr(-2000, 6000)));
    put16(regs, 12, (uint16_t)(rnd() % 10 == 0 ? rr(16, 64) : rr(128, 600)));
    regs[14] = (uint8_t)rr(40, 180);
    put16(regs, 16, (uint16_t)(rnd() % 6 == 0 ? 65535 : rr(200, 3000)));
}

static void random_points(void) {
    for (unsigned k = 0; k < 128; ++k) {
        pts[k].x = (int16_t)rr(-16000, 16000);
        pts[k].y = (int16_t)rr(-16000, 16000);
        pts[k].z = (int16_t)rr(-500, 3000);
    }
    /* some near the camera, so they land on screen */
    const int16_t cx = (int16_t)get16(regs, 2), cy = (int16_t)get16(regs, 4);
    for (unsigned k = 0; k < 64; ++k) {
        pts[k].x = (int16_t)(cx + rr(-3000, 3000));
        pts[k].y = (int16_t)(cy + rr(-3000, 3000));
        pts[k].z = (int16_t)rr(0, 400);
    }
}

int main(void) {
    out = fopen("vec/cases.hex", "w");
    if (!out) { perror("vec/cases.hex"); return 1; }
    memset(regs, 0, sizeof regs);

    /* by hand: level, straight down, z = 0, the scalars at their edges */
    put16(regs, 2, 0); put16(regs, 4, 0); put16(regs, 6, 32 * 16); put16(regs, 8, 0); put16(regs, 10, 2000);
    put16(regs, 12, 256); regs[14] = 112; put16(regs, 16, 2000);
    emit_case(0x02, 0);
    put16(regs, 10, 16384); emit_case(0x02, 0);
    put16(regs, 6, 0); emit_case(0x02, 0);
    put16(regs, 6, 16000); put16(regs, 10, 0); put16(regs, 12, 24); put16(regs, 16, 4095); emit_case(0x02, 0);
    static const uint16_t angles[] = { 0, 1, 16383, 16384, 16385, 32767, 32768, 32769, 49151, 49152, 49153, 65535 };
    for (unsigned k = 0; k < sizeof angles / sizeof angles[0]; ++k) { put16(regs, 18, angles[k]); emit_case(0x10, 0); }
    static const int16_t vec[][2] = { {0, 0}, {0, 1}, {1, 0}, {0, -1}, {-1, 0}, {32767, 32767}, {-32768, -32768},
                                      {-32768, 32767}, {1, -32768}, {-5, -2} };
    for (unsigned k = 0; k < sizeof vec / sizeof vec[0]; ++k) {
        put16(regs, 18, (uint16_t)vec[k][0]); put16(regs, 20, (uint16_t)vec[k][1]); emit_case(0x20, 0);
    }
    /* point at something straight below: the yaw stays */
    put16(regs, 2, 100); put16(regs, 4, 200); put16(regs, 6, 800); put16(regs, 8, 4321);
    put16(regs, 18, 100); put16(regs, 20, 200); put16(regs, 22, 0); emit_case(0x01, 0);

    /* random: every command alone and in combinations */
    for (unsigned k = 0; k < 400; ++k) {
        random_cam();
        if (k % 4 == 0) random_points();
        regs[1] = (uint8_t)(k % 5 == 0 ? rr(1, 127) : 0);
        uint8_t cmd;
        switch (k % 8) {
        case 0: cmd = 0x02; break;                                 /* TABLE */
        case 1: cmd = 0x03; break;                                 /* POINT_AT + TABLE */
        case 2: cmd = 0x04; break;                                 /* PROJECT */
        case 3: cmd = 0x08; break;                                 /* PICK */
        case 4: cmd = 0x10; break;                                 /* SINCOS */
        case 5: cmd = 0x20; break;                                 /* ATAN2 */
        case 6: cmd = 0x40; break;                                 /* ROTATE */
        default: cmd = (uint8_t)(rnd() & 0x7F); break;             /* anything */
        }
        if (cmd & 0x01) {                                          /* POINT_AT's target */
            put16(regs, 18, (uint16_t)(get16(regs, 2) + rr(-8000, 8000)));
            put16(regs, 20, (uint16_t)(get16(regs, 4) + rr(-8000, 8000)));
            put16(regs, 22, (uint16_t)rr(-200, 1000));
        } else if (cmd & 0x08) {                                   /* PICK's pixel */
            put16(regs, 18, (uint16_t)rr(-40, 300));
            put16(regs, 20, (uint16_t)rr(-40, 260));
        } else {
            put16(regs, 18, (uint16_t)rnd()); put16(regs, 20, (uint16_t)rnd()); put16(regs, 22, (uint16_t)rnd());
        }
        emit_case(cmd, 0);
    }
    /* ATAN2's length rounds near a half often enough only over many cases */
    for (unsigned k = 0; k < 400; ++k) {
        put16(regs, 18, (uint16_t)rnd()); put16(regs, 20, (uint16_t)rnd());
        emit_case(0x20, 0);
    }
    fclose(out);
    out = fopen("vec/ncases.txt", "w");
    fprintf(out, "%u\n", ncase);
    fclose(out);
    printf("%u cases\n", ncase);
    return 0;
}
