/* r3d_pipe.c -- the 3D core's pipeline measured stage by stage, the bus included, and what each change
 * would buy against the block RAM it costs (docs/3d-core.md, "The plan"; John 2026-11-09: block RAM is
 * the scarce resource, so each M9K must earn its place).
 *
 *   r3d_pipe <dir> N [-cpb C] [-xf X] [-proj P]
 *     <dir>/fNNN.vtx (r3d_ref -tridump, not -vtxlean) and fNNN.fe (the model's own front-end stats per
 *     pass, written by -tridump in the default band renderer)
 *     -cpb C   clocks a bus byte today (9: ~258,000 accesses measured in 3a's bench at +cart)
 *     -xf X    3c estimate: the transform's clocks a vertex on the engine's one multiplier (40)
 *     -proj P  a fused projection's clocks (recip30, then x and y in parallel, clamps: 17)
 *
 * What is exact and what is estimated:
 *   EXACT  the engine's clocks for every call in every band it reaches (emu/r3d_geo.h's simulator on
 *          the core's program, the 64-entry cache as built), the raster's clocks (setup + a clock a
 *          pixel of each triangle's bounds in the band), and the hand-over between them (the raster
 *          takes a triangle when idle, the engine goes on: hx_3d_rast.v).
 *   MODEL  the bus: bytes x clocks a byte; the reader's vertex reads serial before the engine, the
 *          prefetcher's next call (its 20 B and the band bytes of the calls it skips) under the engine,
 *          the drainer's last band sharing the port (the band can't finish before the port has carried
 *          all of it); the sky's 32 rows, CGRAM's 512 accesses, the clear (8,192 clocks a band), the
 *          encode (11 clocks a tile row), the reader's own clocks a call (~37: S_REST, the corners'
 *          tags, the hand-shakes).
 *   EST.   variants not built: a cache's other sizes and a perfect reuse (a vertex projected once a
 *          band: the bound a grid patch's row buffer approaches) by shadow tags on the same calls,
 *          their clocks as the projections they save x the program's measured miss path; a fused
 *          projection; and the whole 3c scenario (the front end's bytes from the model's own
 *          per-pass estimate, a transform a fetched vertex).
 * Block RAM: M9K counted by the device's packing (8192x1 .. 256x36, depth split across configs), the
 * baseline matching the 2026-11-08 fit (53 of 56).
 *   gcc -O2 -o r3d_pipe r3d_pipe.c
 * Public domain (CC0). No warranty. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../../emu/r3d_geo.h"

/* ---- block RAM ---- */
static const int M9D[6] = { 8192, 4096, 2048, 1024, 512, 256 }, M9W[6] = { 1, 2, 4, 9, 18, 36 };
static int m9k(int depth, int width) {           /* M9Ks for a depth x width RAM */
    int best = 1 << 30, c;
    if (depth <= 0 || width <= 0) return 0;
    for (c = 0; c < 6; c++) {
        int wide = (width + M9W[c] - 1) / M9W[c], full = depth / M9D[c], rem = depth % M9D[c], n;
        n = wide * ((depth + M9D[c] - 1) / M9D[c]);
        if (n < best) best = n;
        if (full && rem) { n = wide * full + m9k(rem, width); if (n < best) best = n; }
    }
    return best;
}
#define M9K_REST 14       /* the 65816 windows 6, the stream port 2, the lite mixer 4, the system block 1, the command buffer 1 */
#define M9K_GEO  3        /* the engine's microcode 2, recip30's table 1 */
static int m9k_total(int H, int cache, int ebuf, int cbits) {
    int rf = m9k(cache <= 64 ? 512 : 1024, 48);  /* words 0-127 the program's, then 6 a cache entry */
    int z = m9k(256 * H, 16), col = m9k(256 * H, cbits), eb = ebuf ? m9k(30 * H, 48) : 0;
    return M9K_REST + M9K_GEO + rf + 1 /* tags */ + z + col + eb;
}

/* ---- a call in a band, as the engine ran it ---- */
typedef struct {
    float eng;                    /* the engine's clocks */
    float off[2], rc[2];          /* each RAST: when in the call (clocks), the raster's clocks */
    uint8_t nr;
    uint8_t m64, m64f, p64;       /* the 64-entry cache as built: corners missed (vertex read), of them in front (projected), own-slot */
    uint8_t m128, m128f, mid, midf;   /* a 128-entry cache; a perfect reuse (first use in the band) */
    uint16_t skipped;             /* the calls before it the prefetcher passed over (a band byte each) */
} callrec;
typedef struct { callrec *c; int n, cap; int reach; double fe_bytes; } bandrec;

static double mcost = 50, g_stall;
static double C_calls, C_cb, C_m64, C_m64f, C_m128, C_m128f, C_mid, C_midf, C_rast, C_eng;   /* counts, 32-line bands */
static double P32c[G_MAXPC], P32v[G_MAXPC], Tc[G_MAXPC], Tv[G_MAXPC];                     /* the program's profile, 32-line bands */          /* the program's miss path (project in line), clocks; measured below */
static callrec *cur;
static int curH, cury0;
static void on_rast(const g_mach *m, void *ctx) {
    r3b_tri t;
    int ya, yb;
    (void)ctx;
    g_tri(m, &t);
    if (t.py1 < cury0 || t.py0 > cury0 + curH - 1 || cur->nr >= 2) return;
    ya = t.py0 > cury0 ? t.py0 : cury0;
    yb = t.py1 < cury0 + curH - 1 ? t.py1 : cury0 + curH - 1;
    cur->off[cur->nr] = (float)m->cycles;
    cur->rc[cur->nr] = (float)(15 + 14 + (yb - ya + 1) * (t.px1 - t.px0 + 1));   /* the planes (R_PLN 15), setup + drain, a pixel a clock */
    cur->nr++;
}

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

/* the bands a call's pieces touch (either winding: a face turned away still costs the engine) */
static int bands_of(const uint8_t *r, int hk, int f16, int H) {
    r3b_tri t[2];
    uint8_t s[R3V_REC];
    int n, m = 0, q, y, w;
    for (w = 0; w < 2; w++) {
        memcpy(s, r, R3V_REC);
        if (w) { memcpy(s + 19, r + 30, 11); memcpy(s + 30, r + 19, 11); }
        n = r3v_tris(s, hk, f16, t);
        for (q = 0; q < n; q++) for (y = t[q].py0 / H; y <= t[q].py1 / H && y < 192 / H; y++) m |= 1 << y;
    }
    return m;
}

/* shadow tags: a direct-mapped cache of n entries as the reader keeps it (an earlier corner of the call
   holding the entry: the corner goes to the call's own slot, counted a miss) */
typedef struct { int32_t tag[128]; } tags;
static void tags_clear(tags *t) { memset(t->tag, 0xFF, sizeof t->tag); }
static void tags_call(tags *t, int n, const int32_t ix[3], const int fr[3], uint8_t *miss, uint8_t *missf) {
    int k, j, e[3];
    *miss = *missf = 0;
    for (k = 0; k < 3; k++) {
        int own = 0;
        e[k] = ix[k] & (n - 1);
        for (j = 0; j < k; j++) if (e[j] == e[k]) own = 1;
        if (!own && t->tag[e[k]] == ix[k]) continue;
        (*miss)++; *missf += (uint8_t)fr[k];
        if (!own) t->tag[e[k]] = ix[k];
    }
}

/* ---- a variant: replay a frame's bands ---- */
typedef struct {
    const char *name;
    int H, cache;         /* band height; 64 or 128, or 0: perfect reuse */
    int fused, cor;       /* a fused projection; clear on read */
    int ebuf;             /* the encode buffered (else the encode waits on the drain) */
    double cpb;           /* clocks a bus byte */
    int scen;             /* 0 today's core (camera-space calls from SRAM); 1 the 3c front end (estimate) */
    double xf;            /* (3c) the transform's clocks a fetched vertex */
    double sum, worst;    /* results, clocks */
    double s_clr, s_sky, s_geo, s_enc, s_tail, s_cg, s_engb, s_rasb, s_busb, s_stall;   /* the average frame's stages */
} variant;

static double replay(variant *v, bandrec *B, int nb, double *engb, double *rasb, double *busb, double *stg) {
    int j, i, q, H = v->H;
    double t = 0, drain = 720.0 * 48 * H / 192, enc = 330.0 * H, clr = v->cor ? 0 : 256.0 * H;
    double dprev = 0;
    *engb = *rasb = *busb = 0;
    for (j = 0; j < nb; j++) {
        bandrec *b = &B[j];
        double bt = 0, rfree = 0, bytes = 0, g, load;
        double fe_per = b->n ? b->fe_bytes / b->n : 0;
        for (i = 0; i < b->n; i++) {
            const callrec *c = &b->c[i];
            int miss = v->cache == 64 ? c->m64 : v->cache == 128 ? c->m128 : c->mid;
            int missf = v->cache == 64 ? c->m64f : v->cache == 128 ? c->m128f : c->midf;
            double d = (double)(c->m64f - missf) * (mcost - 2);            /* projections the cache saves (a hit: the taken jump, 2) */
            double eng, start, end, stall = 0, pre, vb;
            if (v->fused) d += (double)missf * (mcost - 4 - 17);            /* each remaining projection fused (17; its 4 to point at it stay) */
            if (v->scen == 1) d -= (double)miss * v->xf;                    /* (3c) each fetched vertex transformed */
            eng = c->eng - d;
            if (v->scen == 0) {
                vb = 9.0 * miss;                                           /* the reader's vertex reads, serial */
                pre = 20.0 + c->skipped;                                   /* the prefetcher's: under the engine */
                start = bt + 37 + vb * v->cpb;
                bytes += vb + pre;
            } else {
                vb = 0; pre = fe_per;                                      /* the front end fetches ahead */
                start = bt + 10;
                bytes += pre;
            }
            for (q = 0; q < c->nr; q++) {
                double at = start + c->off[q] - d + stall;
                if (at < rfree) { stall += rfree - at; g_stall += rfree - at; at = rfree; }
                rfree = at + c->rc[q];
                *rasb += c->rc[q];
            }
            end = start + eng + stall;
            *engb += eng;
            if (v->scen == 0 && start + pre * v->cpb > end) end = start + pre * v->cpb;   /* the next call not in yet */
            bt = end;
        }
        g = bt > rfree ? bt : rfree;
        load = (bytes + (v->ebuf ? dprev : 0)) * v->cpb;                    /* the port carries it all */
        if (load > g) { *busb += load - g; g = load; }
        stg[0] += clr; stg[1] += H * v->cpb; stg[2] += g;
        t += clr + H * v->cpb + g;
        if (v->ebuf) { t += enc; stg[3] += enc; dprev = drain; }
        else { double e = enc > drain * v->cpb ? enc : drain * v->cpb; t += e; stg[3] += e; dprev = 0; }
    }
    if (v->ebuf) { t += dprev * v->cpb; stg[4] += dprev * v->cpb; }        /* the last band's drain */
    t += (512 + 12) * v->cpb; stg[5] += (512 + 12) * v->cpb;               /* CGRAM read and written, the header */
    return t;
}

/* the clocks the program's miss path (labels m0, m1, m2: project in line) takes, from the profile */
static double label_cost(const char *name) {
    int i, pc = 0, at = -1, end = -1, j;
    double c = 0;
    for (i = 0; i < G_NSRC; i++) {
        if (g_prog[i].op < 0) { if (at >= 0 && end < 0 && pc > at) end = pc; if (!strcmp(g_prog[i].lab, name)) at = pc; }
        else pc++;
    }
    if (at < 0) return -1;
    if (end < 0) end = pc;
    for (j = at; j < end; j++) c += g_pcc[j];
    return g_pcv[at] ? c / g_pcv[at] : -1;
}

#define NH 3
static const int HS[NH] = { 32, 24, 16 };

int main(int argc, char **argv) {
    const char *dir;
    int n, f, a, h, frames = 0;
    double cpb = 9, xf = 40, proj = 17;
    static bandrec BR[NH][12];
    static g_mach m;
    static tags t64, t128;
    static uint8_t *seen;
    if (argc < 3) { fprintf(stderr, "r3d_pipe <dir> N [-cpb C] [-xf X] [-proj P]\n"); return 2; }
    dir = argv[1]; n = atoi(argv[2]);
    for (a = 3; a + 1 < argc; a += 2) {
        if (!strcmp(argv[a], "-cpb")) cpb = atof(argv[a + 1]);
        else if (!strcmp(argv[a], "-xf")) xf = atof(argv[a + 1]);
        else if (!strcmp(argv[a], "-proj")) proj = atof(argv[a + 1]);
    }
    (void)proj;
    g_assemble();
    seen = (uint8_t *)malloc(65536);

    /* the variants: today's core, then the 3c front end (estimates) */
    variant V[] = {
        { "baseline (as built: 6 x 32, cache 64, encode buffered)", 32, 64, 0, 0, 1, 0, 0, 0 },
        { "+ clear on read (0 written behind the encoder)",          32, 64, 0, 1, 1, 0, 0, 0 },
        { "+ burst bus port (~6 clocks a byte)",                     32, 64, 0, 0, 1, 6, 0, 0 },
        { "- encode buffer (encode waits on the drain)",             32, 64, 0, 0, 0, 0, 0, 0 },
        { "cache 128 entries",                                       32, 128, 0, 0, 1, 0, 0, 0 },
        { "perfect reuse (bound: a vertex once a band)",             32, 0, 0, 0, 1, 0, 0, 0 },
        { "fused projection (2 more multipliers)",                   32, 64, 1, 0, 1, 0, 0, 0 },
        { "8 bands of 24 lines",                                     24, 64, 0, 0, 1, 0, 0, 0 },
        { "12 bands of 16 lines",                                    16, 64, 0, 0, 1, 0, 0, 0 },
        { "clear on read + burst + fused",                           32, 64, 1, 1, 1, 6, 0, 0 },
        { "3c: baseline (cache 64, transform on 1 multiplier)",      32, 64, 0, 0, 1, 0, 1, 0 },
        { "3c: + perfect reuse (grid patch row buffer, bound)",      32, 0, 0, 0, 1, 0, 1, 0 },
        { "3c: + fused projection",                                  32, 64, 1, 0, 1, 0, 1, 0 },
        { "3c: + transform on 2 multipliers (xf / 2)",               32, 64, 0, 0, 1, 0, 1, -1 },
        { "3c: + burst bus",                                         32, 64, 0, 0, 1, 6, 1, 0 },
        { "3c: all four + clear on read",                            32, 0, 1, 1, 1, 6, 1, -1 },
        { "3c: all four + clear on read, 8 x 24 lines",              24, 0, 1, 1, 1, 6, 1, -1 },
    };
    int nv = (int)(sizeof V / sizeof V[0]), k;
    for (k = 0; k < nv; k++) {
        if (V[k].cpb == 0) V[k].cpb = cpb;
        V[k].xf = V[k].xf < 0 ? xf / 2 : xf;
    }

    for (f = 0; f < n; f++) {
        char p[600];
        uint32_t len, n2, i;
        uint8_t *sc, *v2;
        int nd, ns, hk, f16, *reach, j;
        double fe[12] = { 0 }, fe_tot = 0;
        int fe_n = 0, fe_rows[12];
        FILE *fp;
        snprintf(p, sizeof p, "%s/f%03d.vtx", dir, f);
        if (!(sc = slurp(p, &len)) || memcmp(sc, "R3V1", 4)) { fprintf(stderr, "%s: missing\n", p); return 2; }
        snprintf(p, sizeof p, "%s/f%03d.fe", dir, f);
        if ((fp = fopen(p, "r"))) {
            char hd[16];
            if (fscanf(fp, "%15s %d", hd, &fe_n) == 2 && !strcmp(hd, "R3FE1"))
                for (j = 0; j < fe_n && j < 12; j++) {
                    long r, bl, sr, g, vv, kp, dr;
                    if (fscanf(fp, "%ld %ld %ld %ld %ld %ld %ld", &r, &bl, &sr, &g, &vv, &kp, &dr) != 7) break;
                    fe_rows[j] = (int)r; fe_tot += sr;
                    { int y; for (y = 0; y < 6; y++) if (r & (1 << y)) fe[y] += sr; }
                }
            fclose(fp);
        }
        nd = sc[4] | sc[5] << 8; ns = sc[6] | sc[7] << 8; hk = sc[10] | sc[11] << 8; f16 = sc[12] | sc[13] << 8;
        if (r3v_to_v2(sc, len, &v2, &n2)) { fprintf(stderr, "%s: no R3V2\n", p); return 2; }
        reach = (int *)malloc(sizeof(int) * (size_t)(nd + ns));
        for (h = 0; h < NH; h++) {
            int H = HS[h], nb = 192 / H;
            double reach_tot = 0, fe_rest = fe_tot;
            if (h == 0) { memcpy(Tc, g_pcc, sizeof Tc); memcpy(Tv, g_pcv, sizeof Tv); }
            for (i = 0; i < (uint32_t)(nd + ns); i++) reach[i] = bands_of(sc + R3B_HDR + i * R3V_REC, hk, f16, H);
            g_init(&m);
            g_load_frame(&m, f16, hk);
            for (j = 0; j < nb; j++) {
                bandrec *b = &BR[h][j];
                int y0 = j * H;
                uint16_t skipped = 0;
                b->n = 0; b->reach = 0;
                g_load_band(&m, y0, y0 + 31 < y0 + H - 1 ? y0 + 31 : y0 + H - 1);
                tags_clear(&t64); tags_clear(&t128); memset(seen, 0, 65536);
                for (i = 0; i < (uint32_t)(nd + ns); i++) {
                    const uint8_t *c2 = r3v2_call(v2, i);
                    callrec *c;
                    int32_t ix[3];
                    int fr[3], kk;
                    uint8_t dummy;
                    if (!((reach[i] >> j) & 1)) { if (skipped < 65535) skipped++; continue; }
                    if (b->n == b->cap) { b->cap = b->cap ? 2 * b->cap : 4096; b->c = (callrec *)realloc(b->c, sizeof(callrec) * (size_t)b->cap); }
                    c = &b->c[b->n++];
                    memset(c, 0, sizeof *c);
                    c->skipped = skipped; skipped = 0;
                    for (kk = 0; kk < 3; kk++) {
                        const uint8_t *vt;
                        ix[kk] = c2[8 + 2 * kk] | c2[9 + 2 * kk] << 8;
                        vt = v2 + R3B_HDR + R3V2_VTX * (uint32_t)ix[kk];
                        fr[kk] = r3b_s(vt + 6, 3) >= R3V_ZNEAR;
                    }
                    tags_call(&t64, 64, ix, fr, &c->m64, &c->m64f);
                    tags_call(&t128, 128, ix, fr, &c->m128, &c->m128f);
                    for (kk = 0; kk < 3; kk++)
                        if (!seen[ix[kk]]) { seen[ix[kk]] = 1; c->mid++; c->midf += (uint8_t)fr[kk]; }
                    (void)dummy;
                    g_load_call(&m, v2, c2);
                    m.cycles = 0;
                    cur = c; curH = H; cury0 = y0;
                    g_run(&m, on_rast, NULL);
                    c->eng = (float)m.cycles;
                }
                b->reach = b->n;
                reach_tot += b->n;
                if (h == 0) {
                    int q2;
                    for (q2 = 0; q2 < b->n; q2++) {
                        const callrec *c = &b->c[q2];
                        C_cb++; C_m64 += c->m64; C_m64f += c->m64f; C_m128 += c->m128; C_m128f += c->m128f;
                        C_mid += c->mid; C_midf += c->midf; C_rast += c->nr; C_eng += c->eng;
                    }
                }
            }
            if (h == 0) {
                int q3;
                for (q3 = 0; q3 < G_MAXPC; q3++) { P32c[q3] += g_pcc[q3] - Tc[q3]; P32v[q3] += g_pcv[q3] - Tv[q3]; }
                C_calls += nd + ns;
            }
            /* the front end's bytes a band: the model's own per pass for 32-line bands, else shared by reach */
            for (j = 0; j < nb; j++) {
                bandrec *b = &BR[h][j];
                if (H == 32 && fe_n == 6) b->fe_bytes = fe[j];
                else b->fe_bytes = reach_tot > 0 ? fe_rest * b->reach / reach_tot : 0;
            }
        }
        (void)fe_rows;
        /* the miss path's cost from the profile so far */
        {
            double c0 = label_cost("fm0"), c1 = label_cost("fm1"), c2 = label_cost("fm2"), s = 0;
            int nn = 0;
            if (c0 > 0) { s += c0; nn++; }
            if (c1 > 0) { s += c1; nn++; }
            if (c2 > 0) { s += c2; nn++; }
            if (nn) mcost = s / nn;
        }
        for (k = 0; k < nv; k++) {
            variant *v = &V[k];
            int hh;
            double eb, rb, bb, stg[6] = { 0 }, tt;
            for (hh = 0; hh < NH && HS[hh] != v->H; hh++) ;
            g_stall = 0;
            tt = replay(v, BR[hh], 192 / v->H, &eb, &rb, &bb, stg);
            v->s_stall += g_stall;
            v->sum += tt; if (tt > v->worst) v->worst = tt;
            v->s_clr += stg[0]; v->s_sky += stg[1]; v->s_geo += stg[2]; v->s_enc += stg[3]; v->s_tail += stg[4]; v->s_cg += stg[5];
            v->s_engb += eb; v->s_rasb += rb; v->s_busb += bb;
        }
        frames++;
        free(reach); free(sc); free(v2);
    }

    printf("r3d_pipe: %d frames of %s; 96 MHz; a bus byte %.0f clocks today; miss path (the fast path: point at it, project in place) %.0f clocks measured;\n"
           "  3c transform %.0f clocks a vertex (estimate)\n\n", frames, dir, cpb, mcost, xf);
    {
        double base = V[0].sum / frames, base3 = V[10].sum / frames;
        int mb = m9k_total(32, 64, 1, 10);
        printf("  %-56s %7s %7s %6s %5s %8s\n", "variant", "avg ms", "worst", "M9K", "dM9K", "ms/M9K");
        for (k = 0; k < nv; k++) {
            variant *v = &V[k];
            int mm = m9k_total(v->H, v->cache == 128 ? 128 : 64, v->ebuf, 10), dm = mm - mb;
            double avg = v->sum / frames, ref = v->scen ? base3 : base;
            char per[16] = "";
            if (dm) snprintf(per, sizeof per, "%+.2f", (ref - avg) / 96000.0 / dm);
            if (k == 10) printf("\n");
            printf("  %-56s %7.2f %7.2f %6d %+5d %8s\n", v->name, avg / 96000.0, v->worst / 96000.0, mm, dm, per);
        }
        printf("\n  where the average frame goes (ms): clear, sky rows, geometry (engine/raster/bus-bound), encode, last drain, CGRAM\n");
        for (k = 0; k < nv; k++) {
            variant *v = &V[k];
            if (k != 0 && k != 9 && k != 10 && k != 15) continue;
            printf("  %-40.40s clr %5.2f sky %4.2f geo %6.2f (engine %6.2f raster %5.2f bus-wait %5.2f; engine waiting on the raster %4.2f) enc %4.2f drain %4.2f cg %4.2f\n",
                   v->name, v->s_clr / frames / 96000.0, v->s_sky / frames / 96000.0, v->s_geo / frames / 96000.0,
                   v->s_engb / frames / 96000.0, v->s_rasb / frames / 96000.0, v->s_busb / frames / 96000.0, v->s_stall / frames / 96000.0,
                   v->s_enc / frames / 96000.0, v->s_tail / frames / 96000.0, v->s_cg / frames / 96000.0);
        }
        printf("\n  counts a frame (32-line bands): calls %.0f, call-bands %.0f (%.2f bands a call), triangles to the raster %.0f, "
               "engine %.0f clocks a call-band\n    corners missed: cache 64 %.0f (%.0f projected), cache 128 %.0f (%.0f), "
               "perfect reuse %.0f (%.0f); of %.0f corners\n",
               C_calls / frames, C_cb / frames, C_cb / (C_calls + 1e-9), C_rast / frames, C_eng / (C_cb + 1e-9),
               C_m64 / frames, C_m64f / frames, C_m128 / frames, C_m128f / frames, C_mid / frames, C_midf / frames, 3 * C_cb / frames);
        printf("  the engine's program, 32-line bands, a frame (each label to the next):\n");
        memcpy(g_pcc, P32c, sizeof P32c); memcpy(g_pcv, P32v, sizeof P32v);
        g_profile(stdout, frames);
        printf("\n  block RAM (M9K): the rest of the core %d, the engine's microcode + recip30 %d, its RF %d, tags 1; per band height\n",
               M9K_REST, M9K_GEO, m9k(512, 48));
        for (h = 0; h < NH; h++)
            printf("    %2d lines: Z %2d, colour %2d (11-bit, the new pixel: %2d), encode buffer %d -> total %d of 56\n", HS[h],
                   m9k(256 * HS[h], 16), m9k(256 * HS[h], 10), m9k(256 * HS[h], 11), m9k(30 * HS[h], 48), m9k_total(HS[h], 64, 1, 10));
        printf("    (Z/colour addressed {row, x}, 256 a row; 240 a row (a x 240 address): 32 lines Z %d colour %d)\n",
               m9k(240 * 32, 16), m9k(240 * 32, 10));
    }
    return 0;
}
