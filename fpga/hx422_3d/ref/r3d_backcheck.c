/* r3d_backcheck.c -- the core's renderer as specified (emu/r3d_back.h) against the model.
 *   r3d_backcheck <dir> N [-v] [-break K]
 * Every <dir>/fNNN.tri a `r3d_ref -tridump -nosky fly <dir> N` wrote, rendered, must be its fNNN.prec
 * byte for byte (step 3a, the back end). With -v, step 3b's setup too: each fNNN.vtx (the frame's
 * camera-space triangle() calls) set up must give the .tri's triangles exactly, in order, and the .vtx
 * rendered must be the .prec, with its band bytes and with them ignored.
 * -break K plants a fault in what it checks, and it must then fail: 1 a tie goes to the later
 * triangle, 2 a forest's crease darkens more than plain ground, 3 the sky's dither turned, 4 the
 * shadow window's near side twice as deep (a window one unit wider changed no frame of 40: too weak
 * a fault to test anything); -v's, 5 the haze from the depths' sum >> 9, 6 a cut corner keeps the
 * front one's opacity or blend, 7 the guard band ignored, 8 a scaled stamp a row too high.
 *   gcc -O2 -o r3d_backcheck r3d_backcheck.c && ./r3d_backcheck <dir> N
 * The flights it passes (2026-11-08, 40 frames each): plain; -forestpath; -sun -sprites;
 * -clouds; -sun -forestpath -sprites -clouds (5,879 triangles, 347 casters, a 287 KB scene).
 * Public domain (CC0). No warranty. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../../emu/r3d_back.h"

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

static int differ(const uint8_t *a, const uint8_t *b, uint32_t n, uint32_t *first) {
    uint32_t k, d = 0;
    for (k = 0; k < n; k++) if (a[k] != b[k]) { if (!d) *first = k; d++; }
    return (int)d;
}

int main(int argc, char **argv) {
    static uint8_t rec[R3B_REC];
    int n, f, a, bad = 0, nmax = 0, smax = 0, vmode = 0, vmax = 0;
    long nstamps = 0, tri_bytes_max = 0, vtx_bytes_max = 0, calls = 0, pieces = 0, c_clip = 0, c_clipw = 0, c_guard = 0, c_back = 0;
    if (argc < 3) { fprintf(stderr, "r3d_backcheck <dir> N [-v] [-break K]\n"); return 2; }
    n = atoi(argv[2]);
    for (a = 3; a < argc; a++) {
        if (!strcmp(argv[a], "-v")) vmode = 1;
        else if (!strcmp(argv[a], "-break") && a + 1 < argc) r3b_break = atoi(argv[++a]);
    }
    for (f = 0; f < n; f++) {
        char p[600];
        uint32_t ns, np, nv = 0, first = 0;
        uint8_t *sc, *pr, *vx = NULL;
        int d, stamps = 0;
        if (vmode) {                                     /* (scaled stamps in the .vtx: the .tri has none, so its record isn't the frame's) */
            uint32_t q, nq;
            snprintf(p, sizeof p, "%s/f%03d.vtx", argv[1], f); vx = slurp(p, &nv);
            nq = vx && nv >= R3B_HDR ? (uint32_t)((vx[4] | vx[5] << 8) + (vx[6] | vx[7] << 8)) : 0;
            for (q = 0; q < nq && r3v_base(vx) + (q + 1) * R3V_REC <= nv; q++) stamps += vx[r3v_base(vx) + q * R3V_REC + 1] >> 7;
            free(vx); vx = NULL; nstamps += stamps;
        }
        snprintf(p, sizeof p, "%s/f%03d.tri", argv[1], f); sc = slurp(p, &ns);
        snprintf(p, sizeof p, "%s/f%03d.prec", argv[1], f); pr = slurp(p, &np);
        if (!sc || !pr || np != R3B_REC) { fprintf(stderr, "f%03d: missing\n", f); return 2; }
        memset(rec, 0xA5, sizeof rec);
        if (r3b_render(sc, ns, rec, -1)) { fprintf(stderr, "f%03d: not a scene\n", f); return 2; }
        if (!stamps && (d = differ(rec, pr, R3B_REC, &first)) != 0) { bad++; printf("f%03d: %d bytes differ, the first at %u\n", f, d, first); }
        if (getenv("BACKOUT")) {                         /* (to look at a difference: the record as rendered, <dir>/fNNN.brec) */
            FILE *o;
            snprintf(p, sizeof p, "%s/f%03d.brec", argv[1], f);
            if ((o = fopen(p, "wb"))) { fwrite(rec, 1, R3B_REC, o); fclose(o); }
        }
        if (vmode) {
            int nd = sc[4] | sc[5] << 8, nst = sc[6] | sc[7] << 8, vd, vs, i, got = 0, wrong = -1, mask;
            uint32_t thdr = R3B_HDR + (sc[3] == '2' ? R3F_LEN : 0);   /* (R3T2: past the tables) */
            snprintf(p, sizeof p, "%s/f%03d.vtx", argv[1], f); vx = slurp(p, &nv);
            if (!vx || nv < R3B_HDR || (memcmp(vx, "R3V1", 4) && memcmp(vx, "R3F1", 4))) { fprintf(stderr, "f%03d: no .vtx\n", f); return 2; }
            vd = vx[4] | vx[5] << 8; vs = vx[6] | vx[7] << 8;
            /* the setup: the pieces, in order, are the model's set-up triangles */
            r3v_n_clip = r3v_n_clipw = r3v_n_guard = r3v_n_back = 0;
            for (i = 0; i < vd + vs; i++) {
                r3b_tri t[2];
                uint8_t b[R3B_TRI];
                int k, m = vx[r3v_base(vx) + (uint32_t)i * R3V_REC + 1] & 0x80 ? 0 : r3v_tris(vx + r3v_base(vx) + (uint32_t)i * R3V_REC, vx[10] | vx[11] << 8, vx[12] | vx[13] << 8, t);
                for (k = 0; k < m; k++, got++) {
                    r3b_put(&t[k], b);
                    if (got >= nd + nst || (i < vd) != (got < nd)) { if (wrong < 0) wrong = got; continue; }
                    if (wrong < 0 && memcmp(b, sc + thdr + (uint32_t)got * R3B_TRI, R3B_TRI)) {
                        int q;
                        wrong = got;
                        printf("f%03d: call %d's piece %d (triangle %d) isn't the model's:\n  got ", f, i, k, got);
                        for (q = 0; q < R3B_TRI; q++) printf("%02x", b[q]);
                        printf("\n  want ");
                        for (q = 0; q < R3B_TRI; q++) printf("%02x", sc[thdr + (uint32_t)got * R3B_TRI + q]);
                        printf("\n");
                    }
                }
            }
            c_clip += r3v_n_clip; c_clipw += r3v_n_clipw; c_guard += r3v_n_guard; c_back += r3v_n_back;
            if (got != nd + nst || wrong >= 0) {
                bad++;
                printf("f%03d: the setup gave %d triangles (the model %d), the first wrong %d\n", f, got, nd + nst, wrong);
            }
            for (mask = 0; mask < 2; mask++) {
                memset(rec, 0xA5, sizeof rec);
                if (r3b_render_x(vx, nv, rec, -1, mask)) { fprintf(stderr, "f%03d: the .vtx isn't a scene\n", f); return 2; }
                if ((d = differ(rec, pr, R3B_REC, &first)) != 0) {
                    bad++;
                    printf("f%03d: the .vtx%s: %d bytes differ, the first at %u\n", f, mask ? " (no band bytes)" : "", d, first);
                }
            }
            calls += vd + vs; pieces += got;
            if (vd + vs > vmax) vmax = vd + vs;
            if ((long)nv > vtx_bytes_max) vtx_bytes_max = nv;
            free(vx);
        }
        if ((sc[4] | sc[5] << 8) > nmax) nmax = sc[4] | sc[5] << 8;
        if ((sc[6] | sc[7] << 8) > smax) smax = sc[6] | sc[7] << 8;
        if ((long)ns > tri_bytes_max) tri_bytes_max = ns;
        free(sc); free(pr);
    }
    if (vmode) printf("  -v: %ld calls set up into %ld triangles; most calls %d, .vtx %ld B; in the setup check:"
                      " %ld cut at the near plane (%ld with w changing), %ld pieces off the guard band, %ld facing away\n",
                      calls, pieces, vmax, vtx_bytes_max, c_clip, c_clipw, c_guard, c_back);
    if (nstamps) printf("  %ld scaled stamps' records in the .vtx's (the .tri's own records not compared: they have none)\n", nstamps);
    printf("r3d_backcheck: %d frames, %d checks failed; most triangles %d, casters %d, scene %ld B: %s\n",
           n, bad, nmax, smax, tri_bytes_max, bad ? "FAIL" : "PASS");
    return bad ? 1 : 0;
}
