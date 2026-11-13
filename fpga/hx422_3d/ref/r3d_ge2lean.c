/* r3d_ge2lean.c -- the first pass by programs of its own (docs/3d-core.md, "More levers"): in the two passes
 * (lists of pointers by band), the first only has to say whether a thing draws and in which rows; the second
 * sets it up in each of its bands. Two programs for the second geometry engine (emu/r3d_ge2.h) that say just
 * that: a call's (its corners in front; one behind the near plane goes to the engine's own slow path) and a
 * scaled stamp's, each the engine's own program less what only the raster wants (its fields, the planes, the
 * lights, the texel steps, the trunk's columns), the facing test first.
 *
 * On the calls a frame's walk as a tree makes (r3f_ground_tree, from the .fin's camera and the world's image),
 * the whole screen as the band: the lean program's answer must be the full program's, each call: draws or not,
 * and the same first and last row (the raster's PY0, PY1). And the clocks of each, by the simulator, the waits
 * fixed in the programs.
 *
 *   r3d_ge2lean <world.r3w> <dir> N
 *   gcc -O2 -o r3d_ge2lean r3d_ge2lean.c -lm
 * Public domain (CC0). No warranty. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* the answer: it draws: HOLD written 1, its rows in TPY0, TPY1 (the lists' writer's strobe); it doesn't: nothing
   written, the program just ends */
#define L_YES  EA(E_LDA, R_(K1), R_(K0), SH0, CL_NO, R_(HOLD), NOF), EOP(E_DONE)
#define L_NO   EOP(E_DONE)
#define E_PROG_EXTRA                                                                                 \
    /* ---- a call: does it draw, and in which rows ---- */                                        \
    EL("ltri"),                                                                                      \
    ELDX(2, R_(B0)), ELDX(0, R_(B1)), ELDX(1, R_(B2)),                                               \
    EB(C_EQ, R_(W0 + 2), R_(K0), "slow"), EB(C_EQ, R_(W0 + 5), R_(K0), "slow"), EB(C_EQ, R_(W0 + 8), R_(K0), "slow"), \
    EB(C_EQ, R_(W0 + 1), R_(K0), "lm0"),                                                             \
    EL("lh0"),                                                                                       \
    EB(C_EQ, R_(W0 + 4), R_(K0), "lm1"),                                                             \
    EL("lh1"),                                                                                       \
    EB(C_EQ, R_(W0 + 7), R_(K0), "lm2"),                                                             \
    EL("lh2"),                                                                                       \
    /* facing away or a sliver first (D's six products), the bounds while they are on their way */ \
    EM(E_MUL, XA_(3), XB_(4), SH0, 0, PA_NO, CL_NO, NOW, NOF), EM(E_MSU, XA_(3), XQ_(4), SH0, 0, PA_NO, CL_NO, NOW, NOF), \
    EM(E_MSU, XQ_(3), XB_(4), SH0, 0, PA_NO, CL_NO, NOW, NOF), EM(E_MSU, XB_(3), XA_(4), SH0, 0, PA_NO, CL_NO, NOW, NOF), \
    EM(E_MAD, XB_(3), XQ_(4), SH0, 0, PA_NO, CL_NO, NOW, NOF), EM(E_MAD, XQ_(3), XA_(4), SH0, 0, PA_NO, CL_NO, R_(DD), NOF), \
    EA(E_MIN, XQ_(4), XA_(4), SH0, CL_NO, R_(MNY), NOF), EA(E_MAX, XQ_(4), XA_(4), SH0, CL_NO, R_(MXY), NOF), \
    EA(E_MIN, XQ_(3), XA_(3), SH0, CL_NO, R_(MNX), NOF), EA(E_MAX, XQ_(3), XA_(3), SH0, CL_NO, R_(MXX), NOF), \
    EA(E_MIN, R_(MNY), XB_(4), SH0, CL_NO, R_(MNY), NOF), EA(E_MAX, R_(MXY), XB_(4), SH0, CL_NO, R_(MXY), NOF), \
    EA(E_MIN, R_(MNX), XB_(3), SH0, CL_NO, R_(MNX), NOF), EA(E_MAX, R_(MXX), XB_(3), SH0, CL_NO, R_(MXX), NOF), \
    EB(C_LT, R_(DD), R_(K16), "lno"),                                                                \
    EA(E_ADD, R_(MNX), R_(K7), SH4, CL_GE0, R_(TPX0), NOF), EA(E_SUB, R_(MXX), R_(K8), SH4, CL_LE239, R_(TPX1), NOF), \
    EA(E_ADD, R_(MNY), R_(K7), SH4, CL_GE0, R_(TPY0), NOF), EA(E_SUB, R_(MXY), R_(K8), SH4, CL_LE191, R_(TPY1), NOF), \
    EB(C_LT, R_(MNX), R_(KGN), "lno"), EB(C_LT, R_(KG), R_(MXX), "lno"),                             \
    EB(C_LT, R_(MNY), R_(KGN), "lno"), EB(C_LT, R_(KG), R_(MXY), "lno"),                             \
    EB(C_LT, R_(TPX1), R_(TPX0), "lno"), EB(C_LT, R_(TPY1), R_(TPY0), "lno"),                        \
    L_YES,                                                                                           \
    EL("lno"), L_NO,                                                                                 \
    EL("lm0"), PROJ(XQ_, DZ1, DW1, DW2), EB(C_AL, R_(K0), R_(K0), "lh0"),                            \
    EL("lm1"), PROJ(XA_, DZ2, NA, NB),   EB(C_AL, R_(K0), R_(K0), "lh1"),                            \
    EL("lm2"), PROJ(XB_, QA, QB, NQ),    EB(C_AL, R_(K0), R_(K0), "lh2"),                            \
    /* ---- a scaled stamp: the same ---- */                                                       \
    EL("lstamp"),                                                                                    \
    ER(R_(P0 + 8), R_(RD), NOF), ER(R_(P0 + 2), R_(RT), NOF),                /* recip30 of the crown's depth, of the tip's */ \
    MULQ(R_(SKH), R_(SS), R_(DZ1)), MULQ(R_(SKW), R_(AA), R_(DZ2)),          /* KH ht8, KW w8 */    \
    MULQ(R_(P0 + 1), R_(F16), R_(DW2)), MULQ(R_(P0), R_(F16), R_(DW1)),      /* cy f16, cx f16 */    \
    EM(E_MUL, R_(RD), R_(F16X), SH30, 0, PA_NO, CL_NO, R_(T16), NOF),        /* pixels a cell, 16ths */ \
    EM(E_MUL, R_(DW2), R_(RT), SH30, 0, PA_Y, CL_KS, R_(MNY), NOF),          /* the tip's y, x */    \
    EM(E_MUL, R_(DW1), R_(RT), SH30, 0, PA_X, CL_KS, R_(P0 + 3), NOF),                               \
    EM(E_MUL, R_(DZ1), R_(T16), SH24, 1, PA_NO, CL_LE255, R_(DY2), NOF),     /* its rows, its columns */ \
    EM(E_MUL, R_(DZ2), R_(T16), SH24, 1, PA_NO, CL_LE255, R_(DX2), NOF),                             \
    EA(E_ADD, R_(MNY), R_(K8), SH4, CL_NO, R_(QA), NOF),                     /* its first row */     \
    EA(E_LDA, R_(P0 + 3), R_(K0), SH4, CL_NO, R_(TPX0), NOF),                /* the tip's column, the one before it */ \
    EA(E_ADD, R_(P0 + 3), R_(KN16), SH4, CL_NO, R_(NA), NOF),                                        \
    EB(C_LT, R_(Y31), R_(QA), "lno"),                                        /* under the screen */  \
    EA(E_SUB, R_(QA), R_(K1), SH0, CL_NO, R_(NQ), NOF),                                              \
    EB(C_LT, R_(DY2), R_(K1), "lno"),                                                                \
    EB(C_LT, R_(DX2), R_(K1), "lno"),                                                                \
    EM(E_MUL, R_(DX2), R_(SACQ), SH0, 0, PA_NO, CL_NO, NOW, NOF),            /* columns x the tip's place + a half */ \
    EM(E_MSU, R_(K1), R_(KN32768), SH16, 0, PA_NO, CL_NO, R_(QB), NOF),                              \
    EA(E_ADD, R_(NQ), R_(DY2), SH0, CL_NO, R_(NB), NOF),                     /* its last row (the crown's) */ \
    EA(E_ADD, R_(NA), R_(DX2), SH0, CL_NO, R_(MXX), NOF),                                            \
    EB(C_BC, R_(FF), R_(2), "lst_px"),                                       /* the trunk: its foot's row, no more */ \
    EB(C_LT, R_(DY2), R_(E_K5), "lst_px"),                                                           \
    EB(C_LT, R_(P0 + 14), R_(K256), "lst_px"),                                                       \
    ER(R_(P0 + 14), R_(RT), NOF),                                                                    \
    MULQ(R_(P0 + 13), R_(F16), R_(DW2)),                                                             \
    EM(E_MUL, R_(DW2), R_(RT), SH30, 0, PA_Y, CL_KS, R_(P0 + 16), NOF),                              \
    EA(E_SUB, R_(P0 + 16), R_(K8), SH4, CL_NO, R_(TPX1), NOF),                                       \
    EA(E_MAX, R_(TPX1), R_(NB), SH0, CL_NO, R_(NB), NOF),                                            \
    EL("lst_px"),                                                                                    \
    EB(C_LT, R_(NB), R_(Y0), "lno"),                                         /* over the screen */   \
    EA(E_SUB, R_(TPX0), R_(QB), SH0, CL_GE0, R_(MNX), NOF),                  /* its first column on the screen, its last */ \
    EA(E_SUB, R_(MXX), R_(QB), SH0, CL_LE239, R_(DD), NOF),                                          \
    EA(E_LDA, R_(QA), R_(K0), SH0, CL_GE0, R_(TPY0), NOF), EA(E_LDA, R_(NB), R_(K0), SH0, CL_LE191, R_(TPY1), NOF), \
    EB(C_LT, R_(DD), R_(MNX), "lno"),                                        /* off the screen's sides */ \
    L_YES,
#include "../../../emu/r3d_ge2.h"
#define R3F_BRK 0
#include "../../../emu/r3d_front.h"

static uint8_t *slurp(const char *p, uint32_t *n) {
    FILE *f = fopen(p, "rb");
    uint8_t *b;
    long l;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); l = ftell(f); fseek(f, 0, SEEK_SET);
    b = (uint8_t *)malloc((size_t)l + 1);
    if (fread(b, 1, (size_t)l, f) != (size_t)l) { fclose(f); free(b); return NULL; }
    fclose(f);
    *n = (uint32_t)l;
    return b;
}
typedef struct { int n, y0, y1; } rows;
static void cap(const g_mach *m, void *ctx) {
    rows *r = (rows *)ctx;
    int a = (int)m->out[O_PY0], b = (int)m->out[O_PY1];
    if (!r->n || a < r->y0) r->y0 = a;
    if (!r->n || b > r->y1) r->y1 = b;
    r->n++;
}

int main(int argc, char **argv) {
    static g_mach mf, ml;
    static const char *nm[3] = { "the ground and the rest", "the trees' triangles", "the stamps" };
    uint32_t wl, fl;
    uint8_t *wb, *fb;
    r3f_world W;
    int n, f, k, l_tri, l_st, sum = 0, nw = 0, i0;
    long bad = 0, shown = 0;
    double K[3] = { 0, 0, 0 }, D[3] = { 0, 0, 0 }, CF[3] = { 0, 0, 0 }, CL[3] = { 0, 0, 0 }, cut = 0, bf = 0, bl = 0;
    if (argc < 4) { fprintf(stderr, "r3d_ge2lean <world.r3w> <dir> N\n"); return 2; }
    wb = slurp(argv[1], &wl);
    if (!wb || r3f_world_open(wb, wl, &W)) { fprintf(stderr, "%s: not a world's image\n", argv[1]); return 2; }
    n = atoi(argv[3]);
    e_assemble();
    l_tri = e_label("ltri"); l_st = e_label("lstamp");
    e_extra[0] = l_tri; e_extra[1] = l_st; e_nextra = 2;
    e_real = 1;
    e_pad_program();
    i0 = l_tri;
    for (k = i0; k < e_n; k++) { sum += e_pad[k]; nw++; }
    printf("the lean programs: %d words (a call's %d, a stamp's %d), the waits fixed in them %d clocks\n", nw, l_st - l_tri, e_n - l_st, sum);
    for (f = 0; f < n; f++) {
        char p[600];
        r3f_frame F;
        r3f_out o = { NULL, 0, 0 };
        long done = 0;
        snprintf(p, sizeof p, "%s/f%03d.fin", argv[2], f);
        fb = slurp(p, &fl);
        if (!fb || fl < R3F_HDR || r3f_frame_read(fb, &F) < 0) { fprintf(stderr, "%s: not a frame\n", p); return 2; }
        r3f_ground_tree(&W, &F, &o);                     /* the first pass's calls */
        e_init(&mf); e_init(&ml);
        g_load_frame(&mf, (int)r3f_le(fb + 172, 4) * 16, 0); g_load_frame(&ml, (int)r3f_le(fb + 172, 4) * 16, 0);
        while (done < (long)o.n) {
            long c = (long)o.n - done > 16000 ? 16000 : (long)o.n - done, i;
            uint8_t *sc = (uint8_t *)calloc(1, R3B_HDR + R3F_LEN + (size_t)c * R3V_REC + 1), *v2;
            uint32_t vl;
            memcpy(sc, "R3F1", 4);
            memcpy(sc + R3B_HDR + R3F_LEN, o.p + (size_t)done * R3V_REC, (size_t)c * R3V_REC);
            sc[4] = (uint8_t)c; sc[5] = (uint8_t)(c >> 8);
            if (r3v_to_v2(sc, R3B_HDR + R3F_LEN + (uint32_t)c * R3V_REC, &v2, &vl)) { fprintf(stderr, "r3d_ge2lean: a scene's vertices past 65,535\n"); return 2; }
            g_load_band(&mf, 0, 191); g_load_band(&ml, 0, 191);
            for (i = 0; i < c; i++) {
                const uint8_t *r = o.p + (size_t)(done + i) * R3V_REC;
                int kd = (r[1] & 0x80) ? 2 : ((r[7] >> 4) == fb[348] || (r[7] >> 4) == fb[349] || (r[7] >> 4) == fb[350]) ? 1 : 0;
                rows rf = { 0, 0, 0 }, rl = { 0, 0, 0 };
                int ld, ly0, ly1, slow;
                g_load_call(&mf, v2, r3v2_call(v2, (uint32_t)i));
                mf.cycles = 0; e_start = -1;
                e_run(&mf, cap, &rf);
                g_load_call(&ml, v2, r3v2_call(v2, (uint32_t)i));
                slow = kd != 2 && ml.rf[W0 + 2] + ml.rf[W0 + 5] + ml.rf[W0 + 8] != 3;
                ml.cycles = 0; e_start = kd == 2 ? l_st : l_tri;
                ml.rf[HOLD] = 0;
                e_run(&ml, cap, &rl);
                if (slow) { ld = rl.n > 0; ly0 = rl.y0; ly1 = rl.y1; cut++; }   /* (a corner behind the near plane: the engine's own path, its RASTs) */
                else { ld = (int)ml.rf[HOLD]; ly0 = (int)ml.rf[TPY0]; ly1 = (int)ml.rf[TPY1]; }
                if (ld != (rf.n > 0) || (ld && (ly0 != rf.y0 || ly1 != rf.y1))) {
                    bad++;
                    if (shown++ < 8) printf("  f%03d call %ld (%s): the full program %s rows %d-%d; the lean %d rows %d-%d\n", f, done + i, nm[kd], rf.n ? "draws" : "doesn't draw", rf.y0, rf.y1, ld, ly0, ly1);
                }
                K[kd]++; D[kd] += rf.n > 0; CF[kd] += mf.cycles; CL[kd] += ml.cycles;
                if (rf.n > 0) bf += (rf.y1 >> 4) - (rf.y0 >> 4) + 1;
                if (ld > 0) bl += (ly1 >> 4) - (ly0 >> 4) + 1;
            }
            free(sc); free(v2);
            done += c;
        }
        free(o.p); free(fb);
    }
    if (!n) return 2;
    printf("r3d_ge2lean: %s, %d frames: %ld calls differ: %s\n", argv[2], n, bad, bad ? "FAIL" : "the lean programs' answers are the full programs', each call: draws or not, and its rows");
    for (k = 0; k < 3; k++)
        if (K[k]) printf("  %-24s %6.0f calls a frame (%5.0f draw): the full program %5.1f clocks each, %5.2f ms; the lean %5.1f, %5.2f ms\n",
                         nm[k], K[k] / n, D[k] / n, CF[k] / K[k], CF[k] / n / 96000.0, CL[k] / K[k], CL[k] / n / 96000.0);
    printf("  the first pass, a frame: the full programs %.2f ms, the lean %.2f ms; %.0f calls with a corner behind the near plane; the lists' entries (a band each) %.0f, the full programs' rows' %.0f\n",
           (CF[0] + CF[1] + CF[2]) / n / 96000.0, (CL[0] + CL[1] + CL[2]) / n / 96000.0, cut / n, bl / n, bf / n);
    return bad != 0;
}
