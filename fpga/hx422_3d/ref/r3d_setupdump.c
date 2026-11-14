/* r3d_setupdump.c -- the front end's per-frame setup as the specification has it (emu/r3d_front.h: r3f_levels,
 * r3f_level, r3f_bigfar), written as test vectors for the core's setup unit (fpga/hx422_lean/hx_3d_setup.v):
 * a frame's inputs, the levels' thresholds and their divisions, and for a window of tiles the level and whether
 * a 2 x 2 large tile is far.
 *
 *   r3d_setupdump <dir> N [window=48] > setup.vec
 *   gcc -O2 -o r3d_setupdump r3d_setupdump.c -lm
 *
 * Vector lines (decimal):
 *   F alt8 R0 R1 R2 W0 W1 W2 t ux8 uz8
 *   L rt8_0 rt8_1 rt8_2 hi8_0 hi8_1 hi8_2 lo8_0 lo8_1 lo8_2 rw_0 rw_1 rw_2
 *   T tx tz level bigfar        (tile origins, tiles of 16 cells; bigfar for a 2 x 2 large tile at tx tz)
 * Public domain (CC0). No warranty. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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

int main(int argc, char **argv) {
    int n, f, win = 48, T = 16, tx, tz, L;
    r3f_world W;
    if (argc < 3) { fprintf(stderr, "r3d_setupdump <dir> N [window]\n"); return 2; }
    n = atoi(argv[2]);
    if (argc > 3) win = atoi(argv[3]);
    memset(&W, 0, sizeof W);
    W.t = T; W.tf = 64;                                   /* the large tile: 4 x 4 tiles (the world's tf / t = 4, as walkdump reads it) */
    for (f = 0; f < n; f++) {
        char p[600];
        r3f_frame F;
        r3f_lev V;
        uint8_t *fb;
        uint32_t fl;
        int cx, cz;
        snprintf(p, sizeof p, "%s/f%03d.fin", argv[1], f);
        fb = slurp(p, &fl);
        if (!fb || fl < R3F_HDR || r3f_frame_read(fb, &F) < 0) { fprintf(stderr, "%s: not a frame\n", p); return 2; }
        r3f_levels(&F, T, &V);
        printf("F %lld %d %d %d %d %d %d %d %lld %lld\n", (long long)F.alt8, F.R[0], F.R[1], F.R[2], F.W[0], F.W[1], F.W[2], T,
               (long long)F.ux8, (long long)F.uz8);
        printf("L %lld %lld %lld %lld %lld %lld %lld %lld %lld %lld %lld %lld\n",
               (long long)V.rt8[0], (long long)V.rt8[1], (long long)V.rt8[2], (long long)V.hi8[0], (long long)V.hi8[1], (long long)V.hi8[2],
               (long long)V.lo8[0], (long long)V.lo8[1], (long long)V.lo8[2], (long long)V.rw[0], (long long)V.rw[1], (long long)V.rw[2]);
        cx = (int)(F.ux8 >> 8); cz = (int)(F.uz8 >> 8);
        for (tz = cz / T - win / T; tz <= cz / T + win / T; tz++)
            for (tx = cx / T - win / T; tx <= cx / T + win / T; tx++) {
                L = r3f_level(&F, &V, T, tx, tz);
                printf("T %d %d %d %d\n", tx, tz, L, r3f_bigfar(&F, &V, &W, tx, tz));
            }
        free(fb);
    }
    return 0;
}
