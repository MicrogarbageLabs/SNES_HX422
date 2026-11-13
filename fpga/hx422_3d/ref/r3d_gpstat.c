/* r3d_gpstat.c -- what a frame's geometry would cost if each thing were handled once a frame, not once a band
 * (docs/3d-core.md, "Once a frame, not once a band"). From the model's .fin (r3d_ref -tinpack -frontdump: the
 * frame's whole list of calls, then the calls the front end makes band by band, its tiles culled), through the
 * engine's simulator on the core's program (emu/r3d_geo.h), the 64-entry cache as built:
 *
 *   the counts     the calls in the frame's list; those the bands let through (call-bands, and the distinct
 *                  calls among them); those that reach the raster (call-bands, distinct calls, bands each);
 *                  the distinct corners of each
 *   once a frame   every distinct call let through, run once with the whole screen as one band: the engine's
 *                  clocks if nothing were repeated by band (the set-up triangles kept somewhere)
 *   why not        each distinct call let through that doesn't reach the raster, by the specification's rule
 *                  that refuses it (emu/r3d_back.h: r3v_tris, r3v_setup): behind the near plane, facing away,
 *                  a sliver, off the guard band, off the screen, no pixel's centre inside
 *   two passes     lists of pointers by band: pass 1 finds what draws and in which bands (between every
 *                  candidate at a rejected call's mean clocks, and every candidate run in full), pass 2 runs
 *                  what draws in each of its bands (the clocks of the call-bands that reach the raster); the
 *                  worst frame's list entries
 *
 * A call is told from its copy in another band by its record, the band bits masked. The engine only: not the
 * front end's own work (the reading, the decode, the transform), not the raster. Beside the engine as built,
 * the second engine (emu/r3d_ge2.h) on the same calls, its waits fixed in its program as the RTL runs it.
 *
 *   r3d_gpstat <dir> N
 *   gcc -O2 -o r3d_gpstat r3d_gpstat.c
 * Public domain (CC0). No warranty. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../../emu/r3d_ge2.h"

static long ndraw;
static void count_draw(const g_mach *m, void *ctx) { (void)m; (void)ctx; ndraw++; }
static void no_draw(const g_mach *m, void *ctx) { (void)m; (void)ctx; }
static long le(const uint8_t *p, int n) { long v = 0; int i; for (i = 0; i < n; i++) v |= (long)p[i] << (8 * i); return v; }

#define HN (1 << 20)
#define FNV0 1469598103934665603ULL
typedef struct { uint64_t key; int used, sub, drawn, kind; } ent;
static ent *tab;                        /* the frame's distinct calls */
static uint64_t *pt1, *pt2;             /* distinct corners */

static uint64_t fnv(const uint8_t *p, int n, uint64_t h) { int i; for (i = 0; i < n; i++) { h ^= p[i]; h *= 1099511628211ULL; } return h; }
static uint64_t reckey(const uint8_t *r) {
    uint8_t t[R3V_REC];
    memcpy(t, r, R3V_REC);
    t[0] = 0; t[7] &= 0xF0;             /* the band bits */
    return fnv(t, R3V_REC, FNV0) | 1;
}
static ent *find(uint64_t k) {
    uint32_t i = (uint32_t)(k >> 20) & (HN - 1);
    while (tab[i].used && tab[i].key != k) i = (i + 1) & (HN - 1);
    if (!tab[i].used) { tab[i].used = 1; tab[i].key = k; tab[i].sub = tab[i].drawn = 0; tab[i].kind = -1; }
    return &tab[i];
}
static int padd(uint64_t *t, uint64_t k) {
    uint32_t i = (uint32_t)(k >> 20) & (HN - 1);
    while (t[i] && t[i] != k) i = (i + 1) & (HN - 1);
    if (t[i]) return 0;
    t[i] = k;
    return 1;
}

/* why a triangle's call isn't drawn, by the specification's rules in their order (a call across the near plane: 2,
   whatever its pieces do): 0 it is; 1 all behind; 3 facing away; 4 a sliver; 5 off the guard band; 6 off the
   screen; 7 on it with no pixel's centre inside */
static const char *whynm[8] = { "set up", "all behind the near plane", "across the near plane", "facing away", "a sliver (under a 32nd of a pixel)",
                                "off the guard band", "off the screen", "no pixel's centre inside" };
static int why(const uint8_t *r, int f16) {
    r3v_v p[3];
    int64_t D, mnx, mxx, mny, mxy, px0, px1, py0, py1;
    int i, in = 0;
    for (i = 0; i < 3; i++) {
        p[i].cx = r3b_s(r + 8 + 11 * i, 3); p[i].cy = r3b_s(r + 11 + 11 * i, 3); p[i].cz = r3b_s(r + 14 + 11 * i, 3);
        in += p[i].cz >= R3V_ZNEAR;
    }
    if (in == 0) return 1;
    if (in < 3) return 2;
    for (i = 0; i < 3; i++) r3v_project(&p[i], f16);
    D = (p[1].x - p[0].x) * (p[2].y - p[0].y) - (p[2].x - p[0].x) * (p[1].y - p[0].y);
    if (D < 0) return 3;
    if (D < 16) return 4;
    mnx = mxx = p[0].x; mny = mxy = p[0].y;
    for (i = 1; i < 3; i++) {
        if (p[i].x < mnx) mnx = p[i].x;
        if (p[i].x > mxx) mxx = p[i].x;
        if (p[i].y < mny) mny = p[i].y;
        if (p[i].y > mxy) mxy = p[i].y;
    }
    if (mnx < -R3V_GUARD || mxx > R3V_GUARD || mny < -R3V_GUARD || mxy > R3V_GUARD) return 5;
    px0 = (mnx - 8 + 15) >> 4; px1 = (mxx - 8) >> 4; py0 = (mny - 8 + 15) >> 4; py1 = (mxy - 8) >> 4;
    if (px1 < 0 || px0 > R3B_W - 1 || py1 < 0 || py0 > R3B_H - 1) return 6;
    if (px0 > px1 || py0 > py1) return 7;
    return 0;
}

/* a list of calls as the engine's scene (the vertices indexed): 0 = OK */
static int scene(const uint8_t *recs, long k, uint8_t **sc, uint8_t **v2) {
    uint32_t vl;
    *sc = (uint8_t *)calloc(1, R3B_HDR + R3F_LEN + (size_t)k * R3V_REC + 1);
    memcpy(*sc, "R3F1", 4);
    memcpy(*sc + R3B_HDR + R3F_LEN, recs, (size_t)k * R3V_REC);
    (*sc)[4] = (uint8_t)k; (*sc)[5] = (uint8_t)(k >> 8);
    return k > 65535 || r3v_to_v2(*sc, R3B_HDR + R3F_LEN + (uint32_t)k * R3V_REC, v2, &vl);
}

int main(int argc, char **argv) {
    static g_mach m, m2;
    static const char *nm[3] = { "ground+rest", "tree triangles", "stamps" };
    double T[3][8], OC[3] = { 0, 0, 0 }, ON[3] = { 0, 0, 0 }, OD[3] = { 0, 0, 0 }, OH = 0, OM = 0;
    double P2[3] = { 0, 0, 0 }, RJ[3] = { 0, 0, 0 }, RN[3] = { 0, 0, 0 }, lo = 0;
    double WHY[2][8] = { { 0, 0, 0, 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0, 0, 0, 0 } };
    double P2n[3] = { 0, 0, 0 }, RJn[3] = { 0, 0, 0 }, OCn[3] = { 0, 0, 0 }, BBn = 0, BB = 0, lon = 0;   /* the second engine's */
    long worst = 0;
    int n, f, kd;
    if (argc < 3) { fprintf(stderr, "r3d_gpstat <dir> N\n"); return 2; }
    n = atoi(argv[2]);
    e_real = 1; e_pad_program();
    tab = (ent *)malloc(sizeof(ent) * HN);
    pt1 = (uint64_t *)malloc(sizeof(uint64_t) * HN);
    pt2 = (uint64_t *)malloc(sizeof(uint64_t) * HN);
    memset(T, 0, sizeof T);
    for (f = 0; f < n; f++) {
        char p[600];
        FILE *fp;
        long l, all, nb, b, i, tot = 0, k;
        long A[3] = { 0, 0, 0 }, CB[3] = { 0, 0, 0 }, DB[3] = { 0, 0, 0 }, US[3] = { 0, 0, 0 }, UD[3] = { 0, 0, 0 }, PA[3] = { 0, 0, 0 }, PS[3] = { 0, 0, 0 }, PD[3] = { 0, 0, 0 };
        uint8_t *fb, *sc, *v2, *once;
        const uint8_t *cnt, *mc, *mc0;
        snprintf(p, sizeof p, "%s/f%03d.fin", argv[1], f);
        fp = fopen(p, "rb");
        if (!fp) { fprintf(stderr, "%s: not there\n", p); return 2; }
        fseek(fp, 0, SEEK_END); l = ftell(fp); fseek(fp, 0, SEEK_SET);
        fb = (uint8_t *)malloc((size_t)l);
        if (fread(fb, 1, (size_t)l, fp) != (size_t)l) return 2;
        fclose(fp);
        all = le(fb + 4, 4); nb = le(fb + 168, 4);
        cnt = fb + 512 + (size_t)all * R3V_REC; mc0 = cnt + 4 * (size_t)nb;
        for (b = 0; b < nb; b++) tot += le(cnt + 4 * b, 4);
#define KIND(r) (((r)[1] & 0x80) ? 2 : (((r)[7] >> 4) == fb[348] || ((r)[7] >> 4) == fb[349] || ((r)[7] >> 4) == fb[350]) ? 1 : 0)
#define NPT(k) ((k) == 2 ? 1 : 3)       /* a stamp: its tip */
#define PKEY(r, q, k) (fnv((r) + 8 + 11 * (q), 9, FNV0 + (uint64_t)(k)) | 1)

        /* the frame's whole list */
        memset(pt1, 0, sizeof(uint64_t) * HN);
        for (i = 0; i < all; i++) {
            const uint8_t *r = fb + 512 + (size_t)i * R3V_REC;
            int q;
            kd = KIND(r);
            A[kd]++;
            for (q = 0; q < NPT(kd); q++) PA[kd] += padd(pt1, PKEY(r, q, kd));
        }

        /* band by band, as the core does today */
        memset(tab, 0, sizeof(ent) * HN);
        g_init(&m); e_init(&m2);
        g_load_frame(&m, (int)le(fb + 172, 4) * 16, 0); g_load_frame(&m2, (int)le(fb + 172, 4) * 16, 0);
        ndraw = 0;
        for (b = 0, mc = mc0; b < nb; b++) {
            k = le(cnt + 4 * b, 4);
            if (scene(mc, k, &sc, &v2)) { fprintf(stderr, "a band's calls or vertices past 65,535\n"); return 2; }
            g_load_band(&m, (int)b * 16, (int)b * 16 + 15); g_load_band(&m2, (int)b * 16, (int)b * 16 + 15);
            for (i = 0; i < k; i++) {
                const uint8_t *r = mc + (size_t)i * R3V_REC;
                ent *e = find(reckey(r));
                long d0 = ndraw;
                kd = e->kind = KIND(r);
                g_load_call(&m, v2, r3v2_call(v2, (uint32_t)i));
                m.cycles = 0;
                g_run(&m, count_draw, NULL);
                g_load_call(&m2, v2, r3v2_call(v2, (uint32_t)i));
                m2.cycles = 0;
                if (e_run(&m2, no_draw, NULL)) { fprintf(stderr, "a call the second engine's program doesn't run\n"); return 2; }
                e->sub++; CB[kd]++; BB += m.cycles; BBn += m2.cycles;
                if (ndraw > d0) { e->drawn++; DB[kd]++; P2[kd] += m.cycles; P2n[kd] += m2.cycles; }
            }
            mc += (size_t)k * R3V_REC;
            free(sc); free(v2);
        }
        if (DB[0] + DB[1] + DB[2] > worst) worst = DB[0] + DB[1] + DB[2];

        /* each distinct call the bands let through, once, the whole screen as one band */
        once = (uint8_t *)malloc((size_t)tot * R3V_REC + 1);
        for (i = 0, k = 0; i < tot; i++) {
            const uint8_t *r = mc0 + (size_t)i * R3V_REC;
            ent *e = find(reckey(r));
            if (e->sub > 0) { e->sub = -e->sub; memcpy(once + (size_t)k++ * R3V_REC, r, R3V_REC); }
        }
        if (scene(once, k, &sc, &v2)) { fprintf(stderr, "the frame's distinct calls or vertices past 65,535\n"); return 2; }
        g_load_band(&m, 0, 191); g_load_band(&m2, 0, 191);
        m.hits = m.misses = 0;
        for (i = 0; i < k; i++) {
            const uint8_t *r = once + (size_t)i * R3V_REC;
            long d0 = ndraw;
            kd = KIND(r);
            g_load_call(&m, v2, r3v2_call(v2, (uint32_t)i));
            m.cycles = 0;
            g_run(&m, count_draw, NULL);
            g_load_call(&m2, v2, r3v2_call(v2, (uint32_t)i));
            m2.cycles = 0;
            if (e_run(&m2, no_draw, NULL)) { fprintf(stderr, "a call the second engine's program doesn't run\n"); return 2; }
            OC[kd] += m.cycles; ON[kd]++; OCn[kd] += m2.cycles;
            if (kd < 2) WHY[kd][why(r, (int)le(fb + 172, 4) * 16)]++;
            if (ndraw > d0) OD[kd]++; else { RJ[kd] += m.cycles; RN[kd]++; RJn[kd] += m2.cycles; }
        }
        OH += m.hits; OM += m.misses;
        free(sc); free(v2); free(once);

        /* the distinct calls and corners among those let through, and among those that draw */
        memset(pt1, 0, sizeof(uint64_t) * HN);
        memset(pt2, 0, sizeof(uint64_t) * HN);
        for (i = 0; i < tot; i++) {
            const uint8_t *r = mc0 + (size_t)i * R3V_REC;
            ent *e = find(reckey(r));
            int q;
            kd = KIND(r);
            for (q = 0; q < NPT(kd); q++) {
                PS[kd] += padd(pt1, PKEY(r, q, kd));
                if (e->drawn) PD[kd] += padd(pt2, PKEY(r, q, kd));
            }
        }
        for (i = 0; i < HN; i++) if (tab[i].used && tab[i].kind >= 0) { US[tab[i].kind]++; if (tab[i].drawn) UD[tab[i].kind]++; }
        for (kd = 0; kd < 3; kd++) {
            T[kd][0] += A[kd]; T[kd][1] += CB[kd]; T[kd][2] += US[kd]; T[kd][3] += DB[kd]; T[kd][4] += UD[kd];
            T[kd][5] += PA[kd]; T[kd][6] += PS[kd]; T[kd][7] += PD[kd];
        }
        free(fb);
    }
    if (!n) return 2;
    printf("%s, %d frames, a frame:\n", argv[1], n);
    for (kd = 0; kd < 3; kd++)
        printf("  %-14s in the frame's list %6.0f (corners %6.0f) | let through by band: %6.0f call-bands = %6.0f calls (corners %6.0f) | to the raster: %6.0f call-bands = %6.0f calls (corners %6.0f), %.2f bands each\n",
               nm[kd], T[kd][0] / n, T[kd][5] / n, T[kd][1] / n, T[kd][2] / n, T[kd][6] / n, T[kd][3] / n, T[kd][4] / n, T[kd][7] / n, T[kd][4] ? T[kd][3] / T[kd][4] : 0);
    printf("  once a frame through the engine as built (the whole screen one band):\n");
    for (kd = 0; kd < 3; kd++)
        printf("    %-14s %6.0f calls, %6.0f to the raster, %7.0f clocks (%5.1f each), %5.2f ms\n", nm[kd], ON[kd] / n, OD[kd] / n, OC[kd] / n, ON[kd] ? OC[kd] / ON[kd] : 0, OC[kd] / n / 96000.0);
    printf("    all: %.2f ms a frame; corners %.0f%% in the cache\n", (OC[0] + OC[1] + OC[2]) / n / 96000.0, OH + OM > 0 ? 100 * OH / (OH + OM) : 0);
    for (kd = 0; kd < 2; kd++) {
        int w;
        printf("    %-14s why not:", nm[kd]);
        for (w = 0; w < 8; w++) if (WHY[kd][w]) printf(" %s %.0f;", whynm[w], WHY[kd][w] / n);
        printf("\n");
    }
    printf("  two passes, lists of pointers by band: the worst frame %ld entries (%.1f KB at 3 B)\n", worst, worst * 3 / 1024.0);
    for (kd = 0; kd < 3; kd++) {
        double rej = RN[kd] ? RJ[kd] / RN[kd] : 0, l1 = RJ[kd] + OD[kd] * rej;
        lo += l1;
        printf("    %-14s pass 2 (what draws, in its bands) %5.2f ms; pass 1 between %5.2f ms (every candidate at a rejected one's %.0f clocks) and %5.2f (each in full)\n",
               nm[kd], P2[kd] / n / 96000.0, l1 / n / 96000.0, rej, OC[kd] / n / 96000.0);
    }
    printf("    all: pass 2 %.2f ms; pass 1 %.2f to %.2f ms\n", (P2[0] + P2[1] + P2[2]) / n / 96000.0, lo / n / 96000.0, (OC[0] + OC[1] + OC[2]) / n / 96000.0);
    printf("  the second engine on the same (its waits fixed in its program): band by band as today %.2f ms (the engine as built %.2f)\n", BBn / n / 96000.0, BB / n / 96000.0);
    for (kd = 0; kd < 3; kd++) {
        double rej = RN[kd] ? RJn[kd] / RN[kd] : 0, l1 = RJn[kd] + OD[kd] * rej;
        lon += l1;
        printf("    %-14s pass 2 %5.2f ms (%.0f clocks a call-band drawn); pass 1 between %5.2f ms (a rejected one's %.0f clocks) and %5.2f (each in full, %.0f clocks)\n",
               nm[kd], P2n[kd] / n / 96000.0, T[kd][3] ? P2n[kd] / T[kd][3] : 0, l1 / n / 96000.0, rej, OCn[kd] / n / 96000.0, ON[kd] ? OCn[kd] / ON[kd] : 0);
    }
    printf("    all: pass 2 %.2f ms; pass 1 %.2f to %.2f ms\n", (P2n[0] + P2n[1] + P2n[2]) / n / 96000.0, lon / n / 96000.0, (OCn[0] + OCn[1] + OCn[2]) / n / 96000.0);
    return 0;
}
