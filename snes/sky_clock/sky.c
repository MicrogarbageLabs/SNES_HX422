/* sky.c -- the sun and the moon on the 65816 (see sky.h).
 *
 * The clock: two 16-bit day angles, one for the sun and one for the moon (65536 = a turn). The sun's azimuth is its
 * angle >> 6 (1024ths); its elevation is the sine of that azimuth, a quarter of a turn at most. That is a stand-in
 * orbit: the core's own sun (sun_vec, which turns with the camera's longitude) is the next thing to match.
 *
 * The projection is the core's integer model: body() below, the same numbers as body_screen_tbl in
 * fpga/hx422_3d/ref/r3d_ref.c. Each product is a 16 x 16 signed multiply on the FPGA's multiplier ($3C30-$3C3B): write
 * the two operands, read the low word ($3C38) and the high word ($3C3A). So the 65816 does no multiply of its own,
 * and the tables are in WRAM (sin: 2 KB, reciprocal: 1 KB).
 *
 * Public domain (CC0). No warranty. */

#include "sky_types.h"
#include "sky_tables.h"
#include "sky.h"

#ifdef SKY_HOST
#include <stdio.h>
#endif

/* ---- the hardware: the multiplier and the command block (on the SNES) ---- */
#ifndef SKY_HOST
#define SK_MUL_A  (*(volatile u16 *)0x003C30)
#define SK_MUL_B  (*(volatile u16 *)0x003C32)
#define SK_MUL_LO (*(volatile u16 *)0x003C38)     /* A * B, bits 0-15 */
#define SK_MUL_HI (*(volatile s16 *)0x003C3A)     /* A * B, bits 16-31 */
#define SK_CMD_ARG (*(volatile u8 *)0x003CD1)
#define SK_CMD_OP  (*(volatile u8 *)0x003CD2)
#define SK_CMD_XL  (*(volatile u8 *)0x003CD3)
#define SK_CMD_XH  (*(volatile u8 *)0x003CD4)
#define SK_CMD_ZL  (*(volatile u8 *)0x003CD5)
#define SK_CMD_ZH  (*(volatile u8 *)0x003CD6)
#endif

#ifdef SKY_HOST
/* the host: the same product in C, and the command printed as the emulator logs it (emu/r3d.c, HX422CMDLOG) */
static void sk_mul(s16 a, s16 b, u16 *lo, s16 *hi) {
    s32 p = (s32)a * (s32)b;
    *lo = (u16)(p & 0xFFFF);
    *hi = (s16)(p >> 16);
}
static void sk_send(u8 op, u8 arg, u16 x, u16 z) {
    printf("cmd: op %u arg %u x %d z %d\n", (unsigned)op, (unsigned)arg, (int)(s16)x, (int)(s16)z);
}
#else
static void sk_mul(s16 a, s16 b, u16 *lo, s16 *hi) {
    SK_MUL_A = (u16)a;
    SK_MUL_B = (u16)b;
    *lo = SK_MUL_LO;
    *hi = SK_MUL_HI;
}
static void sk_send(u8 op, u8 arg, u16 x, u16 z) {
    SK_CMD_XL = (u8)(x & 255); SK_CMD_XH = (u8)(x >> 8);
    SK_CMD_ZL = (u8)(z & 255); SK_CMD_ZH = (u8)(z >> 8);
    SK_CMD_ARG = arg;
    SK_CMD_OP = op;                                      /* the op last: the core acts on it */
}
#endif

/* (a * b) >> 14, floor, from the 32-bit product: the high word's bits moved up two, the low word's down fourteen.
 * The result must fit 16 bits; the callers' ranges do. */
static s16 sk_m14(s16 a, s16 b) {
    u16 lo; s16 hi;
    sk_mul(a, b, &lo, &hi);
    return (s16)(((u16)hi << 2) | (lo >> 14));
}

/* (a * b) >> 13, floor, likewise */
static s16 sk_m13(s16 a, s16 b) {
    u16 lo; s16 hi;
    sk_mul(a, b, &lo, &hi);
    return (s16)(((u16)hi << 3) | (lo >> 13));
}

/* ---- the tables in WRAM ---- */
static s16 HX_WRAM sk_sin[1024];                          /* sin, Q14: in WRAM (the 65816's work RAM, not PSRAM) */
static u16 HX_WRAM sk_rec[512];                           /* the depth's reciprocal (sky_tables.h) */

#define SK_S(a) (sk_sin[(a) & 1023])                     /* sin of an angle in 1024ths (u16 or s16 in range) */
#define SK_C(a) (sk_sin[((a) + 256) & 1023])             /* cos */

/* the clock: the sun's and the moon's day angles, 16-bit (65536 a turn); the sun turns 128 a frame, the moon 16 */
static u16 sk_sun_t, sk_moon_t;

void sky_init(void) {
    u16 i;
    for (i = 0; i < 1024; i++) sk_sin[i] = SKY_SIN[i];
    for (i = 0; i < 512; i++) sk_rec[i] = SKY_RECIP[i];
    sk_sun_t = 0;
    sk_moon_t = 0;
}

/* a body's screen position from its azimuth and elevation (1024ths) and the camera's yaw and pitch. 0 when it is
 * behind the camera, too far from the middle of the screen (its centre beyond one screen width's tangent at 170,
 * the focal length), or below the horizon margin (-41, -0.25 of a turn's sine: BODY_LOW in the reference). */
static u16 sk_body(u16 yaw, u16 pitch, u16 az, s16 el, s16 *sx, s16 *sy) {
    s16 ce, se, w0, w1, w2, cy, syw, cp, sp, x1, z1, cyv, czv, rr, rx, ry;
    u16 i;

    if (el < -41 || el > 256) return 0;
    ce = SK_C((u16)el);
    se = SK_S((u16)el);
    w0 = sk_m14(ce, SK_S(az));                           /* the direction, in the world: x, y (= w1), z */
    w1 = se;
    w2 = sk_m14(ce, SK_C(az));
    cy = SK_C(yaw); syw = SK_S(yaw);                     /* the camera's yaw */
    cp = SK_C(pitch); sp = SK_S(pitch);                  /* and its pitch */
    x1 = (s16)(sk_m14(w0, cy) - sk_m14(w2, syw));        /* the yaw turned: x, z */
    z1 = (s16)(sk_m14(w0, syw) + sk_m14(w2, cy));
    cyv = (s16)(sk_m14(w1, cp) + sk_m14(z1, sp));        /* the pitch turned: y and depth */
    czv = (s16)(sk_m14(z1, cp) - sk_m14(w1, sp));
    if (czv < 4096) return 0;                            /* behind, or more than 76 degrees off the view's middle */
    if (x1 > czv || x1 < -czv || cyv > czv || cyv < -czv) return 0;   /* off the screen (tangent beyond 1) */
    i = (u16)czv >> 5;
    if (i > 511) i = 511;
    rr = (s16)sk_rec[i];                                 /* 2^27 / czv */
    rx = sk_m13(x1, rr);                                 /* x1 / czv, Q14 */
    ry = sk_m13(cyv, rr);
    *sx = (s16)(120 + sk_m14(170, rx));                  /* the focal length 170, the screen's centre (120, 96) */
    *sy = (s16)(96 - sk_m14(170, ry));
    return 1;
}

void sky_frame(u16 yaw, u16 pitch) {
    u16 saz, maz, e, ph;
    s16 sel, mel, sx, sy;

    sk_sun_t += 128;
    sk_moon_t += 16;
    saz = (u16)(sk_sun_t >> 6);
    maz = (u16)(sk_moon_t >> 6);
    sel = (s16)(sk_sin[saz] >> 6);                       /* elevation: the sine, +-256 for a quarter turn */
    mel = (s16)(sk_sin[maz] >> 6);

    sk_send(5, 0, saz, (u16)sel);
    sk_send(6, 0, maz, (u16)mel);

    if (sk_body(yaw, pitch, saz, sel, &sx, &sy)) sk_send(12, 0, (u16)sx, (u16)sy);
    else sk_send(12, 1, 0, 0);

    e = (u16)((maz - saz) & 1023);                       /* the moon's elongation east of the sun: 0 new, 512 full */
    ph = (u16)(((e + 64) >> 7) & 7);
    if (sk_body(yaw, pitch, maz, mel, &sx, &sy)) sk_send(13, (u8)ph, (u16)sx, (u16)sy);
    else sk_send(13, (u8)(ph | 8), 0, 0);
}

/* the sweep: the camera turns 5 a frame (two turns in 410 frames) and its pitch moves 3 a frame, from 896 round */
u16 sky_test_yaw(u16 f) { return (u16)((f * 5) & 1023); }
u16 sky_test_pitch(u16 f) { return (u16)((f * 3 + 896) & 1023); }
