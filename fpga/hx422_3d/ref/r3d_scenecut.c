/* r3d_scenecut.c -- a smaller scene for a quicker bench: the first D triangles that draw and the first
 * C casters of a .tri, written as <out>.tri with its record <out>.prec from the back end's specification
 * (emu/r3d_back.h), in the scene's own parity.
 *   gcc -O2 -o r3d_scenecut r3d_scenecut.c && ./r3d_scenecut f010.tri D C out
 * Public domain (CC0). No warranty. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../../emu/r3d_back.h"

int main(int argc, char **argv) {
    static uint8_t sc[600000], out[600000], rec[R3B_REC];
    FILE *f;
    long n;
    int nd, ns, d, c, i;
    char p[600];
    if (argc < 5) { fprintf(stderr, "r3d_scenecut in.tri D C out\n"); return 2; }
    f = fopen(argv[1], "rb");
    if (!f) { fprintf(stderr, "no %s\n", argv[1]); return 2; }
    n = (long)fread(sc, 1, sizeof sc, f);
    fclose(f);
    nd = sc[4] | sc[5] << 8; ns = sc[6] | sc[7] << 8;
    d = atoi(argv[2]); c = atoi(argv[3]);
    if (d > nd) d = nd;
    if (c > ns) c = ns;
    memcpy(out, sc, R3B_HDR);
    out[4] = (uint8_t)d; out[5] = (uint8_t)(d >> 8); out[6] = (uint8_t)c; out[7] = (uint8_t)(c >> 8);
    memcpy(out + R3B_HDR, sc + R3B_HDR, (size_t)d * R3B_TRI);
    for (i = 0; i < c; i++)
        memcpy(out + R3B_HDR + (size_t)(d + i) * R3B_TRI, sc + R3B_HDR + (size_t)(nd + i) * R3B_TRI, R3B_TRI);
    n = R3B_HDR + (long)(d + c) * R3B_TRI;
    if (r3b_render(out, (uint32_t)n, rec, -1)) { fprintf(stderr, "not a scene\n"); return 1; }
    snprintf(p, sizeof p, "%s.tri", argv[4]);
    f = fopen(p, "wb"); fwrite(out, 1, (size_t)n, f); fclose(f);
    snprintf(p, sizeof p, "%s.prec", argv[4]);
    f = fopen(p, "wb"); fwrite(rec, 1, R3B_REC, f); fclose(f);
    printf("%s: %d triangles, %d casters, %ld bytes\n", argv[4], d, c, n);
    return 0;
}
