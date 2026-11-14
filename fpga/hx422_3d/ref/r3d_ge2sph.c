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

#include "../../../emu/r3d_ge2.h"
#define R3F_BRK 0
#include "../../../emu/r3d_front.h"


static void no_rast(const g_mach *m, void *ctx) { (void)m; (void)ctx; }
static g_mach mach;
static long tested, bad, clocks, by[3], cby[3];
static void tap(const r3f_frame *F, int X0, int X1, int Z0, int Z1, int lo, int hi, int mrg, int st) {
    g_mach *m = &mach;
    (void)F;
    m->rf[SPH_NB + nX0] = (int64_t)X0 * 256; m->rf[SPH_NB + nX1] = (int64_t)X1 * 256; m->rf[SPH_NB + nZ0] = (int64_t)Z0 * 256; m->rf[SPH_NB + nZ1] = (int64_t)Z1 * 256;
    m->rf[SPH_NB + nLO] = lo; m->rf[SPH_NB + nHI] = hi; m->rf[SPH_NB + nMRG] = 2 * mrg + 10;
    m->xa = SPH_NB; m->xb = SPH_CB; m->cycles = 0;
    e_run(m, no_rast, NULL);
    tested++; clocks += m->cycles; by[st]++; cby[st] += m->cycles;
    if ((int)m->out[O_F] != st && bad++ < 6)
        printf("  the node [%d, %d] x [%d, %d], %d..%d, +%d: the engine %lld, the specification %d\n", X0, X1, Z0, Z1, lo, hi, mrg, (long long)m->out[O_F], st);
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
        m->rf[SPH_CB + cCX] = F.cx; m->rf[SPH_CB + cCZ] = F.cz; m->rf[SPH_CB + cCY] = F.cy; m->rf[SPH_CB + cHS] = F.hs;
        m->rf[SPH_CB + cSY] = r3f_sinq(F.yaw, F.yf); m->rf[SPH_CB + cCYAW] = r3f_sinq(F.yaw + 256, F.yf);
        m->rf[SPH_CB + cSP] = r3f_sinq(F.pitch, F.pf); m->rf[SPH_CB + cCP] = r3f_sinq(F.pitch + 256, F.pf);
        m->rf[SPH_CB + cCURV] = F.curv; m->rf[SPH_CB + cFALL] = F.fall; m->rf[SPH_CB + cFR2] = (int64_t)F.fall_r0 * F.fall_r0 * 65536;
        m->rf[SPH_CB + cF] = fc; m->rf[SPH_CB + c121] = 121; m->rf[SPH_CB + c97] = 97;
        m->rf[SPH_CB + cS121] = r3f_isqrt(fc * fc + 121 * 121) + 1; m->rf[SPH_CB + cS97] = r3f_isqrt(fc * fc + 97 * 97) + 1;
        m->rf[SPH_CB + cK1] = 2 * 64 * (fc + 121); m->rf[SPH_CB + cNK1] = -2 * 64 * (fc + 121);
        m->rf[SPH_CB + cK2] = 2 * 64 * (fc + 97); m->rf[SPH_CB + cNK2] = -2 * 64 * (fc + 97);
        m->rf[SPH_CB + cZN] = 2 * (F.znear - 64); m->rf[SPH_CB + c92682] = 92682; m->rf[SPH_CB + c27146] = 27146; m->rf[SPH_CB + cTWO] = 2;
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
