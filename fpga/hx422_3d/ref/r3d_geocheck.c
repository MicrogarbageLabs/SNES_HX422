/* r3d_geocheck.c -- the geometry engine's program (emu/r3d_geo.h) against the setup's specification
 * (emu/r3d_back.h, r3v_tris, itself checked against the model by r3d_backcheck -v).
 *   r3d_geocheck <dir> N            the model's frames: <dir>/fNNN.vtx and .prec (r3d_ref -tridump)
 *   r3d_geocheck -s a.vtx a.prec    one scene (r3d_vtxgen's)
 *   r3d_geocheck -hex <folder>      write hx_3d_geo_uc.hex (the microcode), hx_3d_geo_rt.hex (recip30's
 *                                   table) and hx_3d_geo_rf.hex (the
 *                                   register file's first contents) for hx_3d_geo.v; hx_3d_masters.hex and
 *                                   hx_3d_stamp.vh (the scaled stamps' masters) for hx_3d_rast.v
 *   r3d_geocheck -v2 a.vtx b.vt2    convert an R3V1 scene to R3V2 (numbered corners: what the core reads); an R3F1
 *                                   (the colour families) to R3F2
 *   r3d_geocheck -cut a.vtx K b.vtx b.prec   every Kth call of a scene, and its record by the specification
 *   r3d_geocheck -pack a.prec a.frec  a record as the families' player takes it (what the core writes)
 * Each R3V1 scene is converted to R3V2 (r3v_to_v2) and run as the core runs it: the reader's cache of
 * projected corners carried from call to call. Every call, with the band all the screen, must hand the
 * raster exactly the triangles r3v_tris sets up from the R3V1 call, in order; the scene rendered
 * through the engine band by band must be the record, with the band bytes and without. It reports the
 * engine's clocks (an estimate) a call and the cache's hits.
 *   gcc -O2 -o r3d_geocheck r3d_geocheck.c
 * Public domain (CC0). No warranty. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../../emu/r3d_geo.h"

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

typedef struct { r3b_tri t[4]; r3b_stamp s; int n; } pieces;
static void grab(const g_mach *m, void *ctx) {
    pieces *p = (pieces *)ctx;
    if (m->out[O_FLAGS] & 0x80) g_stamp(m, &p->s);
    else if (p->n < 4) g_tri(m, &p->t[p->n]);
    p->n++;
}

static long calls, tris, cyc_all, hits, misses, privs, stamps, stamps_out, cyc_st;
static int scene(const char *vp, const char *pp) {
    static uint8_t rec[R3B_REC];
    static g_mach m;
    uint32_t nv, np, n2, i, k;
    uint8_t *sc = slurp(vp, &nv), *pr = slurp(pp, &np), *v2;
    int nd, ns, bad = 0, mask;
    if (!sc || !pr || np != R3B_REC || nv < R3B_HDR || (memcmp(sc, "R3V1", 4) && memcmp(sc, "R3F1", 4))) { fprintf(stderr, "%s: missing or not a scene\n", vp); exit(2); }
    if (r3v_to_v2(sc, nv, &v2, &n2)) { fprintf(stderr, "%s: no R3V2 (past 65,535 vertices?)\n", vp); exit(2); }
    nd = sc[4] | sc[5] << 8; ns = sc[6] | sc[7] << 8;
    g_init(&m);
    g_load_frame(&m, sc[12] | sc[13] << 8, sc[10] | sc[11] << 8);
    g_load_band(&m, 0, 191);
    for (i = 0; i < (uint32_t)(nd + ns); i++) {
        const uint8_t *r = sc + r3v_base(sc) + i * R3V_REC;
        r3b_tri want[2];
        pieces got;
        int n;
        got.n = 0;
        g_load_call(&m, v2, r3v2_call(v2, i));
        m.cycles = 0;
        g_run(&m, grab, &got);
        if (r[1] & 0x80) {                               /* a scaled stamp's record: what r3v_stamp sets up, field for field */
            r3b_stamp ws;
            const r3b_stamp *g = &got.s;
            int j, same;
            n = r3v_stamp(r, sc[10] | sc[11] << 8, sc[12] | sc[13] << 8, &ws);
            stamps++; stamps_out += n; cyc_st += m.cycles;
            if (got.n != n) { if (bad++ < 4) printf("%s: record %u: the engine gave %d stamps, the setup %d\n", vp, i, got.n, n); continue; }
            if (!n) continue;
            same = g->m == ws.m && g->q == ws.q && g->px0 == ws.px0 && g->py0 == ws.py0 && g->dh == ws.dh && g->iz == ws.iz
                && g->tx0 == ws.tx0 && g->tx1 == ws.tx1 && g->ty1 == ws.ty1 && g->xa == ws.xa && g->xb == ws.xb
                && g->ya == ws.ya && g->yb == ws.yb && g->su == ws.su && g->sv == ws.sv;
            for (j = 0; j < 5; j++) same = same && g->l[j] == ws.l[j];
            if (!same && bad++ < 4)
                printf("%s: record %u, a stamp, differs: engine px0 %d py0 %d dh %d iz %d tx %d..%d ty1 %d box %d..%d %d..%d su %lld sv %lld l %d %d %d %d %d\n"
                       "    setup px0 %d py0 %d dh %d iz %d tx %d..%d ty1 %d box %d..%d %d..%d su %lld sv %lld l %d %d %d %d %d\n", vp, i,
                       g->px0, g->py0, g->dh, g->iz, g->tx0, g->tx1, g->ty1, g->xa, g->xb, g->ya, g->yb, (long long)g->su, (long long)g->sv, g->l[0], g->l[1], g->l[2], g->l[3], g->l[4],
                       ws.px0, ws.py0, ws.dh, ws.iz, ws.tx0, ws.tx1, ws.ty1, ws.xa, ws.xb, ws.ya, ws.yb, (long long)ws.su, (long long)ws.sv, ws.l[0], ws.l[1], ws.l[2], ws.l[3], ws.l[4]);
            continue;
        }
        n = r3v_tris(r, sc[10] | sc[11] << 8, sc[12] | sc[13] << 8, want);
        cyc_all += m.cycles; calls++; tris += n;
        if (got.n != n) { if (bad++ < 4) printf("%s: call %u: the engine gave %d triangles, the setup %d\n", vp, i, got.n, n); continue; }
        for (k = 0; k < (uint32_t)n; k++) {
            uint8_t a[R3B_TRI], b[R3B_TRI];
            int q;
            r3b_put(&got.t[k], a); r3b_put(&want[k], b);
            if (memcmp(a, b, R3B_TRI)) {
                if (bad++ < 4) {
                    printf("%s: call %u piece %u differs:\n  engine ", vp, i, k);
                    for (q = 0; q < R3B_TRI; q++) printf("%02x", a[q]);
                    printf("\n  setup  ");
                    for (q = 0; q < R3B_TRI; q++) printf("%02x", b[q]);
                    printf("\n");
                }
                break;
            }
        }
    }
    hits += m.hits; misses += m.misses; privs += m.privs;
    for (mask = 0; mask < 2; mask++) {
        uint32_t d = 0;
        memset(rec, 0xA5, sizeof rec);
        if (g_render(v2, n2, rec, -1, mask) < 0) { fprintf(stderr, "%s: not a scene\n", vp); exit(2); }
        for (k = 0; k < R3B_REC; k++) d += rec[k] != pr[k];
        if (d) { bad++; printf("%s: rendered through the engine%s, %u bytes differ\n", vp, mask ? " (no band bytes)" : "", d); }
    }
    free(sc); free(pr); free(v2);
    return bad;
}

int main(int argc, char **argv) {
    int bad = 0, f, n;
    g_assemble();
    for (f = 0; f < R3M_N; f++) if (R3M_TRQ[f]) { fprintf(stderr, "r3d_geocheck: master %d's tip isn't in its first row: the engine's stamp program takes it there\n", f); return 2; }
    if (argc == 3 && !strcmp(argv[1], "-hex")) {
        char p[600];
        FILE *o;
        int i;
        snprintf(p, sizeof p, "%s/hx_3d_geo_uc.hex", argv[2]);
        o = fopen(p, "w"); if (!o) { fprintf(stderr, "can't write %s\n", p); return 2; }
        for (i = 0; i < G_MAXPC; i++) fprintf(o, "%09llx\n", (unsigned long long)(i < g_ncode ? g_word(&g_code[i]) : 0));
        fclose(o);
        snprintf(p, sizeof p, "%s/hx_3d_geo_rf.hex", argv[2]);
        o = fopen(p, "w"); if (!o) { fprintf(stderr, "can't write %s\n", p); return 2; }
        for (i = 0; i < G_RFN; i++) fprintf(o, "%012llx\n", (unsigned long long)(g_rf_init(i) & 0xFFFFFFFFFFFFULL));
        fclose(o);
        snprintf(p, sizeof p, "%s/hx_3d_geo_rt.hex", argv[2]);   /* recip30's table: 2^20 / m, m = 512..1023 */
        o = fopen(p, "w"); if (!o) { fprintf(stderr, "can't write %s\n", p); return 2; }
        for (i = 0; i < 512; i++) fprintf(o, "%03x\n", (1u << 20) / (512u + (unsigned)i));
        fclose(o);
        /* the scaled stamps': the masters' pixels (16,384 x 3 bits) and, for hx_3d_rast.v, the program's entry and
           the masters' constants */
        if (sizeof R3M_PX > 16384) { fprintf(stderr, "the masters are past 16,384 pixels\n"); return 2; }
        snprintf(p, sizeof p, "%s/hx_3d_masters.hex", argv[2]);
        o = fopen(p, "w"); if (!o) { fprintf(stderr, "can't write %s\n", p); return 2; }
        for (i = 0; i < 16384; i++) fprintf(o, "%x\n", i < (int)sizeof R3M_PX ? R3M_PX[i] : 0);
        fclose(o);
        snprintf(p, sizeof p, "%s/hx_3d_stamp.vh", argv[2]);
        o = fopen(p, "w"); if (!o) { fprintf(stderr, "can't write %s\n", p); return 2; }
        fprintf(o, "// hx_3d_stamp.vh -- made by r3d_geocheck -hex (emu/r3d_geo.h, emu/r3d_masters.h): the scaled stamp's\n"
                   "// program's entry and its masters' constants (k: 0 KH, 1 KW, 2 ACQ, 3 the width, 4 the rows), their\n"
                   "// pixels' offsets. Included inside hx_3d_rast.v.\n");
        fprintf(o, "localparam [9:0] G_ENTRY_ST = 10'd%d;\n", g_entry_st);
        fprintf(o, "localparam [9:0] G_ENTRY_SPH = 10'd%d;   // the tree walk's sphere (hx_3d_walk.v)\n", g_entry_sph);
        fprintf(o, "function [14:0] st_k(input [4:0] m, input [2:0] k);\n  case ({m, k})\n");
        for (i = 0; i < R3M_N; i++) {
            long v[5] = { R3M_KH[i], R3M_KW[i], R3M_ACQ[i], R3M_W[i], R3M_ROWS[i] };
            int k;
            for (k = 0; k < 5; k++) {
                if (v[k] < 0 || v[k] > 32767) { fprintf(stderr, "master %d's constant %d is past 15 bits\n", i, k); return 2; }
                fprintf(o, "    8'd%d: st_k = 15'd%ld;\n", i * 8 + k, v[k]);
            }
        }
        fprintf(o, "    default: st_k = 15'd0;\n  endcase\nendfunction\n");
        fprintf(o, "function [13:0] st_off(input [4:0] m);\n  case (m)\n");
        for (i = 0; i < R3M_N; i++) fprintf(o, "    5'd%d: st_off = 14'd%d;\n", i, R3M_OFF[i]);
        fprintf(o, "    default: st_off = 14'd0;\n  endcase\nendfunction\n");
        fclose(o);
        printf("r3d_geocheck: %d words of microcode (entry %d), the register file and recip30's table written to %s\n",
               g_ncode, g_entry, argv[2]);
        return 0;
    }
    if (argc == 4 && !strcmp(argv[1], "-v2")) {
        uint32_t nv, n2;
        uint8_t *sc = slurp(argv[2], &nv), *v2;
        FILE *o;
        if (!sc || r3v_to_v2(sc, nv, &v2, &n2)) { fprintf(stderr, "%s: not an R3V1 scene\n", argv[2]); return 2; }
        o = fopen(argv[3], "wb"); if (!o) { fprintf(stderr, "can't write %s\n", argv[3]); return 2; }
        fwrite(v2, 1, n2, o); fclose(o);
        printf("r3d_geocheck: %s, %u B -> %s, %u B (%u vertices)\n", argv[2], nv, argv[3], n2, r3v2_nv(v2));
        return 0;
    }
    if (argc == 6 && !strcmp(argv[1], "-cut")) {         /* every Kth call of a scene (a bench's memory is small), and its record by the specification */
        static uint8_t rec[R3B_REC];
        uint32_t nv, i, hb, nd, ns, od = 0, os = 0;
        uint8_t *sc = slurp(argv[2], &nv), *o;
        int k = atoi(argv[3]);
        FILE *f2;
        if (!sc || nv < R3B_HDR || (memcmp(sc, "R3V1", 4) && memcmp(sc, "R3F1", 4)) || k < 1) { fprintf(stderr, "%s: not an R3V1 scene\n", argv[2]); return 2; }
        hb = r3v_base(sc); nd = sc[4] | sc[5] << 8; ns = sc[6] | sc[7] << 8;
        o = (uint8_t *)malloc(nv);
        memcpy(o, sc, hb);
        for (i = 0; i < nd + ns; i++)
            if (i % (uint32_t)k == 0) { memcpy(o + hb + (od + os) * R3V_REC, sc + hb + i * R3V_REC, R3V_REC); if (i < nd) od++; else os++; }
        o[4] = (uint8_t)od; o[5] = (uint8_t)(od >> 8); o[6] = (uint8_t)os; o[7] = (uint8_t)(os >> 8);
        nv = hb + (od + os) * R3V_REC;
        if (r3b_render(o, nv, rec, -1) < 0) { fprintf(stderr, "the cut scene doesn't render\n"); return 2; }
        f2 = fopen(argv[4], "wb"); if (!f2) return 2;
        fwrite(o, 1, nv, f2); fclose(f2);
        f2 = fopen(argv[5], "wb"); if (!f2) return 2;
        fwrite(rec, 1, sizeof rec, f2); fclose(f2);
        printf("r3d_geocheck: every %d of %s: %u calls that draw, %u casters\n", k, argv[2], od, os);
        return 0;
    }
    if (argc == 4 && !strcmp(argv[1], "-pack")) {        /* a record as the families' player takes it (the core writes that) */
        static uint8_t out[R3B_FREC];
        uint32_t np;
        uint8_t *pr = slurp(argv[2], &np);
        FILE *o;
        if (!pr || np != R3B_REC) { fprintf(stderr, "%s: not a record\n", argv[2]); return 2; }
        r3b_pack_fam(pr, out);
        o = fopen(argv[3], "wb"); if (!o) { fprintf(stderr, "can't write %s\n", argv[3]); return 2; }
        fwrite(out, 1, sizeof out, o); fclose(o);
        return 0;
    }
    if (argc == 4 && !strcmp(argv[1], "-s")) bad = scene(argv[2], argv[3]);
    else if (argc == 3) {
        n = atoi(argv[2]);
        for (f = 0; f < n; f++) {
            char a[600], b[600];
            snprintf(a, sizeof a, "%s/f%03d.vtx", argv[1], f);
            snprintf(b, sizeof b, "%s/f%03d.prec", argv[1], f);
            bad += scene(a, b);
        }
    } else { fprintf(stderr, "r3d_geocheck <dir> N | -s a.vtx a.prec | -hex <folder> | -v2 a.vtx b.vt2\n"); return 2; }
    printf("r3d_geocheck: %d words of microcode; %ld calls, %ld triangles, ~%ld clocks a call; corners: %.1f%% hits, "
           "%.1f%% in their own slot: %s\n", g_ncode, calls, tris, calls ? cyc_all / calls : 0,
           100.0 * hits / (hits + misses + privs + 1e-9), 100.0 * privs / (hits + misses + privs + 1e-9), bad ? "FAIL" : "PASS");
    if (stamps) printf("  of them %ld scaled stamps' records, %ld set up, ~%ld clocks each\n", stamps, stamps_out, cyc_st / stamps);
    return bad ? 1 : 0;
}
