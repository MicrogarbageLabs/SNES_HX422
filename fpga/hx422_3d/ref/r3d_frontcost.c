/* r3d_frontcost.c -- what a frame of the front end's calls costs the geometry engine as built (docs/3d-core.md,
 * step 3b): each band's calls from the model's .fin (r3d_ref -tinpack -frontdump: the calls the front end makes
 * for the band, its tiles culled) run through the engine's simulator on the core's program (emu/r3d_geo.h), the
 * 64-entry cache as built; the clocks are the simulator's. The raster isn't in it (a triangle handed over
 * costs the engine nothing more here), nor the front end's own work (the reading, the decode, the transform).
 *
 *   r3d_frontcost <dir> N [-p]      (-p: the clocks by the program's labels)
 *   gcc -O2 -o r3d_frontcost r3d_frontcost.c
 * Public domain (CC0). No warranty. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../../emu/r3d_geo.h"

static long ndraw;
static void count_draw(const g_mach *m, void *ctx) { (void)m; (void)ctx; ndraw++; }

static long le(const uint8_t *p, int n) { long v = 0; int i; for (i = 0; i < n; i++) v |= (long)p[i] << (8 * i); return v; }

int main(int argc, char **argv) {
    static g_mach m;
    int n, f;
    double tc = 0, tk = 0, td = 0, worst = 0, thit = 0, tmiss = 0, tpc = 0, tpk = 0, tpd = 0, tst = 0, tsc = 0, tsd = 0;
    if (argc < 3) { fprintf(stderr, "r3d_frontcost <dir> N\n"); return 2; }
    n = atoi(argv[2]);
    for (f = 0; f < n; f++) {
        char p[600];
        FILE *fp;
        long l, all, nb, b, cyc = 0, calls = 0, pcyc = 0, pcalls = 0, pdraw = 0, nst = 0, scyc = 0, sdraw = 0;
        uint8_t *fb;
        const uint8_t *cnt, *mc;
        snprintf(p, sizeof p, "%s/f%03d.fin", argv[1], f);
        fp = fopen(p, "rb");
        if (!fp) { fprintf(stderr, "%s: not there\n", p); return 2; }
        fseek(fp, 0, SEEK_END); l = ftell(fp); fseek(fp, 0, SEEK_SET);
        fb = (uint8_t *)malloc((size_t)l);
        if (fread(fb, 1, (size_t)l, fp) != (size_t)l) return 2;
        fclose(fp);
        all = le(fb + 4, 4); nb = le(fb + 168, 4);
        cnt = fb + 512 + (size_t)all * R3V_REC; mc = cnt + 4 * (size_t)nb;
        g_init(&m);
        g_load_frame(&m, (int)le(fb + 172, 4) * 16, 0);
        ndraw = 0; m.hits = m.misses = 0;
        for (b = 0; b < nb; b++) {
            long k0 = le(cnt + 4 * b, 4), k = 0, i;
            uint8_t *sc = (uint8_t *)calloc(1, R3B_HDR + R3F_LEN + (size_t)k0 * R3V_REC + 1), *v2;
            uint32_t vl;
            memcpy(sc, "R3F1", 4);
            if (k > 65535) { fprintf(stderr, "a band of %ld calls\n", k); return 2; }
            sc[4] = (uint8_t)k; sc[5] = (uint8_t)(k >> 8);
            for (i = 0; i < k0; i++) memcpy(sc + R3B_HDR + R3F_LEN + (size_t)k++ * R3V_REC, mc + (size_t)i * R3V_REC, R3V_REC);
            sc[4] = (uint8_t)k; sc[5] = (uint8_t)(k >> 8);
            if (r3v_to_v2(sc, R3B_HDR + R3F_LEN + (uint32_t)k * R3V_REC, &v2, &vl)) { fprintf(stderr, "a band's vertices past 65,535\n"); return 2; }
            g_load_band(&m, (int)b * 16, (int)b * 16 + 15);
            for (i = 0; i < k; i++) {
                g_load_call(&m, v2, r3v2_call(v2, (uint32_t)i));
                m.cycles = 0;
                {
                    int kind = sc[R3B_HDR + R3F_LEN + (size_t)i * R3V_REC + 7] >> 4, tree = kind == fb[348] || kind == fb[349] || kind == fb[350];
                    long d0 = ndraw;
                    g_run(&m, count_draw, NULL);
                    if (sc[R3B_HDR + R3F_LEN + (size_t)i * R3V_REC + 1] & 0x80) { nst++; scyc += m.cycles; sdraw += ndraw - d0; }
                    else if (tree) { pcyc += m.cycles; pcalls++; pdraw += ndraw - d0; }
                }
                cyc += m.cycles;
            }
            calls += k;
            mc += (size_t)k0 * R3V_REC;
            free(sc); free(v2);
        }
        printf("f%03d: %ld call-bands, %ld triangles to the raster, the engine %ld clocks (%.1f a call-band): %.1f ms at 96 MHz\n",
               f, calls, ndraw, cyc, calls ? (double)cyc / calls : 0, cyc / 96000.0);
        tc += cyc; tk += calls; td += ndraw; thit += m.hits; tmiss += m.misses; tpc += pcyc; tpk += pcalls; tpd += pdraw; tst += nst; tsc += scyc; tsd += sdraw;
        if (cyc > worst) worst = cyc;
        free(fb);
    }
    if (n) printf("r3d_frontcost: %d frames: %.0f call-bands a frame, %.0f triangles to the raster, corners %.0f%% in the cache; the engine %.1f ms a frame (worst %.1f) of the 50, %.1f clocks a call-band\n",
                  n, tk / n, td / n, thit + tmiss > 0 ? 100 * thit / (thit + tmiss) : 0, tc / n / 96000.0, worst / 96000.0, tk ? tc / tk : 0);
    if (n) printf("  of them the trees' triangles: %.0f call-bands, %.0f to the raster, %.1f ms; the scaled stamps: %.0f records, %.0f to the raster, %.1f ms (%.0f clocks each); the rest: %.0f call-bands, %.0f to the raster, %.1f ms\n",
                  tpk / n, tpd / n, tpc / n / 96000.0, tst / n, tsd / n, tsc / n / 96000.0, tst ? tsc / tst : 0,
                  (tk - tpk - tst) / n, (td - tpd - tsd) / n, (tc - tpc - tsc) / n / 96000.0);
    if (n && argc > 3 && !strcmp(argv[3], "-p")) { printf("  the program's stretches, a frame:\n"); g_profile(stdout, n); }
    return 0;
}
