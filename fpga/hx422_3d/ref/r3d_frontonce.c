/* r3d_frontonce.c -- the front end's own work a frame, counted three ways from its specification
 * (emu/r3d_front.h's counters: directory entries looked up, boxes tested, fields and whole bytes read,
 * points transformed) and the calls it makes: every tile in reach with no culling; the whole screen as one
 * band (rows 0..192), the culling on: what one walk a frame would do; the 12 bands one after another, as
 * the specification's walk does today (docs/3d-core.md, "Once a frame, not once a band").
 *   r3d_frontonce <world.r3w> <dir> N      (the image and the .fin of r3d_frontcheck)
 *   gcc -O2 -o r3d_frontonce r3d_frontonce.c -lm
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
    uint32_t wl, fl;
    uint8_t *wb, *fb;
    r3f_world W;
    int n, f, k;
    double tot[3][7];
    static const char *nm[3] = { "every tile in reach, no culling", "the whole screen as one band", "the 12 bands, one after another" };
    if (argc < 4) { fprintf(stderr, "r3d_frontonce <world.r3w> <dir> N\n"); return 2; }
    wb = slurp(argv[1], &wl);
    if (!wb || r3f_world_open(wb, wl, &W)) { fprintf(stderr, "%s: not a world's image\n", argv[1]); return 2; }
    n = atoi(argv[3]);
    memset(tot, 0, sizeof tot);
    for (f = 0; f < n; f++) {
        char p[600];
        r3f_frame F;
        r3f_out o = { NULL, 0, 0 };
        int b;
        snprintf(p, sizeof p, "%s/f%03d.fin", argv[2], f);
        fb = slurp(p, &fl);
        if (!fb || fl < R3F_HDR || r3f_frame_read(fb, &F) < 0) { fprintf(stderr, "%s: not a frame\n", p); return 2; }
        for (k = 0; k < 3; k++) {
            long calls = 0;
            memset(&r3f_n, 0, sizeof r3f_n);
            if (k == 0) { F.cull = 0; F.y0 = 0; F.y1 = 192; o.n = 0; r3f_ground(&W, &F, &o); calls = o.n; }
            if (k == 1) { F.cull = 1; F.y0 = 0; F.y1 = 192; o.n = 0; r3f_ground(&W, &F, &o); calls = o.n; }
            if (k == 2) for (b = 0; b < 12; b++) { F.cull = 1; F.y0 = b * 16; F.y1 = b * 16 + 16; o.n = 0; r3f_ground(&W, &F, &o); calls += o.n; }
            tot[k][0] += r3f_n.dir; tot[k][1] += r3f_n.box; tot[k][2] += r3f_n.fields; tot[k][3] += r3f_n.bits; tot[k][4] += r3f_n.bytes; tot[k][5] += r3f_n.xf; tot[k][6] += calls;
        }
        free(o.p); free(fb);
    }
    for (k = 0; k < 3; k++)
        printf("%-34s %7.0f directory entries, %6.0f boxes, %7.0f fields (%5.1f KB), %5.1f KB whole, %6.0f points, %6.0f calls\n", nm[k],
               tot[k][0] / n, tot[k][1] / n, tot[k][2] / n, tot[k][3] / n / 8192, tot[k][4] / n / 1024, tot[k][5] / n, tot[k][6] / n);
    return 0;
}
