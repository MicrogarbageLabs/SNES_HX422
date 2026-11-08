/* r3d_backcheck.c -- the back end's specification (emu/r3d_back.h) against the model: every
 * <dir>/fNNN.tri a `r3d_ref -tridump -nosky fly <dir> N` wrote, rendered, must be its fNNN.prec
 * byte for byte. -break K plants a fault in the renderer it checks, and it must then fail:
 * 1 a tie goes to the later triangle, 2 a forest's crease darkens more than plain ground,
 * 3 the sky's dither turned, 4 the shadow window's near side twice as deep. (A window one
 * unit wider changed no frame of 40: too weak a fault to test anything.)
 *   gcc -O2 -o r3d_backcheck r3d_backcheck.c && ./r3d_backcheck <dir> N
 * The flights it passes (2026-11-08, 40 frames each): plain; -forestpath; -sun -sprites;
 * -clouds; -sun -forestpath -sprites -clouds (5,879 triangles, 347 casters, a 287 KB scene). */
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

int main(int argc, char **argv) {
    static uint8_t rec[R3B_REC];
    int n, f, bad = 0, nmax = 0, smax = 0;
    long tri_bytes_max = 0;
    if (argc < 3) { fprintf(stderr, "r3d_backcheck <dir> N [-break K]\n"); return 2; }
    n = atoi(argv[2]);
    if (argc > 4 && !strcmp(argv[3], "-break")) r3b_break = atoi(argv[4]);
    for (f = 0; f < n; f++) {
        char p[600];
        uint32_t ns, np, k, diff = 0, first = 0;
        uint8_t *sc, *pr;
        snprintf(p, sizeof p, "%s/f%03d.tri", argv[1], f); sc = slurp(p, &ns);
        snprintf(p, sizeof p, "%s/f%03d.prec", argv[1], f); pr = slurp(p, &np);
        if (!sc || !pr || np != R3B_REC) { fprintf(stderr, "f%03d: missing\n", f); return 2; }
        memset(rec, 0xA5, sizeof rec);
        if (r3b_render(sc, ns, rec, -1)) { fprintf(stderr, "f%03d: not a scene\n", f); return 2; }
        for (k = 0; k < R3B_REC; k++) if (rec[k] != pr[k]) { if (!diff) first = k; diff++; }
        if (diff) { bad++; printf("f%03d: %u bytes differ, the first at %u\n", f, diff, first); }
        if ((sc[4] | sc[5] << 8) > nmax) nmax = sc[4] | sc[5] << 8;
        if ((sc[6] | sc[7] << 8) > smax) smax = sc[6] | sc[7] << 8;
        if ((long)ns > tri_bytes_max) tri_bytes_max = ns;
        free(sc); free(pr);
    }
    printf("r3d_backcheck: %d frames, %d differ; most triangles %d, casters %d, scene %ld B: %s\n",
           n, bad, nmax, smax, tri_bytes_max, bad ? "FAIL" : "PASS");
    return bad ? 1 : 0;
}
