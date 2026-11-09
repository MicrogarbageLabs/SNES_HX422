/* r3d_cost.c -- where a frame's time goes in the 3D core, by kind of geometry (ground, pine crowns,
 * trunks, broadleaf crowns, the low woods' lids and walls, clouds, sprites, other), as the core
 * spends it: the geometry engine's program (emu/r3d_geo.h's simulator, its clocks) for each call in
 * each band it reaches, and the raster for each triangle in each band (its setup and every pixel of
 * its bounds in the band, a clock each), plus the band's fixed work.
 *   r3d_cost <dir> N        the model's frames <dir>/fNNN.vtx (r3d_ref -tridump, not -vtxlean: the
 *                           calls culled are work too); the kind is the call's byte 7
 * A call "reaches" a band if its pieces would touch it in either winding: a face turned away is
 * projected and set up as far as the engine finds it facing away, and the block cull couldn't have
 * dropped it (a stand-in for the real front end's culling, which is per block: coarser, so these are
 * a floor). Not counted: the harness's bus reads (41 B a call-band), which the real front end doesn't
 * have; the raster and the engine don't overlap (they don't in the core).
 *   gcc -O2 -o r3d_cost r3d_cost.c
 * Public domain (CC0). No warranty. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../../emu/r3d_geo.h"

/* a projected-corner cache, simulated: a corner in front (cz >= ZNEAR) is projected only if its position
   (cx, cy, cz) isn't in the cache; the band's calls in order. Direct-mapped and 2-way (LRU) of N entries
   (a hash of the position for the index: the real one would use a vertex's number) */
#define NC 10
static const int CN[NC] = { 32, 64, 128, 256, 512, 32, 64, 128, 256, 512 };   /* the first five direct, the rest 2-way */
static uint64_t ctag[NC][512][2];
static uint8_t cval[NC][512][2], clru[NC][512];
static double cmiss[NC], ccorners, cprojcyc, cprojs;
static uint64_t ckey(int64_t x, int64_t y, int64_t z) {
    uint64_t h = (uint64_t)(x & 0xFFFFFF) | (uint64_t)(y & 0xFFFFFF) << 24 | (uint64_t)(z & 0xFFFF) << 48;
    return h ^ ((uint64_t)(z >> 16) * 0x9E3779B97F4A7C15ULL);
}
static void cache_look(uint64_t k) {
    int c;
    uint64_t hsh = k * 0xD6E8FEB86659FD93ULL;
    ccorners++;
    for (c = 0; c < NC; c++) {
        int n = CN[c], i = (int)((hsh >> 40) % (uint64_t)(c < 5 ? n : n / 2));
        if (c < 5) {
            if (!(cval[c][i][0] && ctag[c][i][0] == k)) { cmiss[c]++; ctag[c][i][0] = k; cval[c][i][0] = 1; }
        } else {
            int w;
            for (w = 0; w < 2; w++) if (cval[c][i][w] && ctag[c][i][w] == k) break;
            if (w == 2) { cmiss[c]++; w = clru[c][i]; ctag[c][i][w] = k; cval[c][i][w] = 1; }
            clru[c][i] = (uint8_t)(1 - w);
        }
    }
}
static void cache_clear(void) { memset(cval, 0, sizeof cval); }

#define NK 9                     /* the kinds, and the shadow casters (8) */
static const char *KN[NK] = { "ground", "pine", "trunk", "broadleaf", "wood", "cloud", "sprite", "other", "(casters)" };
typedef struct { double calls, cbands, eng, tris, rast, inside, written, visible; } acc;
static acc A[NK], F[NK];         /* all frames; this frame */

static uint8_t *slurp(const char *p, uint32_t *n) {
    FILE *f = fopen(p, "rb");
    uint8_t *b;
    long l;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); l = ftell(f); fseek(f, 0, SEEK_SET);
    b = (uint8_t *)malloc((size_t)l);
    if (fread(b, 1, (size_t)l, f) != (size_t)l) { fclose(f); free(b); return NULL; }
    fclose(f);
    *n = (uint32_t)l;
    return b;
}

static int bands_of(const uint8_t *r, int hk, int f16) {
    r3b_tri t[2];
    int n = r3v_tris(r, hk, f16, t), m = 0, q, y;
    for (q = 0; q < n; q++) for (y = t[q].py0 >> 5; y <= t[q].py1 >> 5; y++) m |= 1 << y;
    return m;
}

/* the band, as r3b_draw keeps it, with each pixel's kind */
static uint8_t KB[R3B_BAND][R3B_W];
typedef struct { int kind, caster, y0; } ctx_t;
static void draw_count(const g_mach *m, void *vc) {
    const ctx_t *c = (const ctx_t *)vc;
    r3b_tri t;
    int ya, yb, x, y, k = c->caster ? 8 : c->kind;
    g_tri(m, &t);
    if (t.py1 < c->y0 || t.py0 > c->y0 + 31) return;
    ya = t.py0 > c->y0 ? t.py0 : c->y0;
    yb = t.py1 < c->y0 + 31 ? t.py1 : c->y0 + 31;
    F[k].tris++;
    F[k].rast += 14 + (double)(yb - ya + 1) * (t.px1 - t.px0 + 1);      /* setup + drain, a clock a pixel */
    for (y = ya; y <= yb; y++)
        for (x = t.px0; x <= t.px1; x++) {
            int64_t px = (int64_t)x * 16 + 8, py = (int64_t)y * 16 + 8, iz;
            int r = y - c->y0;
            if (!r3b_inside(&t, px, py)) continue;
            if (c->caster) { F[k].inside++; continue; }
            if (t.a < 16 && t.a <= R3B_B2T[(x + (t.pat >> 2)) & 1][(y + 3 * t.pat + 1) & 1]) continue;
            if (t.aplane && r3b_plane(t.mw0, t.ma16, t.mb16, &t, px, py)
                            <= R3B_B2T[(x + (t.pat >> 2)) & 1][(y + 3 * t.pat + 1) & 1] * 256 + 128) continue;
            F[k].inside++;
            iz = r3b_plane(t.iz0, t.a16, t.b16, &t, px, py);
            if (iz < 1) iz = 1;
            if (iz > 65535) iz = 65535;
            if (iz <= r3b_Z[r][x]) continue;
            r3b_Z[r][x] = (uint16_t)iz;
            KB[r][x] = (uint8_t)(k + 1);
            F[k].written++;
        }
}

int main(int argc, char **argv) {
    int n, f, k, frames = 0;
    double worst = 0, fixed = 6.0 * (8192 + 32 * 9 + 120 * 8 * (10 + 6 * 9)) + 512 * 9;   /* clear, sky, encode; CGRAM */
    if (argc != 3) { fprintf(stderr, "r3d_cost <dir> N\n"); return 2; }
    n = atoi(argv[2]);
    g_assemble();
    for (f = 0; f < n; f++) {
        static g_mach m;
        char p[600];
        uint32_t nv, i;
        uint8_t *sc;
        int nd, ns, hk, f16, j, *reach;
        double tot = fixed;
        snprintf(p, sizeof p, "%s/f%03d.vtx", argv[1], f);
        if (!(sc = slurp(p, &nv)) || memcmp(sc, "R3V1", 4)) { fprintf(stderr, "%s: missing\n", p); return 2; }
        nd = sc[4] | sc[5] << 8; ns = sc[6] | sc[7] << 8; hk = sc[10] | sc[11] << 8; f16 = sc[12] | sc[13] << 8;
        memset(F, 0, sizeof F);
        reach = (int *)malloc(sizeof(int) * (size_t)(nd + ns));
        for (i = 0; i < (uint32_t)(nd + ns); i++) {
            uint8_t r[R3V_REC], s[R3V_REC];
            memcpy(r, sc + R3B_HDR + i * R3V_REC, R3V_REC);
            memcpy(s, r, R3V_REC);
            memcpy(s + 19, r + 30, 11); memcpy(s + 30, r + 19, 11);   /* the other winding */
            reach[i] = bands_of(r, hk, f16) | bands_of(s, hk, f16);
            F[i >= (uint32_t)nd ? 8 : (r[7] < 8 ? r[7] : 7)].calls++;
        }
        g_init(&m);
        g_load_frame(&m, f16, hk);
        for (j = 0; j < 6; j++) {
            int y0 = j * 32, y, x;
            g_load_band(&m, y0, y0 + 31);
            r3b_clear(); memset(KB, 0, sizeof KB);
            cache_clear();                              /* (a band's own: the geometry comes again) */
            for (i = 0; i < (uint32_t)(nd + ns); i++) {
                const uint8_t *r = sc + R3B_HDR + i * R3V_REC;
                ctx_t c;
                if (!((reach[i] >> j) & 1)) continue;
                c.caster = i >= (uint32_t)nd; c.kind = r[7] < 8 ? r[7] : 7; c.y0 = y0;
                k = c.caster ? 8 : c.kind;
                g_load_call(&m, r);
                m.cycles = 0; m.pcycles = 0; m.projs = 0;
                g_run(&m, draw_count, &c);
                F[k].cbands++; F[k].eng += m.cycles;
                cprojcyc += m.pcycles; cprojs += m.projs;
                {
                    int q;
                    for (q = 0; q < 3; q++) {
                        int64_t cz = r3b_s(r + 14 + 11 * q, 3);
                        if (cz >= R3V_ZNEAR) cache_look(ckey(r3b_s(r + 8 + 11 * q, 3), r3b_s(r + 11 + 11 * q, 3), cz));
                    }
                }
            }
            for (y = 0; y < 32; y++) for (x = 0; x < R3B_W; x++) if (KB[y][x]) F[KB[y][x] - 1].visible++;
        }
        for (k = 0; k < NK; k++) {
            tot += F[k].eng + F[k].rast;
            A[k].calls += F[k].calls; A[k].cbands += F[k].cbands; A[k].eng += F[k].eng; A[k].tris += F[k].tris;
            A[k].rast += F[k].rast; A[k].inside += F[k].inside; A[k].written += F[k].written; A[k].visible += F[k].visible;
        }
        if (tot > worst) worst = tot;
        frames++;
        free(reach); free(sc);
    }
    {
        double all = 0;
        for (k = 0; k < NK; k++) all += A[k].eng + A[k].rast;
        all += fixed * frames;
        printf("r3d_cost: %d frames of %s; a frame, on average (clocks at 96 MHz; %% of the frame's work):\n", frames, argv[1]);
        printf("  %-10s %7s %7s %9s %7s %9s %8s %8s %8s %6s\n", "kind", "calls", "c-bands", "engine", "tris", "raster", "inside", "written", "visible", "%");
        for (k = 0; k < NK; k++) {
            double w = (A[k].eng + A[k].rast) / frames;
            if (!A[k].calls) continue;
            printf("  %-10s %7.0f %7.0f %9.0f %7.0f %9.0f %8.0f %8.0f %8.0f %5.1f%%\n", KN[k], A[k].calls / frames, A[k].cbands / frames,
                   A[k].eng / frames, A[k].tris / frames, A[k].rast / frames, A[k].inside / frames, A[k].written / frames,
                   A[k].visible / frames, 100 * w * frames / all);
        }
        printf("  %-10s %9.0f clocks (clear, sky, encode, CGRAM): %.1f%%\n", "fixed", fixed, 100 * fixed * frames / all);
        printf("  a frame: %.1f ms average, %.1f ms the worst (engine + raster + fixed; no bus reads for geometry)\n",
               all / frames / 96000.0, worst / 96000.0);
        {
            double pc = cprojs ? cprojcyc / cprojs : 0;     /* a projection's clocks, on average */
            int c;
            printf("  projections: %.0f a frame, %.0f clocks each, %.1f%% of the frame; corners in front %.0f a frame\n",
                   cprojs / frames, pc, 100 * cprojcyc / all, ccorners / frames);
            printf("  a projected-corner cache (a band's; misses projected, hits not; the average frame then):\n");
            for (c = 0; c < NC; c++) {
                double saved = (ccorners - cmiss[c]) * pc;
                printf("    %s %3d entries: %5.1f%% hits, %.1f ms (saves %.1f%%)\n", c < 5 ? "direct" : "2-way ", CN[c],
                       100 * (ccorners - cmiss[c]) / ccorners, (all - saved) / frames / 96000.0, 100 * saved / all);
            }
        }
    }
    return 0;
}
