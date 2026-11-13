/* r3d_ge2two.c -- two calls at a time in the second geometry engine (docs/3d-core.md, "More levers"): the first
 * pass is waits one behind another (a call issues ~29 words in its 50 clocks), so what if a second call's words
 * issued in the first's waits? A model, not a machine: each call of a frame's first pass is run alone on the
 * simulator (the lean programs, r3d_ge2lean.c's, their waits fixed as the RTL would run them), its words taken
 * down as they issue (emu/r3d_ge2.h: e_trace), and the calls are then run two at a time by these rules:
 *
 *   one word issues a clock, the older call's first if both can;
 *   a call's word never sooner after its own last than it was alone (so its own results have landed);
 *   one result lands in the register file a clock: a word whose result would land in a taken clock waits;
 *   one sum of products: while a call is between a product and the last one chained onto it, the other issues
 *     no product;
 *   a call ends as it does alone (three clocks after its last word, and everything of its own landed); the next
 *     call in order takes the free place;
 *   and, with -dep, a call that reads a corner the other is still projecting (the reader's hit on a slot the
 *     call before it missed: a strip's next triangle) waits until that call has ended.
 *
 * What it leaves out: where the second call's registers would live (a second set of the call's words and
 * indexes), the lists' writer keeping the calls' order, the reader. Without -dep it is what calls with their
 * corners projected beforehand would do.
 *
 *   r3d_ge2two <world.r3w> <dir> N [-dep]
 *   gcc -O2 -o r3d_ge2two r3d_ge2two.c -lm
 * Public domain (CC0). No warranty. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "r3d_ge2lean.h"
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
static void no_rast(const g_mach *m, void *ctx) { (void)m; (void)ctx; }

/* a call as it ran alone: its words (gap: clocks after its own last word, 1 at least; the first: after its start) */
typedef struct { int first, n, end, slot[3], hit[3], stamp; } call_t;   /* end: its busy clocks alone */
typedef struct { unsigned char gap, lat, wr, mul, chn; } word_t;
static call_t *calls; static long ncalls, ccalls;
static word_t *words; static long nwords, cwords;

/* the calls from a to b, k at a time (1 or 2): the clocks to the last one's end */
static long run_stream(long a, long b, int k, int dep) {
    enum { RING = 256 };
    static long taken[RING];
    long c = 0, next = a, i;
    struct { long call, w, last, endat; int busy, chain; long lastland; } th[2];
    for (i = 0; i < RING; i++) taken[i] = -1;
    memset(th, 0, sizeof th);
    for (;;) {
        int t, issued = 0, order[2] = { 0, 1 };
        /* the free places take the next calls in order */
        for (t = 0; t < k; t++)
            if (!th[t].busy && next < b) {
                const call_t *q = &calls[next];
                int o = 1 - t, wait = 0;
                if (dep && k == 2 && th[o].busy && !q->stamp) {   /* a corner the other is still projecting */
                    const call_t *p = &calls[th[o].call];
                    int x, y;
                    for (x = 0; x < 3; x++) for (y = 0; y < 3; y++) if (!p->stamp && q->hit[x] && !p->hit[y] && q->slot[x] == p->slot[y]) wait = 1;
                }
                if (wait) continue;
                th[t].busy = 1; th[t].call = next++; th[t].w = 0; th[t].last = c - 1; th[t].lastland = 0; th[t].chain = 0; th[t].endat = -1;
            }
        if (!th[0].busy && !(k == 2 && th[1].busy)) { if (next >= b) break; }
        if (k == 2 && th[0].busy && th[1].busy && th[1].call < th[0].call) { order[0] = 1; order[1] = 0; }
        for (t = 0; t < k && !issued; t++) {
            int id = order[t], o = 1 - id;
            const call_t *q;
            const word_t *wd;
            if (!th[id].busy || th[id].endat >= 0) continue;
            q = &calls[th[id].call];
            if (th[id].w == q->n) continue;
            wd = &words[q->first + th[id].w];
            if (c < th[id].last + wd->gap) continue;
            if (wd->wr && taken[(c + wd->lat) % RING] == c + wd->lat) continue;
            if (wd->mul && !wd->chn && k == 2 && th[o].busy && th[o].chain) continue;   /* the other's sum is open */
            if (wd->mul && wd->chn && k == 2 && th[o].busy && th[o].chain) continue;
            if (wd->wr) { taken[(c + wd->lat) % RING] = c + wd->lat; if (c + wd->lat > th[id].lastland) th[id].lastland = c + wd->lat; }
            th[id].last = c; th[id].w++;
            /* its sum stays open while its next word chains onto it */
            th[id].chain = wd->mul && th[id].w < q->n && words[q->first + th[id].w].chn;
            issued = 1;
            if (th[id].w == q->n) th[id].endat = (c + 3 > th[id].lastland + 1 ? c + 3 : th[id].lastland + 1);   /* (its last word is its DONE) */
        }
        c++;
        for (t = 0; t < k; t++) if (th[t].busy && th[t].endat >= 0 && c >= th[t].endat) th[t].busy = 0;
        if (c > 2000000000L) { fprintf(stderr, "r3d_ge2two: the stream doesn't end\n"); exit(2); }
    }
    return c;
}

int main(int argc, char **argv) {
    static g_mach ml;
    uint32_t wl, fl;
    uint8_t *wb, *fb;
    r3f_world W;
    int n, f, l_tri, l_st, dep = argc > 4 && !strcmp(argv[4], "-dep");
    double alone = 0, one = 0, two = 0, ncall = 0, nword = 0, ndep = 0;
    if (argc < 4) { fprintf(stderr, "r3d_ge2two <world.r3w> <dir> N [-dep]\n"); return 2; }
    wb = slurp(argv[1], &wl);
    if (!wb || r3f_world_open(wb, wl, &W)) { fprintf(stderr, "%s: not a world's image\n", argv[1]); return 2; }
    n = atoi(argv[3]);
    e_assemble();
    l_tri = e_label("ltri"); l_st = e_label("lstamp");
    e_extra[0] = l_tri; e_extra[1] = l_st; e_nextra = 2;
    e_real = 1;
    e_pad_program();
    e_tracecap = 4096; e_trace = (e_tr *)malloc(sizeof(e_tr) * e_tracecap);
    for (f = 0; f < n; f++) {
        char p[600];
        r3f_frame F;
        r3f_out o = { NULL, 0, 0 };
        long done = 0, i;
        snprintf(p, sizeof p, "%s/f%03d.fin", argv[2], f);
        fb = slurp(p, &fl);
        if (!fb || fl < R3F_HDR || r3f_frame_read(fb, &F) < 0) { fprintf(stderr, "%s: not a frame\n", p); return 2; }
        r3f_ground_tree(&W, &F, &o);
        e_init(&ml);
        g_load_frame(&ml, (int)r3f_le(fb + 172, 4) * 16, 0);
        ncalls = 0; nwords = 0;
        while (done < (long)o.n) {
            long c = (long)o.n - done > 16000 ? 16000 : (long)o.n - done;
            uint8_t *sc = (uint8_t *)calloc(1, R3B_HDR + R3F_LEN + (size_t)c * R3V_REC + 1), *v2;
            uint32_t vl;
            memcpy(sc, "R3F1", 4);
            memcpy(sc + R3B_HDR + R3F_LEN, o.p + (size_t)done * R3V_REC, (size_t)c * R3V_REC);
            sc[4] = (uint8_t)c; sc[5] = (uint8_t)(c >> 8);
            if (r3v_to_v2(sc, R3B_HDR + R3F_LEN + (uint32_t)c * R3V_REC, &v2, &vl)) { fprintf(stderr, "r3d_ge2two: a scene's vertices past 65,535\n"); return 2; }
            g_load_band(&ml, 0, 191);
            for (i = 0; i < c; i++) {
                const uint8_t *r = o.p + (size_t)(done + i) * R3V_REC;
                call_t *q;
                int k, st = (r[1] & 0x80) != 0;
                long prev = -1;
                if (ncalls == ccalls) { ccalls = ccalls ? ccalls * 2 : 65536; calls = (call_t *)realloc(calls, sizeof *calls * ccalls); }
                q = &calls[ncalls++];
                g_load_call(&ml, v2, r3v2_call(v2, (uint32_t)i));
                q->stamp = st;
                for (k = 0; k < 3; k++) { q->slot[k] = (int)ml.rf[B0 + k]; q->hit[k] = (int)ml.rf[W0 + 3 * k + 1]; }
                ml.cycles = 0; e_start = st ? l_st : l_tri; e_ntrace = 0; ml.rf[HOLD] = 0;
                e_run(&ml, no_rast, NULL);
                if (e_ntrace >= e_tracecap) { fprintf(stderr, "r3d_ge2two: a call of over %d words\n", e_tracecap); return 2; }
                q->first = (int)nwords; q->n = e_ntrace; q->end = (int)ml.cycles;
                if (nwords + e_ntrace > cwords) { cwords = (nwords + e_ntrace) * 2 + 65536; words = (word_t *)realloc(words, sizeof *words * cwords); }
                for (k = 0; k < e_ntrace; k++) {
                    word_t *wd = &words[nwords++];
                    long g = e_trace[k].t - prev;
                    wd->gap = (unsigned char)(g < 1 ? 1 : g > 250 ? 250 : g); wd->lat = e_trace[k].lat; wd->wr = e_trace[k].wr; wd->mul = e_trace[k].mul; wd->chn = e_trace[k].chn;
                    prev = e_trace[k].t;
                }
                alone += ml.cycles;
            }
            free(sc); free(v2);
            done += c;
        }
        {   /* (how many calls read a corner the call before them projects) */
            long j;
            for (j = 1; j < ncalls; j++) {
                const call_t *q = &calls[j], *pp = &calls[j - 1];
                int x, y, w = 0;
                for (x = 0; x < 3; x++) for (y = 0; y < 3; y++) if (!q->stamp && !pp->stamp && q->hit[x] && !pp->hit[y] && q->slot[x] == pp->slot[y]) w = 1;
                ndep += w;
            }
        }
        one += run_stream(0, ncalls, 1, 0);
        two += run_stream(0, ncalls, 2, dep);
        ncall += ncalls; nword += nwords;
        free(o.p); free(fb);
    }
    if (!n) return 2;
    printf("r3d_ge2two: %s, %d frames, the first pass by the lean programs: %.0f calls a frame, %.1f words a call\n", argv[2], n, ncall / n, nword / ncall);
    printf("  alone, by the simulator: %.2f ms a frame; the model one at a time: %.2f ms (the two must agree); two at a time%s: %.2f ms (%.2fx)\n",
           alone / n / 96000.0, one / n / 96000.0, dep ? ", a call waiting for a corner the other projects" : "", two / n / 96000.0, two ? one / two : 0);
    printf("  %.0f calls a frame read a corner the call before them projects\n", ndep / n);
    return 0;
}
