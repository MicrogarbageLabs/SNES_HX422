/* r3d_ge2cost.c -- the second geometry engine (emu/r3d_ge2.h: another instruction set on the same register file
 * and the same rules) against the engine as built (emu/r3d_geo.h), call by call: the same triangles and stamps to
 * the raster, field for field as the raster's registers hold them (g_tri, g_stamp), and each one's clocks by its
 * simulator. On the model's .fin (r3d_ref -tinpack -frontdump: each band's calls), or on random calls (corners
 * about the near plane, off the guard band, slivers; stamps).
 *
 *   r3d_ge2cost <dir> N [options]        N frames of a flight
 *   r3d_ge2cost -rand K [SEED] [options] K random calls (in groups of 500, each its own band or the whole screen)
 *     -real     the waits fixed in the program (each word's pad, by the program's flow: what the RTL runs), not
 *               counted as they fall: any wait the pads don't cover is an error
 *     -vec FILE the calls as the bench's vectors (tb/hx_3d_ge2_tb.v), with -real (a flight: its first frame)
 *     -bypass   one bypass in the pipeline: results readable two clocks sooner, a taken branch one cheaper
 *     -lat ALU MUL MSU RCP BRANCH   other distances
 *     -wide     two instructions a clock (an estimate: the same program, paired where its order allows)
 *     -break    a planted fault (a clamp one short): the check must fail
 *     -p        the clocks by the program's labels
 *   r3d_ge2cost -hex    writes hx_3d_ge2_uc.hex (the microcode, 512 x 54), hx_3d_ge2_rf.hex (the register
 *                       file's constants) and hx_3d_ge2.vh (the entries) for hx_3d_ge2.v, here
 *   gcc -O2 -o r3d_ge2cost r3d_ge2cost.c
 * Public domain (CC0). No warranty. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../../emu/r3d_ge2.h"

typedef struct { int n, st[4]; r3b_tri t[4]; r3b_stamp s[4]; int64_t o[4][O_NF]; } cap;
static void cap_fn(const g_mach *m, void *ctx) {
    cap *c = (cap *)ctx;
    if (c->n < 4) {
        memset(&c->t[c->n], 0, sizeof c->t[0]); memset(&c->s[c->n], 0, sizeof c->s[0]);
        c->st[c->n] = (m->out[O_FLAGS] & 0x80) != 0;
        if (c->st[c->n]) g_stamp(m, &c->s[c->n]); else g_tri(m, &c->t[c->n]);
        memcpy(c->o[c->n], m->out, sizeof c->o[0]);
    }
    c->n++;
}

/* the bench's vectors (tb/hx_3d_ge2_tb.v): 0 a w: an RF write; 1 e: run from e; 2 f0..: a RAST's fields; 3 c: done,
   busy's clocks; 4: the end, then the RF's 512 words */
static FILE *vecf;
static int64_t vsnap[G_RFN];
#define M48 0xFFFFFFFFFFFFULL
static void vec_snap(const g_mach *m) { if (vecf) memcpy(vsnap, m->rf, sizeof vsnap); }
static void vec_diff(const g_mach *m) {
    int w;
    if (vecf) for (w = 0; w < G_RFN; w++) if (m->rf[w] != vsnap[w]) fprintf(vecf, "0 %x %012llx\n", w, (unsigned long long)m->rf[w] & M48);
}
static long le(const uint8_t *p, int n) { long v = 0; int i; for (i = 0; i < n; i++) v |= (long)p[i] << (8 * i); return v; }

static g_mach mo, mn;
static const char *nm[3] = { "ground+rest", "tree triangles", "stamps" };
static double OC[3], NC[3], K[3], D[3], fo, fn;
static long bad, shown, ncut;

/* one call: the engine as built, the second, what each sent the raster */
static void one_call(const uint8_t *v2, uint32_t i, int kd, const char *where) {
    cap co, cn;
    int j, same;
    co.n = cn.n = 0;
    g_load_call(&mo, v2, r3v2_call(v2, i));
    mo.cycles = 0;
    g_run(&mo, cap_fn, &co);
    vec_snap(&mn); g_load_call(&mn, v2, r3v2_call(v2, i)); vec_diff(&mn);
    if (!(mn.rf[FLAGS] & 0x80) && mn.rf[W0 + 2] + mn.rf[W0 + 5] + mn.rf[W0 + 8] != 3) ncut++;
    mn.cycles = 0;
    if (e_run(&mn, cap_fn, &cn)) { fprintf(stderr, "r3d_ge2cost: a call the second engine's program doesn't run\n"); exit(2); }
    if (vecf) {
        int q, w;
        fprintf(vecf, "1 %x\n", (mn.rf[FLAGS] & 0x80) ? e_entry_st : e_entry);
        for (q = 0; q < cn.n && q < 4; q++) {
            fprintf(vecf, "2");
            for (w = 0; w < O_NF; w++) fprintf(vecf, " %012llx", (unsigned long long)cn.o[q][w] & M48);
            fprintf(vecf, "\n");
        }
        fprintf(vecf, "3 %lx\n", mn.cycles);
    }
    same = co.n == cn.n;
    for (j = 0; same && j < co.n && j < 4; j++)
        same = co.st[j] == cn.st[j] && (co.st[j] ? !memcmp(&co.s[j], &cn.s[j], sizeof co.s[0]) : !memcmp(&co.t[j], &cn.t[j], sizeof co.t[0]));
    if (!same) {
        bad++;
        if (shown++ < 8) {
            fprintf(stderr, "%s call %u (%s): the engine %d to the raster, the second %d\n", where, i, nm[kd], co.n, cn.n);
            if (co.n && cn.n && co.st[0] && cn.st[0])
                fprintf(stderr, "  stamp: px0 %d/%d py0 %d/%d dh %d/%d iz %d/%d su %lld/%lld sv %lld/%lld box %d-%d,%d-%d / %d-%d,%d-%d trunk %d,%d,%d / %d,%d,%d\n",
                        co.s[0].px0, cn.s[0].px0, co.s[0].py0, cn.s[0].py0, co.s[0].dh, cn.s[0].dh, co.s[0].iz, cn.s[0].iz,
                        (long long)co.s[0].su, (long long)cn.s[0].su, (long long)co.s[0].sv, (long long)cn.s[0].sv,
                        co.s[0].xa, co.s[0].xb, co.s[0].ya, co.s[0].yb, cn.s[0].xa, cn.s[0].xb, cn.s[0].ya, cn.s[0].yb,
                        co.s[0].tx0, co.s[0].tx1, co.s[0].ty1, cn.s[0].tx0, cn.s[0].tx1, cn.s[0].ty1);
            else if (co.n && cn.n && !co.st[0] && !cn.st[0])
                fprintf(stderr, "  triangle: box %d-%d,%d-%d / %d-%d,%d-%d x %lld,%lld,%lld / %lld,%lld,%lld y %lld,%lld,%lld / %lld,%lld,%lld iz0 %lld/%lld a16 %lld/%lld mw0 %lld/%lld s %d/%d f %d/%d\n",
                        co.t[0].px0, co.t[0].px1, co.t[0].py0, co.t[0].py1, cn.t[0].px0, cn.t[0].px1, cn.t[0].py0, cn.t[0].py1,
                        (long long)co.t[0].x[0], (long long)co.t[0].x[1], (long long)co.t[0].x[2], (long long)cn.t[0].x[0], (long long)cn.t[0].x[1], (long long)cn.t[0].x[2],
                        (long long)co.t[0].y[0], (long long)co.t[0].y[1], (long long)co.t[0].y[2], (long long)cn.t[0].y[0], (long long)cn.t[0].y[1], (long long)cn.t[0].y[2],
                        (long long)co.t[0].iz0, (long long)cn.t[0].iz0, (long long)co.t[0].a16, (long long)cn.t[0].a16,
                        (long long)co.t[0].mw0, (long long)cn.t[0].mw0, co.t[0].s, cn.t[0].s, co.t[0].f, cn.t[0].f);
        }
    }
    OC[kd] += mo.cycles; NC[kd] += mn.cycles; K[kd]++; D[kd] += co.n;
    fo += mo.cycles; fn += mn.cycles;
}

/* k calls (41 B each) as the engine's scene, the vertices numbered */
static uint8_t *scene_of(const uint8_t *recs, long k, uint8_t **sc) {
    uint8_t *v2;
    uint32_t vl;
    *sc = (uint8_t *)calloc(1, R3B_HDR + R3F_LEN + (size_t)k * R3V_REC + 1);
    memcpy(*sc, "R3F1", 4);
    memcpy(*sc + R3B_HDR + R3F_LEN, recs, (size_t)k * R3V_REC);
    (*sc)[4] = (uint8_t)k; (*sc)[5] = (uint8_t)(k >> 8);
    if (k > 65535 || r3v_to_v2(*sc, R3B_HDR + R3F_LEN + (uint32_t)k * R3V_REC, &v2, &vl)) { fprintf(stderr, "a band's calls or vertices past 65,535\n"); exit(2); }
    return v2;
}
static void frame(int f16, int hz) {
    g_load_frame(&mo, f16, hz);
    vec_snap(&mn); g_load_frame(&mn, f16, hz); vec_diff(&mn);
}
static void band(int y0, int y1) {
    g_load_band(&mo, y0, y1);
    vec_snap(&mn); g_load_band(&mn, y0, y1); vec_diff(&mn);
}

/* random calls */
static uint32_t rs = 0x1234567;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5; return rs; }
static int rr(int lo, int hi) { return lo + (int)(rnd() % (uint32_t)(hi - lo + 1)); }
static void put(uint8_t *p, long v, int n) { int i; for (i = 0; i < n; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static void rand_vertex(uint8_t *p) {       /* cx, cy, cz: mostly in front, a quarter about or behind the near plane, a few far off the screen */
    int k = rr(0, 99), cz, sp;
    cz = k < 55 ? rr(300, 40000) : k < 70 ? rr(216, 300) : k < 85 ? rr(-3000, 256) : k < 95 ? rr(256, 2000) : rr(30000, 200000);
    sp = (cz < 400 ? 400 : cz) * (rr(0, 19) ? 1 : 40);
    put(p, rr(-sp, sp), 3); put(p + 3, rr(-sp, sp), 3); put(p + 6, cz, 3);
}
static void rand_test(long kn) {
    enum { NV = 600, GRP = 500 };
    static uint8_t vt[NV][9];
    uint8_t *recs = (uint8_t *)calloc((size_t)GRP, R3V_REC), *sc, *v2;
    long done = 0;
    int i, k;
    for (i = 0; i < NV; i++) rand_vertex(vt[i]);
    g_init(&mo); e_init(&mn);
    while (done < kn) {
        int f16 = 16 * rr(150, 400), whole = rr(0, 2) == 0, b = rr(0, 11);
        if (rr(0, 3) == 0) for (i = 0; i < NV / 4; i++) rand_vertex(vt[rr(0, NV - 1)]);
        frame(f16, rr(0, 3) ? rr(0, 200) : 0);
        for (i = 0; i < GRP; i++) {
            uint8_t *r = recs + (size_t)i * R3V_REC;
            memset(r, 0, R3V_REC);
            if (rr(0, 3) == 0) {                /* a scaled stamp's record */
                int cz = rr(300, 150000), sp = cz * (rr(0, 9) ? 1 : 3), cc = cz + rr(-200, 200);
                r[1] = 0x80; r[2] = (uint8_t)rr(0, R3M_N - 1); r[3] = (uint8_t)rr(0, 7);
                put(r + 4, rr(0, 9) ? rr(40, 3000) : rr(0, 65535), 2);
                k = rr(0, 9) ? rr(20, 1500) : rr(0, 65535); r[6] = (uint8_t)k; r[40] = (uint8_t)(k >> 8);
                put(r + 8, rr(-sp, sp), 3); put(r + 11, rr(-sp, sp), 3); put(r + 14, cz, 3);
                put(r + 25, rr(0, 9) ? (cc > 0 ? cc : cz) : rr(1, 200000), 3);
                put(r + 30, rr(-sp, sp), 3); put(r + 33, rr(-sp, sp), 3); put(r + 36, rr(0, 5) ? cz + rr(-300, 300) : rr(-500, 600), 3);
                r[17] = (uint8_t)rr(0, 48); r[18] = (uint8_t)rr(0, 48); r[28] = (uint8_t)rr(0, 48); r[29] = (uint8_t)rr(0, 48); r[39] = (uint8_t)rr(0, 48);
            } else {
                int v0 = rr(0, NV - 1);
                r[1] = (uint8_t)rr(0, 127); r[2] = (uint8_t)rr(0, 255); r[3] = (uint8_t)rr(0, 15); r[4] = (uint8_t)rr(0, 60);
                r[5] = (uint8_t)rr(0, 20); r[6] = (uint8_t)rr(0, 255);
                for (k = 0; k < 3; k++) {
                    int v = k == 0 ? v0 : rr(0, 4) ? (v0 + rr(1, 6)) % NV : rr(0, NV - 1);
                    memcpy(r + 8 + 11 * k, vt[v], 9);
                    put(r + 17 + 11 * k, rr(0, 2) ? rr(0, 4095) : rr(0, 2) ? 4096 : rr(-200, 6000), 2);
                }
            }
        }
        v2 = scene_of(recs, GRP, &sc);
        band(whole ? 0 : b * 16, whole ? 191 : b * 16 + 15);
        for (i = 0; i < GRP; i++) one_call(v2, (uint32_t)i, (recs[(size_t)i * R3V_REC + 1] & 0x80) ? 2 : 0, "random");
        free(sc); free(v2);
        done += GRP;
    }
    free(recs);
}

int main(int argc, char **argv) {
    double worst_o = 0, worst_n = 0;
    long kn = 0;
    int n = 0, f, a, prof = 0, kd, first = 3;
    if (argc == 2 && !strcmp(argv[1], "-hex")) {
        int k = e_hex("hx_3d_ge2_uc.hex", "hx_3d_ge2_rf.hex", "hx_3d_ge2.vh");
        if (k < 0) { fprintf(stderr, "r3d_ge2cost: the .hex files can't be written\n"); return 2; }
        printf("hx_3d_ge2_uc.hex: %d words of the 512; hx_3d_ge2_rf.hex; hx_3d_ge2.vh\n", k);
        return 0;
    }
    if (argc < 3) { fprintf(stderr, "r3d_ge2cost <dir> N | -rand K [SEED]  [-real] [-vec FILE] [-bypass] [-lat ALU MUL MSU RCP BRANCH] [-wide] [-break] [-p] | -hex\n"); return 2; }
    if (!strcmp(argv[1], "-rand")) {
        kn = atol(argv[2]);
        if (argc > 3 && argv[3][0] != '-') { rs = (uint32_t)strtoul(argv[3], 0, 0) | 1; first = 4; }
    } else n = atoi(argv[2]);
    for (a = first; a < argc; a++) {
        if (!strcmp(argv[a], "-bypass")) { e_L.la = 3; e_L.lm = 7; e_L.ls = 8; e_L.lr = 5; e_L.brp = 2; e_L.jp = 2; }
        else if (!strcmp(argv[a], "-lat") && a + 5 < argc) {
            e_L.la = atoi(argv[a + 1]); e_L.lm = atoi(argv[a + 2]); e_L.ls = atoi(argv[a + 3]); e_L.lr = atoi(argv[a + 4]); e_L.brp = atoi(argv[a + 5]);
            a += 5;
        } else if (!strcmp(argv[a], "-wide")) e_W = 2;
        else if (!strcmp(argv[a], "-break")) e_break = 1;
        else if (!strcmp(argv[a], "-real")) e_real = 1;
        else if (!strcmp(argv[a], "-vec") && a + 1 < argc) {
            vecf = fopen(argv[++a], "w");
            if (!vecf) { fprintf(stderr, "r3d_ge2cost: %s can't be written\n", argv[a]); return 2; }
            e_real = 1;
            if (n > 1) n = 1;
        } else if (!strcmp(argv[a], "-p")) prof = 1;
    }
    if (e_real) {
        int i, sum = e_pad_program(), mx = 0, nz = 0;
        for (i = 0; i < e_n; i++) { if (e_pad[i] > mx) mx = e_pad[i]; nz += e_pad[i] != 0; }
        printf("the waits fixed in the program: %d clocks on %d of its %d words (the most on one: %d)\n", sum, nz, e_n, mx);
    }
    if (kn) { rand_test(kn); n = 1; worst_o = fo; worst_n = fn; }
    else for (f = 0; f < n; f++) {
        char p[600];
        FILE *fp;
        long l, all, nb, b, i;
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
        g_init(&mo); e_init(&mn);
        fo = fn = 0;
        frame((int)le(fb + 172, 4) * 16, 0);
        for (b = 0; b < nb; b++) {
            long k = le(cnt + 4 * b, 4);
            uint8_t *sc, *v2 = scene_of(mc, k, &sc);
            char where[40];
            snprintf(where, sizeof where, "f%03d band %ld", f, b);
            band((int)b * 16, (int)b * 16 + 15);
            for (i = 0; i < k; i++) {
                const uint8_t *r = mc + (size_t)i * R3V_REC;
                kd = (r[1] & 0x80) ? 2 : ((r[7] >> 4) == fb[348] || (r[7] >> 4) == fb[349] || (r[7] >> 4) == fb[350]) ? 1 : 0;
                one_call(v2, (uint32_t)i, kd, where);
            }
            mc += (size_t)k * R3V_REC;
            free(sc); free(v2);
        }
        if (fo > worst_o) worst_o = fo;
        if (fn > worst_n) worst_n = fn;
        free(fb);
    }
    if (!n) return 2;
    if (vecf) {
        int w;
        fprintf(vecf, "4\n");
        for (w = 0; w < G_RFN; w++) fprintf(vecf, "%012llx\n", (unsigned long long)mn.rf[w] & M48);
        fclose(vecf);
    }
    if (kn) printf("%ld random calls; %d instruction%s a clock; results readable after: ALU %d, MUL %d, MSU %d, RCP %d clocks; a taken branch %d more\n",
                   kn, e_W, e_W > 1 ? "s" : "", e_L.la, e_L.lm, e_L.ls, e_L.lr, e_L.brp);
    else printf("%s, %d frames, a frame; %d instruction%s a clock; results readable after: ALU %d, MUL %d, MSU %d, RCP %d clocks; a taken branch %d more\n",
                argv[1], n, e_W, e_W > 1 ? "s" : "", e_L.la, e_L.lm, e_L.ls, e_L.lr, e_L.brp);
    for (kd = 0; kd < 3; kd++)
        if (K[kd]) printf("  %-14s %6.0f call-bands (%5.0f to the raster): the engine %6.1f clocks each, %5.2f ms; the second %6.1f, %5.2f ms (%.2fx)\n",
                          nm[kd], K[kd] / n, D[kd] / n, OC[kd] / K[kd], OC[kd] / n / 96000.0, NC[kd] / K[kd], NC[kd] / n / 96000.0, NC[kd] ? OC[kd] / NC[kd] : 0);
    printf("  all: the engine %.2f ms a frame (worst %.2f), the second %.2f (worst %.2f): %.2fx; %.0f calls a frame with a corner behind the near plane; waited for an operand %.0f clocks a frame, for a port or the order %.0f, held back by the pads %.0f\n",
           (OC[0] + OC[1] + OC[2]) / n / 96000.0, worst_o / 96000.0, (NC[0] + NC[1] + NC[2]) / n / 96000.0, worst_n / 96000.0,
           (OC[0] + OC[1] + OC[2]) / (NC[0] + NC[1] + NC[2]), (double)ncut / n, (double)e_waits / n, (double)e_wport / n, (double)e_pads / n);
    printf("  %ld call-bands differ: %s\n", bad, bad ? "FAIL" : "the same triangles and stamps, field for field");
    if (prof) { printf("  the second engine's program, a frame:\n"); e_profile(stdout, n); }
    return bad != 0;
}
