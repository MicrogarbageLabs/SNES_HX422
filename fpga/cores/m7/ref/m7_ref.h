/* ============================================================
 *  m7_ref.h -- golden model of the HX-422 mode 7 math unit (DSP-1 style)
 *
 *  Straight-line integer C of what the unit must do; the RTL will be
 *  co-simulated against it byte for byte. Design: docs/mode7-unit.md.
 *
 *  Units:
 *    position   s12.4: texels with 4 fraction bits (a 1024 x 1024 map is
 *               +-2048 texels, inside 16 bits). x right on the map, y down
 *               the map (the PPU's texture axes), z up (height).
 *    angle      u16: 65536 = one turn. Yaw 0 faces up the map (-y); yaw
 *               increases clockwise seen from above (16384 faces +x).
 *               Pitch > 0 looks down.
 *    sin, cos   s2.14 (16384 = 1.0) from SINCOS and ROTATE; the floor and the
 *               points use them to s1.16 (sc16 below: 65536 = 1.0, 18 bits).
 *    matrix     the PPU's s8.8 (M7A-M7D).
 *
 *  The camera: position (x, y, z), yaw, pitch, focal length f (pixels:
 *  256 gives a 53-degree horizontal view on the 256-pixel line), the
 *  screen's centre line cy (the centre column is 128), and the far clip
 *  (texels). The floor is z = 0.
 *
 *  THE LINE TABLE (TABLE). For each screen line L = 0..223, v = L - cy:
 *    den = v * cos(p) + f * sin(p)                   (s.16)
 *    if z <= 0 or den <= 0: sky.
 *    s   = floor(z * 2^28 / den)        texels per pixel, u.16; >= 128.0: sky
 *    F   = rnd((f * cos(p) - v * sin(p)) * s, 24)   forward distance, s.8;
 *          > far: sky
 *    A   = rnd(s * cos(y), 24)          C = rnd(s * sin(y), 24)
 *    t   = (YB + L) - 256               (the PPU's line counter minus 256)
 *    B   = rdiv(F * sin(y) + fx * 2^20, t * 2^16)
 *    D   = rdiv(-F * cos(y) + fy * 2^20, t * 2^16)
 *    (all four clamped to s16). A sky line is A = B = C = D = 0.
 *  with fx, fy the camera's fraction bits (x & 15, y & 15) and the frame's
 *  constant registers, which the game writes once (FRAME_REGS):
 *    M7X = x >> 4, M7Y = y >> 4, M7HOFS = M7X - 128, M7VOFS = M7Y - 256.
 *  The PPU then gives texel X = A * (sx - 128) + B * (YB + L - 256) + M7X
 *  (and Y likewise with C, D, M7Y): exactly the camera's floor point for
 *  pixel (sx, L), to the PPU's quarter-texel truncation. YB is the PPU's
 *  line counter on screen line 0 (bsnes: 1). VERIFY ON HARDWARE.
 *    FLOOR_LINE = the first line that isn't sky (224: none).
 *
 *  The table is laid out for HDMA (mode 2, the register written twice per
 *  line): four 451-byte tables at +0 (M7A), +512 (M7B), +1024 (M7C),
 *  +1536 (M7D), each $F0 (repeat, 112 lines), 112 x {lo, hi}, $F0, 112 x
 *  {lo, hi}, $00. The same 2 KB image carries the frame's registers in its
 *  tail, little-endian: +2036 FLOOR_LINE, +2038 M7X, +2040 M7Y, +2042
 *  M7HOFS, +2044 M7VOFS; every other byte is 0.
 *
 *  rnd(x, k) = (x + 2^(k-1)) >> k, arithmetic (floor). rdiv(n, d) rounds
 *  to nearest, halves away from zero; d != 0.
 *
 *  THE OTHER COMMANDS:
 *    SINCOS(a)          -> sin, cos (CORDIC rotation, 18 steps, the angle
 *                          carried with 4 more fraction bits, x and y in s.30)
 *    ATAN2(y, x)        -> angle, magnitude (CORDIC vectoring, 18 steps, the
 *                          inputs first shifted up until the larger is in
 *                          [2^27, 2^28), the magnitude shifted back)
 *    ROTATE(x, y, a)    -> rnd(x cos - y sin, 14), rnd(x sin + y cos, 14)
 *    POINT_AT(target)   -> yaw = ATAN2(dx, -dy), pitch = ATAN2(z - tz, |dx, dy|)
 *                          (d = target - camera), written to the camera
 *    PROJECT(n points)  -> screen x, y, scale and flags for each (below)
 *    PICK(sx, sy)       -> the floor point under a screen pixel (as TABLE);
 *                          sx, sy are 10 bits, signed (-512..511)
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef HX422_M7_REF_H
#define HX422_M7_REF_H

#include <stdint.h>

#define M7_LINES        224
#define M7_TABLE_BYTES  2048
#define M7_SUB_BYTES    451
#define M7_POINTS       128
#define M7_ONE          16384          /* s2.14 */
#define M7_CORDIC_STEPS 18
#define M7_CORDIC_K30   652032874      /* round(0.6072529350 * 2^30): the start of SINCOS */
#define M7_CORDIC_K16   39797          /* round(0.6072529350 * 2^16): ATAN2's magnitude */
#define M7_YB           1              /* the PPU's line counter on screen line 0: VERIFY */
#define M7_NEAR         256            /* PROJECT: depth below 1 texel (s.8) is behind */

typedef struct {
    int16_t  x, y, z;                  /* s12.4 */
    uint16_t yaw, pitch;
    uint16_t focal;                    /* pixels, 1-1023 (bits 15-10 ignored) */
    uint8_t  cy;                       /* the centre line */
    uint16_t far;                      /* texels */
} M7Cam;

typedef struct {
    int16_t  a[M7_LINES], b[M7_LINES], c[M7_LINES], d[M7_LINES];
    uint8_t  sky[M7_LINES];
    uint16_t floor_line;
    int16_t  m7x, m7y, hofs, vofs;     /* the frame's constant registers */
    uint8_t  hdma[M7_TABLE_BYTES];
} M7Table;

/* PROJECT: a point in, a screen position out */
typedef struct { int16_t x, y, z; } M7Point;
#define M7_P_VISIBLE  0x01             /* in front and on screen (0-255, 0-223) */
#define M7_P_FRONT    0x02             /* depth >= 1 texel */
typedef struct {
    int16_t  sx, sy;                   /* screen pixels (any value when in front) */
    uint16_t scale;                    /* u8.8: pixels per texel at that depth */
    uint8_t  flags;
} M7Proj;

extern const uint32_t m7_atan[M7_CORDIC_STEPS];   /* 2^20 per turn */

void     m7_sincos(uint16_t a, int16_t *s, int16_t *c);         /* s2.14 */
void     m7_sc16(uint16_t a, int32_t *s, int32_t *c);           /* s1.16, the same CORDIC */
uint16_t m7_atan2(int32_t y, int32_t x, uint32_t *mag);   /* |x|, |y| < 2^17 */
void     m7_rotate(int16_t x, int16_t y, uint16_t a, int16_t *xo, int16_t *yo);
void     m7_point_at(M7Cam *cam, int16_t tx, int16_t ty, int16_t tz);
void     m7_table(const M7Cam *cam, M7Table *t);
void     m7_project(const M7Cam *cam, const M7Point *p, unsigned n, M7Proj *out);
int      m7_pick(const M7Cam *cam, int sx, int sy, int16_t *wx, int16_t *wy);   /* 0: sky */

int64_t  m7_rnd(int64_t x, unsigned k);
int64_t  m7_rdiv(int64_t n, int64_t d);

#endif /* HX422_M7_REF_H */
