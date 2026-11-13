/* r3d_ge2xf.c -- the front end's transform (emu/r3d_front.h: r3f_xform, a point into camera space with the
 * world's curve and its fall) as a program for the second geometry engine (emu/r3d_ge2.h), three points a
 * pass, against the specification: the same cx, cy, cz, and the clocks by the engine's simulator, its waits
 * fixed in the program as the RTL runs it (docs/3d-core.md, "Once a frame, not once a band"). A measurement:
 * the words sit behind the core's program (E_PROG_EXTRA) and are in no .hex.
 *
 * The points at XA (16 words each: xq, zq, h8 in; cx at +10, cy at +12, cz at +13 out), the frame's constants
 * at XB (the camera, the height unit, the turn's and the tilt's sine and cosine, the curve, the fall, the
 * fall's radius squared). A point is 19 instructions, 13 of them products:
 *     dy = ((h8 hs) >> 8) - cy0;  dx = xq - cx0;  dz = zq - cz0;  d2 = dx dx + dz dz
 *     dy -= (d2 curv) >> 24;  dy -= (max(d2 - fr2, 0) fall) >> 24
 *     cx = (dx cy - dz sy) >> 14;  z1 = (dx sy + dz cy) >> 14
 *     cy = (dy cp + z1 sp) >> 14;  cz = (z1 cp - dy sp) >> 14
 *
 *   r3d_ge2xf <dir> N [K]      the cameras of <dir>/fNNN.fin (N frames), K random points each (default 30000)
 *   gcc -O2 -o r3d_ge2xf r3d_ge2xf.c -lm
 * Public domain (CC0). No warranty. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define XP(o, k)   XA_((o) + (k))
#define XC(k)      XB_(k)
#define X_HH(o)    EM(E_MUL, XP(o, 2), XC(3), SH8, 0, PA_NO, CL_NO, XP(o, 5), NOF)
#define X_DXZ(o)   EA(E_SUB, XP(o, 0), XC(0), SH0, CL_NO, XP(o, 3), NOF), EA(E_SUB, XP(o, 1), XC(2), SH0, CL_NO, XP(o, 4), NOF)
#define X_D2(o)    EM(E_MUL, XP(o, 3), XP(o, 3), SH0, 0, PA_NO, CL_NO, NOW, NOF), EM(E_MAD, XP(o, 4), XP(o, 4), SH0, 0, PA_NO, CL_NO, XP(o, 6), NOF)
#define X_DY0(o)   EA(E_SUB, XP(o, 5), XC(1), SH0, CL_NO, XP(o, 5), NOF)
#define X_TT(o)    EA(E_SUB, XP(o, 6), XC(10), SH0, CL_GE0, XP(o, 7), NOF)
#define X_DROP(o)  EM(E_MUL, XP(o, 6), XC(8), SH24, 0, PA_NO, CL_NO, XP(o, 8), NOF)
#define X_FL(o)    EM(E_MUL, XP(o, 7), XC(9), SH24, 0, PA_NO, CL_NO, XP(o, 9), NOF)
#define X_DY1(o)   EA(E_SUB, XP(o, 5), XP(o, 8), SH0, CL_NO, XP(o, 5), NOF)
#define X_DY2(o)   EA(E_SUB, XP(o, 5), XP(o, 9), SH0, CL_NO, XP(o, 5), NOF)
#define X_ROTX(o)  EM(E_MUL, XP(o, 3), XC(5), SH0, 0, PA_NO, CL_NO, NOW, NOF), EM(E_MSU, XP(o, 4), XC(4), SH14, 0, PA_NO, CL_NO, XP(o, 10), NOF)
#define X_ROTZ(o)  EM(E_MUL, XP(o, 3), XC(4), SH0, 0, PA_NO, CL_NO, NOW, NOF), EM(E_MAD, XP(o, 4), XC(5), SH14, 0, PA_NO, CL_NO, XP(o, 11), NOF)
#define X_VY(o)    EM(E_MUL, XP(o, 5), XC(7), SH0, 0, PA_NO, CL_NO, NOW, NOF), EM(E_MAD, XP(o, 11), XC(6), SH14, 0, PA_NO, CL_NO, XP(o, 12), NOF)
#define X_VZ(o)    EM(E_MUL, XP(o, 11), XC(7), SH0, 0, PA_NO, CL_NO, NOW, NOF), EM(E_MSU, XP(o, 5), XC(6), SH14, 0, PA_NO, CL_NO, XP(o, 13), NOF)
/* three points, their steps laid between each other's waits (a chain's end wants a word that is no product
   after it: the differences go there) */
#define E_PROG_EXTRA                                                                                 \
    EL("xf3"),                                                                                       \
    X_HH(0), X_HH(16), X_HH(32), X_DXZ(0), X_DXZ(16), X_DXZ(32),                                     \
    X_D2(0), X_DY0(0), X_D2(16), X_DY0(16), X_D2(32), X_DY0(32),                                     \
    X_ROTZ(0), X_TT(0), X_DROP(0), X_ROTZ(16), X_TT(16), X_FL(0), X_DROP(16), X_TT(32),              \
    X_ROTZ(32), X_DY1(0), X_FL(16), X_DROP(32), X_FL(32), X_ROTX(0), X_DY2(0), X_DY1(16),            \
    X_ROTX(16), X_VY(0), X_DY2(16), X_DY1(32), X_VZ(0), X_VY(16), X_DY2(32), X_VZ(16),               \
    X_ROTX(32), X_VY(32), X_VZ(32),                                                                  \
    EOP(E_DONE),
#include "../../../emu/r3d_ge2.h"
#define R3F_BRK 0
#include "../../../emu/r3d_front.h"

enum { PB = 256, CB = 448 };
static void no_rast(const g_mach *m, void *ctx) { (void)m; (void)ctx; }
static uint32_t rs = 0x2468ACE1;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5; return rs; }
static int64_t rr(int64_t lo, int64_t hi) { return lo + (int64_t)(rnd() % (uint32_t)(hi - lo + 1)); }

int main(int argc, char **argv) {
    static g_mach m;
    long kn, done = 0, bad = 0, clocks = 0, passes = 0;
    int n, f, i, sum, mx = 0, nw = 0, w0;
    if (argc < 3) { fprintf(stderr, "r3d_ge2xf <dir> N [K]\n"); return 2; }
    n = atoi(argv[2]); kn = argc > 3 ? atol(argv[3]) : 30000;
    for (i = 0; i < 1024; i++) r3f_sin[i] = (int16_t)lrint(sin(i * 2 * 3.14159265358979323846 / 1024) * 16384);
    e_assemble(); e_start = e_label("xf3"); e_real = 1;
    e_pad_program();
    w0 = e_start;
    for (i = w0, sum = 0; i < e_n; i++) { sum += e_pad[i]; nw++; if (e_pad[i] > mx) mx = e_pad[i]; }
    printf("the transform, three points a pass: %d words, the waits fixed in them %d clocks (the most on one: %d)\n", nw, sum, mx);
    for (f = 0; f < n; f++) {
        char p[600];
        uint8_t h[R3F_HDR];
        r3f_frame F;
        FILE *fp;
        long k;
        snprintf(p, sizeof p, "%s/f%03d.fin", argv[1], f);
        fp = fopen(p, "rb");
        if (!fp || fread(h, 1, R3F_HDR, fp) != R3F_HDR || r3f_frame_read(h, &F) < 0) { fprintf(stderr, "%s: not a frame\n", p); return 2; }
        fclose(fp);
        e_init(&m);
        m.rf[CB + 0] = F.cx; m.rf[CB + 1] = F.cy; m.rf[CB + 2] = F.cz; m.rf[CB + 3] = F.hs;
        m.rf[CB + 4] = r3f_sinq(F.yaw, F.yf); m.rf[CB + 5] = r3f_sinq(F.yaw + 256, F.yf);
        m.rf[CB + 6] = r3f_sinq(F.pitch, F.pf); m.rf[CB + 7] = r3f_sinq(F.pitch + 256, F.pf);
        m.rf[CB + 8] = F.curv; m.rf[CB + 9] = F.fall; m.rf[CB + 10] = (int64_t)F.fall_r0 * F.fall_r0 * 65536;
        if (!f) printf("  (the first frame: the reach %d cells, the height unit %d, the curve %d, the fall %d past %d cells)\n", F.far_, F.hs, F.curv, F.fall, F.fall_r0);
        for (k = 0; k < kn; k += 3) {
            int64_t in[3][3];
            r3f_v v[3];
            int q;
            for (q = 0; q < 3; q++) {            /* about the camera, to the reach and a little past; a few at it; heights 0 to the image's most */
                int64_t reach = (int64_t)(F.far_ + 24) * 256, sp = rr(0, 9) ? reach : 600;
                in[q][0] = F.cx + rr(-sp, sp); in[q][1] = F.cz + rr(-sp, sp); in[q][2] = rr(0, 7) ? rr(0, 4095) : rr(0, 65535);
                m.rf[PB + 16 * q] = in[q][0]; m.rf[PB + 16 * q + 1] = in[q][1]; m.rf[PB + 16 * q + 2] = in[q][2];
                r3f_xform(&F, in[q][0], in[q][1], in[q][2], &v[q]);
            }
            m.xa = PB; m.xb = CB; m.cycles = 0;
            e_run(&m, no_rast, NULL);
            clocks += m.cycles; passes++;
            for (q = 0; q < 3; q++, done++)
                if (m.rf[PB + 16 * q + 10] != v[q].cx || m.rf[PB + 16 * q + 12] != v[q].cy || m.rf[PB + 16 * q + 13] != v[q].cz) {
                    if (bad++ < 6)
                        printf("  f%03d point (%lld, %lld, %lld): the engine %lld, %lld, %lld; the specification %lld, %lld, %lld\n", f,
                               (long long)in[q][0], (long long)in[q][1], (long long)in[q][2],
                               (long long)m.rf[PB + 16 * q + 10], (long long)m.rf[PB + 16 * q + 12], (long long)m.rf[PB + 16 * q + 13],
                               (long long)v[q].cx, (long long)v[q].cy, (long long)v[q].cz);
                }
        }
    }
    printf("r3d_ge2xf: %d cameras, %ld points: %ld differ: %s\n", n, done, bad, bad ? "FAIL" : "the specification's cx, cy, cz");
    if (passes) printf("  %.1f clocks a pass of three: %.1f a point\n", (double)clocks / passes, (double)clocks / passes / 3);
    return bad != 0;
}
