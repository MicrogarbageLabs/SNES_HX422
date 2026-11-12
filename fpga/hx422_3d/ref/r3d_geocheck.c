/* r3d_geocheck.c -- the geometry engine's program (emu/r3d_geo.h) against the setup's specification
 * (emu/r3d_back.h, r3v_tris, itself checked against the model by r3d_backcheck -v).
 *   r3d_geocheck <dir> N            the model's frames: <dir>/fNNN.vtx and .prec (r3d_ref -tridump)
 *   r3d_geocheck -s a.vtx a.prec    one scene (r3d_vtxgen's)
 *   r3d_geocheck -hex <folder>      write hx_3d_geo_uc.hex (the microcode), hx_3d_geo_rt.hex (recip30's
 *                                   table) and hx_3d_geo_rf.hex (the
 *                                   register file's first contents) for hx_3d_geo.v
 *   r3d_geocheck -v2 a.vtx b.vt2    convert an R3V1 scene to R3V2 (numbered corners: what the core reads); an R3F1
 *                                   (the colour families) to R3F2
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

typedef struct { r3b_tri t[4]; int n; } pieces;
static void grab(const g_mach *m, void *ctx) {
    pieces *p = (pieces *)ctx;
    if (p->n < 4) g_tri(m, &p->t[p->n]);
    p->n++;
}

static long calls, tris, cyc_all, hits, misses, privs;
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
        int n = r3v_tris(r, sc[10] | sc[11] << 8, sc[12] | sc[13] << 8, want);
        got.n = 0;
        g_load_call(&m, v2, r3v2_call(v2, i));
        m.cycles = 0;
        g_run(&m, grab, &got);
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
    return bad ? 1 : 0;
}
