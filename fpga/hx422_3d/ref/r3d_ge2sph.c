/* r3d_ge2sph.c -- the tree's walk's test of a node (emu/r3d_front.h: r3f_sphere: off the screen, across its edge,
 * wholly on it) as a program for the second geometry engine (emu/r3d_ge2.h), against the specification on the
 * very spheres a frame's walk tests (r3f_vismap, each one tapped), and its clocks by the engine's simulator, the
 * waits fixed in the program as the RTL runs it (docs/3d-core.md, "Once a frame, not once a band"). A
 * measurement: the words sit behind the core's program (E_PROG_EXTRA) and are in no .hex.
 *
 * The node at XA: its sides X0, X1, Z0, Z1 (cells x 256), its heights lo, hi, 2 mrg + 10; its state out at +7.
 * The frame's constants at XB (below). The rule's steps as the rule has them: no shift by one or fifteen.
 *
 *   r3d_ge2sph <world.r3w> <dir> N
 *   gcc -O2 -o r3d_ge2sph r3d_ge2sph.c -lm
 * Public domain (CC0). No warranty. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define N_(k)  XA_(k)
#define C_(k)  XB_(k)
/* the node's words */
enum { nX0, nX1, nZ0, nZ1, nLO, nHI, nMRG, nST, nDX0, nDX1, nDZ0, nDZ1, nNX, nNZ, nS0, nS1, nS2, nS3, nQX, nQZ, nD2F, nD2N, nTF, nTN, nYLO, nYHI,
       nT1, nT2, nT3, nT4, nT5, nT6, nT7, nMX, nMZ, nMY, nEX, nEZ, nE, nEH, nRA, nBIG, nSM, nR, nVX, nZ1R, nVY, nVZ, nA, nB, nC, nD, nR1, nR2,
       nU, nW, nP, nQ, nO0, nO1, nO2, nO3, nO4, nI0, nI1, nI2, nI3, nI4 };
/* the frame's */
enum { cCX, cCZ, cCY, cHS, cSY, cCYAW, cSP, cCP, cCURV, cFALL, cFR2, cF, c121, c97, cS121, cS97, cK1, cNK1, cK2, cNK2, cZN, c92682, c27146, cTWO };
#define S_ALU(o, a, b, cl, d)  EA(o, a, b, SH0, cl, d, NOF)
#define S_MUL(a, b, sh, d)     EM(E_MUL, a, b, sh, 0, PA_NO, CL_NO, d, NOF)
#define S_MULN(a, b)           EM(E_MUL, a, b, SH0, 0, PA_NO, CL_NO, NOW, NOF)
#define S_CH(o, a, b, sh, d)   EM(o, a, b, sh, 0, PA_NO, CL_NO, d, NOF)
#define E_PROG_EXTRA                                                                                 \
    EL("sph"),                                                                                       \
    S_ALU(E_SUB, N_(nX0), C_(cCX), CL_NO, N_(nDX0)), S_ALU(E_SUB, N_(nX1), C_(cCX), CL_NO, N_(nDX1)), \
    S_ALU(E_SUB, N_(nZ0), C_(cCZ), CL_NO, N_(nDZ0)), S_ALU(E_SUB, N_(nZ1), C_(cCZ), CL_NO, N_(nDZ1)), \
    S_MUL(N_(nLO), C_(cHS), SH0, N_(nYLO)), S_MUL(N_(nHI), C_(cHS), SH0, N_(nYHI)),                  \
    /* the nearest point, the squares: the farthest's and the nearest's distances squared */       \
    S_ALU(E_MIN, N_(nDX1), R_(K0), CL_NO, N_(nT1)), S_ALU(E_MIN, N_(nDZ1), R_(K0), CL_NO, N_(nT2)),  \
    S_MUL(N_(nDX0), N_(nDX0), SH0, N_(nS0)), S_MUL(N_(nDX1), N_(nDX1), SH0, N_(nS1)),                \
    S_MUL(N_(nDZ0), N_(nDZ0), SH0, N_(nS2)), S_MUL(N_(nDZ1), N_(nDZ1), SH0, N_(nS3)),                \
    S_ALU(E_MAX, N_(nDX0), N_(nT1), CL_NO, N_(nNX)), S_ALU(E_MAX, N_(nDZ0), N_(nT2), CL_NO, N_(nNZ)), \
    S_ALU(E_ADD, N_(nDX0), N_(nDX1), CL_NO, N_(nMX)), S_ALU(E_ADD, N_(nDZ0), N_(nDZ1), CL_NO, N_(nMZ)), \
    S_ALU(E_SUB, N_(nDX1), N_(nDX0), CL_NO, N_(nEX)), S_ALU(E_SUB, N_(nDZ1), N_(nDZ0), CL_NO, N_(nEZ)), \
    S_ALU(E_SUB, N_(nYLO), C_(cCY), CL_NO, N_(nYLO)), S_ALU(E_SUB, N_(nYHI), C_(cCY), CL_NO, N_(nYHI)), \
    S_MULN(N_(nNX), N_(nNX)), S_CH(E_MAD, N_(nNZ), N_(nNZ), SH0, N_(nD2N)),                          \
    S_ALU(E_MAX, N_(nS0), N_(nS1), CL_NO, N_(nQX)), S_ALU(E_MAX, N_(nS2), N_(nS3), CL_NO, N_(nQZ)),  \
    S_ALU(E_MAX, N_(nEX), N_(nEZ), CL_NO, N_(nE)),                                                   \
    /* the turn of twice the middle's x and z meanwhile */                                         \
    S_MULN(N_(nMX), C_(cCYAW)), S_CH(E_MSU, N_(nMZ), C_(cSY), SH14, N_(nVX)),                        \
    S_ALU(E_ADD, N_(nQX), N_(nQZ), CL_NO, N_(nD2F)),                                                 \
    S_MULN(N_(nMX), C_(cSY)), S_CH(E_MAD, N_(nMZ), C_(cCYAW), SH14, N_(nZ1R)),                       \
    S_ALU(E_SUB, N_(nD2N), C_(cFR2), CL_GE0, N_(nTN)),                                               \
    S_MUL(N_(nE), C_(c92682), SH16, N_(nRA)), S_MUL(N_(nD2N), C_(cCURV), SH24, N_(nT5)),             \
    S_ALU(E_SUB, N_(nD2F), C_(cFR2), CL_GE0, N_(nTF)),                                               \
    S_MUL(N_(nD2F), C_(cCURV), SH24, N_(nT3)), S_MUL(N_(nTN), C_(cFALL), SH24, N_(nT6)),             \
    S_MUL(N_(nTF), C_(cFALL), SH24, N_(nT4)),                                                        \
    S_ALU(E_ADD, N_(nRA), C_(cTWO), CL_NO, N_(nRA)),                                                 \
    S_ALU(E_SUB, N_(nYHI), N_(nT5), CL_NO, N_(nYHI)), S_ALU(E_SUB, N_(nYLO), N_(nT3), CL_NO, N_(nYLO)), \
    S_ALU(E_SUB, N_(nYHI), N_(nT6), CL_NO, N_(nYHI)), S_ALU(E_SUB, N_(nYLO), N_(nT4), CL_NO, N_(nYLO)), \
    S_ALU(E_ADD, N_(nYLO), N_(nYHI), CL_NO, N_(nMY)), S_ALU(E_SUB, N_(nYHI), N_(nYLO), CL_NO, N_(nEH)), \
    /* twice the radius; the turn's other half */                                                  \
    S_ALU(E_MIN, N_(nRA), N_(nEH), CL_NO, N_(nSM)), S_ALU(E_MAX, N_(nRA), N_(nEH), CL_NO, N_(nBIG)), \
    S_MULN(N_(nMY), C_(cCP)), S_CH(E_MAD, N_(nZ1R), C_(cSP), SH14, N_(nVY)),                         \
    S_ALU(E_ADD, N_(nBIG), N_(nMRG), CL_NO, N_(nBIG)),                                               \
    S_MULN(N_(nZ1R), C_(cCP)), S_CH(E_MSU, N_(nMY), C_(cSP), SH14, N_(nVZ)),                         \
    S_MUL(N_(nSM), C_(c27146), SH16, N_(nT7)),                                                       \
    S_MUL(N_(nVX), C_(cF), SH0, N_(nA)),                                                             \
    S_ALU(E_ADD, N_(nBIG), N_(nT7), CL_NO, N_(nR)),                                                  \
    S_MUL(N_(nVY), C_(cF), SH0, N_(nC)), S_MUL(N_(nVZ), C_(c121), SH0, N_(nB)), S_MUL(N_(nVZ), C_(c97), SH0, N_(nD)), \
    S_MUL(N_(nR), C_(cS121), SH0, N_(nR1)), S_MUL(N_(nR), C_(cS97), SH0, N_(nR2)),                   \
    /* the middle's values against the sides, less and plus the radius's */                        \
    S_ALU(E_ADD, N_(nVZ), N_(nR), CL_NO, N_(nO0)), S_ALU(E_SUB, N_(nVZ), N_(nR), CL_NO, N_(nI0)),    \
    S_ALU(E_SUB, N_(nA), N_(nB), CL_NO, N_(nU)), S_ALU(E_ADD, N_(nA), N_(nB), CL_NO, N_(nW)),        \
    S_ALU(E_SUB, N_(nC), N_(nD), CL_NO, N_(nP)), S_ALU(E_ADD, N_(nC), N_(nD), CL_NO, N_(nQ)),        \
    S_ALU(E_SUB, N_(nU), N_(nR1), CL_NO, N_(nO1)), S_ALU(E_ADD, N_(nW), N_(nR1), CL_NO, N_(nO2)),    \
    S_ALU(E_SUB, N_(nP), N_(nR2), CL_NO, N_(nO3)), S_ALU(E_ADD, N_(nQ), N_(nR2), CL_NO, N_(nO4)),    \
    S_ALU(E_ADD, N_(nU), N_(nR1), CL_NO, N_(nI1)), S_ALU(E_SUB, N_(nW), N_(nR1), CL_NO, N_(nI2)),    \
    S_ALU(E_ADD, N_(nP), N_(nR2), CL_NO, N_(nI3)), S_ALU(E_SUB, N_(nQ), N_(nR2), CL_NO, N_(nI4)),    \
    EB(C_LT, N_(nO0), C_(cZN), "sph_o"), EB(C_LT, C_(cK1), N_(nO1), "sph_o"), EB(C_LT, N_(nO2), C_(cNK1), "sph_o"), \
    EB(C_LT, C_(cK2), N_(nO3), "sph_o"), EB(C_LT, N_(nO4), C_(cNK2), "sph_o"),                       \
    EB(C_LT, N_(nI0), C_(cZN), "sph_a"), EB(C_LT, C_(cK1), N_(nI1), "sph_a"), EB(C_LT, N_(nI2), C_(cNK1), "sph_a"), \
    EB(C_LT, C_(cK2), N_(nI3), "sph_a"), EB(C_LT, N_(nI4), C_(cNK2), "sph_a"),                       \
    S_ALU(E_LDA, C_(cTWO), R_(K0), CL_NO, N_(nST)), EOP(E_DONE),                                     \
    EL("sph_a"), S_ALU(E_LDA, R_(K1), R_(K0), CL_NO, N_(nST)), EOP(E_DONE),                          \
    EL("sph_o"), S_ALU(E_LDA, R_(K0), R_(K0), CL_NO, N_(nST)), EOP(E_DONE),
#include "../../../emu/r3d_ge2.h"
#define R3F_BRK 0
#include "../../../emu/r3d_front.h"

enum { NBASE = 128, CBASE = 448 };
static void no_rast(const g_mach *m, void *ctx) { (void)m; (void)ctx; }
static g_mach mach;
static long tested, bad, clocks, by[3], cby[3];
static void tap(const r3f_frame *F, int X0, int X1, int Z0, int Z1, int lo, int hi, int mrg, int st) {
    g_mach *m = &mach;
    (void)F;
    m->rf[NBASE + nX0] = (int64_t)X0 * 256; m->rf[NBASE + nX1] = (int64_t)X1 * 256; m->rf[NBASE + nZ0] = (int64_t)Z0 * 256; m->rf[NBASE + nZ1] = (int64_t)Z1 * 256;
    m->rf[NBASE + nLO] = lo; m->rf[NBASE + nHI] = hi; m->rf[NBASE + nMRG] = 2 * mrg + 10; m->rf[NBASE + nST] = -1;
    m->xa = NBASE; m->xb = CBASE; m->cycles = 0;
    e_run(m, no_rast, NULL);
    tested++; clocks += m->cycles; by[st]++; cby[st] += m->cycles;
    if (m->rf[NBASE + nST] != st && bad++ < 6)
        printf("  the node [%d, %d] x [%d, %d], %d..%d, +%d: the engine %lld, the specification %d\n", X0, X1, Z0, Z1, lo, hi, mrg, (long long)m->rf[NBASE + nST], st);
}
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

int main(int argc, char **argv) {
    uint32_t wl, fl;
    uint8_t *wb, *fb;
    r3f_world W;
    int n, f, i, sum = 0, mx = 0, nw = 0;
    if (argc < 4) { fprintf(stderr, "r3d_ge2sph <world.r3w> <dir> N\n"); return 2; }
    wb = slurp(argv[1], &wl);
    if (!wb || r3f_world_open(wb, wl, &W)) { fprintf(stderr, "%s: not a world's image\n", argv[1]); return 2; }
    n = atoi(argv[3]);
    for (i = 0; i < 1024; i++) r3f_sin[i] = (int16_t)lrint(sin(i * 2 * 3.14159265358979323846 / 1024) * 16384);
    e_assemble(); e_start = e_label("sph"); e_real = 1;
    e_pad_program();
    for (i = e_start; i < e_n; i++) { sum += e_pad[i]; nw++; if (e_pad[i] > mx) mx = e_pad[i]; }
    printf("the sphere's test: %d words, the waits fixed in them %d clocks (the most on one: %d)\n", nw, sum, mx);
    r3f_sphere_tap = tap;
    for (f = 0; f < n; f++) {
        char p[600];
        r3f_frame F;
        g_mach *m = &mach;
        int64_t fc;
        snprintf(p, sizeof p, "%s/f%03d.fin", argv[2], f);
        fb = slurp(p, &fl);
        if (!fb || fl < R3F_HDR || r3f_frame_read(fb, &F) < 0) { fprintf(stderr, "%s: not a frame\n", p); return 2; }
        F.cull = 2; F.y0 = 0; F.y1 = 192;
        fc = F.focal;
        e_init(m);
        m->rf[CBASE + cCX] = F.cx; m->rf[CBASE + cCZ] = F.cz; m->rf[CBASE + cCY] = F.cy; m->rf[CBASE + cHS] = F.hs;
        m->rf[CBASE + cSY] = r3f_sinq(F.yaw, F.yf); m->rf[CBASE + cCYAW] = r3f_sinq(F.yaw + 256, F.yf);
        m->rf[CBASE + cSP] = r3f_sinq(F.pitch, F.pf); m->rf[CBASE + cCP] = r3f_sinq(F.pitch + 256, F.pf);
        m->rf[CBASE + cCURV] = F.curv; m->rf[CBASE + cFALL] = F.fall; m->rf[CBASE + cFR2] = (int64_t)F.fall_r0 * F.fall_r0 * 65536;
        m->rf[CBASE + cF] = fc; m->rf[CBASE + c121] = 121; m->rf[CBASE + c97] = 97;
        m->rf[CBASE + cS121] = r3f_isqrt(fc * fc + 121 * 121) + 1; m->rf[CBASE + cS97] = r3f_isqrt(fc * fc + 97 * 97) + 1;
        m->rf[CBASE + cK1] = 2 * 64 * (fc + 121); m->rf[CBASE + cNK1] = -2 * 64 * (fc + 121);
        m->rf[CBASE + cK2] = 2 * 64 * (fc + 97); m->rf[CBASE + cNK2] = -2 * 64 * (fc + 97);
        m->rf[CBASE + cZN] = 2 * (F.znear - 64); m->rf[CBASE + c92682] = 92682; m->rf[CBASE + c27146] = 27146; m->rf[CBASE + cTWO] = 2;
        r3f_vismap(&W, &F);                              /* the frame's walk: each sphere it tests, tapped */
        free((void *)F.vis);
        free(fb);
    }
    printf("r3d_ge2sph: %s, %d frames, %ld spheres (%.0f a frame): %ld differ: %s\n", argv[2], n, tested, (double)tested / n, bad, bad ? "FAIL" : "the specification's states");
    if (tested) printf("  %.1f clocks a sphere (off the screen %.1f, %ld of them; across its edge %.1f, %ld; wholly on it %.1f, %ld): %.2f ms a frame\n",
                       (double)clocks / tested, by[0] ? (double)cby[0] / by[0] : 0, by[0], by[1] ? (double)cby[1] / by[1] : 0, by[1], by[2] ? (double)cby[2] / by[2] : 0, by[2],
                       (double)clocks / n / 96000.0);
    return bad != 0;
}
