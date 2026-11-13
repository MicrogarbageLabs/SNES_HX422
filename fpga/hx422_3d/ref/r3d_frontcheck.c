/* r3d_frontcheck.c -- the core's front end as specified (emu/r3d_front.h) against the model.
 *   r3d_frontcheck <world.r3w> <dir> N [-break K]
 * The world's image (r3d_ref ... -tinpackfile world.r3w) and each <dir>/fNNN.fin (r3d_ref ... -tinpack -frontdump
 * fly <dir> N: the frame's camera and the calls as the model makes them from the pack: the ground's, the baked
 * pieces', the low woods' bodies', the pines', every tile in reach). The front end, given the image and the .fin's head, must make the same calls, in the same order, byte
 * for byte.
 * -break K plants a fault, and it must then fail: 1 the slide a 256th off, 2 a strip's second code's corners
 * turned, 3 the flat ground's light left out, 4 the skirts' drop a unit less, 5 the sway's second sine at
 * the first's rate, 6 a low wood's body's shadow flag dropped, 7 a band's first row 4 lines high (culls too
 * little: more calls than the model's), 8 a pine's own light offset left out, 9 a scaled stamp's trunk's light,
 * 10 a scaled stamp's trunk's foot, worked from its tip, a 256th of a cell too deep.
 *   gcc -O2 -o r3d_frontcheck r3d_frontcheck.c -lm
 * Public domain (CC0). No warranty. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static int brk;
#define R3F_BRK brk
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
    int n, f, bad = 0;
    long calls = 0, all = 0, culled = 0, r3f_tgrid = 0, r3f_grid_bytes = 0;
    double tot[6] = { 0, 0, 0, 0, 0, 0 };
    if (argc < 4) { fprintf(stderr, "r3d_frontcheck <world.r3w> <dir> N [-break K]\n"); return 2; }
    if (argc >= 6 && !strcmp(argv[4], "-break")) brk = atoi(argv[5]);
    wb = slurp(argv[1], &wl);
    if (!wb || r3f_world_open(wb, wl, &W)) { fprintf(stderr, "%s: not a world's image\n", argv[1]); return 2; }
    n = atoi(argv[3]);
    for (f = 0; f < n; f++) {
        char p[600];
        r3f_frame F;
        r3f_out o = { NULL, 0, 0 };
        int want;
        uint32_t i;
        snprintf(p, sizeof p, "%s/f%03d.fin", argv[2], f);
        fb = slurp(p, &fl);
        if (!fb || fl < R3F_HDR || (want = r3f_frame_read(fb, &F)) < 0) { fprintf(stderr, "%s: not a frame\n", p); return 2; }
        if (brk == 4) F.drop8[0] -= 256, F.drop8[1] -= 256, F.drop8[2] -= 256, F.drop8[3] -= 256;
        {   /* every tile in reach; then each band's, the culling on */
            const uint8_t *mc = fb + R3F_HDR, *cnt = mc + (size_t)want * R3F_CALL;
            int nb = (int)r3f_le(fb + 168, 4), b;
            for (b = -1; b < nb; b++) {
                if (b >= 0) { F.cull = 1; F.y0 = b * 16 - (brk == 7 ? 4 : 0); F.y1 = b * 16 + 16; want = (int)r3f_le(cnt + 4 * b, 4); o.n = 0; }
                if (b == 0) memset(&r3f_n, 0, sizeof r3f_n), r3f_tgrid = 0;
                if (b >= 0) r3f_tgrid += r3f_grid_bytes;
                r3f_ground(&W, &F, &o);
                if (b == nb - 1) { tot[0] += r3f_n.fields; tot[1] += r3f_n.bits; tot[2] += r3f_n.bytes; tot[3] += r3f_n.dir; tot[4] += r3f_n.box; tot[5] += r3f_n.xf; }
                calls += o.n;
                if (b >= 0) culled += o.n; else all += o.n;
                if ((int)o.n != want) { printf("f%03d band %d: %u calls, the model's %d\n", f, b, o.n, want); bad++; }
                else
                    for (i = 0; i < o.n; i++)
                        if (memcmp(o.p + (size_t)i * R3F_CALL, mc + (size_t)i * R3F_CALL, R3F_CALL)) {
                            const uint8_t *x = o.p + (size_t)i * R3F_CALL, *y = mc + (size_t)i * R3F_CALL;
                            int k;
                            printf("f%03d band %d: call %u of %u differs\n  front:", f, b, i, o.n);
                            for (k = 0; k < R3F_CALL; k++) printf(" %02x", x[k]);
                            printf("\n  model:");
                            for (k = 0; k < R3F_CALL; k++) printf(" %02x", y[k]);
                            printf("\n");
                            bad++;
                            break;
                        }
                mc = b < 0 ? cnt + 4 * (size_t)nb : mc + (size_t)want * R3F_CALL;
            }
        }
        free(o.p); free(fb);
    }
    printf("r3d_frontcheck: %d frames, %ld calls (a frame's %ld with every tile in reach; its 12 bands' %ld together): %s\n", n, calls, all / (n ? n : 1), culled / (n ? n : 1), bad ? "FAIL" : "the front end's calls are the model's");
    if (n) printf("  a frame's 12 bands together, each walking every tile in reach: %.0f directory entries, %.0f boxes tested, %.0f fields (%.0f KB), %.0f KB read whole, %.0f points transformed, %ld calls\n",
                  tot[3] / n, tot[4] / n, tot[0] / n, tot[1] / n / 8192, tot[2] / n / 1024, tot[5] / n, culled / n);
    (void)r3f_tgrid; (void)r3f_grid_bytes;
    return bad != 0;
}
