/* r3d_frontcheck.c -- the core's front end as specified (emu/r3d_front.h) against the model.
 *   r3d_frontcheck <world.r3w> <dir> N [-break K]
 * The world's image (r3d_ref ... -tinpackfile world.r3w) and each <dir>/fNNN.fin (r3d_ref ... -tinpack -frontdump
 * fly <dir> N: the frame's camera and the ground's calls as the model makes them from the pack, every tile in
 * reach). The front end, given the image and the .fin's head, must make the same calls, in the same order, byte
 * for byte.
 * -break K plants a fault, and it must then fail: 1 the slide a 256th off, 2 a strip's second code's corners
 * turned, 3 the flat ground's light left out, 4 the skirts' drop a unit less.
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
    long calls = 0;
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
        if (!fb || fl < 192 || (want = r3f_frame_read(fb, &F)) < 0) { fprintf(stderr, "%s: not a frame\n", p); return 2; }
        if (brk == 4) F.drop8[0] -= 256, F.drop8[1] -= 256, F.drop8[2] -= 256, F.drop8[3] -= 256;
        r3f_ground(&W, &F, &o);
        calls += o.n;
        if ((int)o.n != want) { printf("f%03d: %u calls, the model's %d\n", f, o.n, want); bad++; }
        else {
            for (i = 0; i < o.n; i++)
                if (memcmp(o.p + (size_t)i * R3F_CALL, fb + 192 + (size_t)i * R3F_CALL, R3F_CALL)) {
                    const uint8_t *a = o.p + (size_t)i * R3F_CALL, *b = fb + 192 + (size_t)i * R3F_CALL;
                    int k;
                    printf("f%03d: call %u of %u differs\n  front:", f, i, o.n);
                    for (k = 0; k < R3F_CALL; k++) printf(" %02x", a[k]);
                    printf("\n  model:");
                    for (k = 0; k < R3F_CALL; k++) printf(" %02x", b[k]);
                    printf("\n");
                    bad++;
                    break;
                }
        }
        free(o.p); free(fb);
    }
    printf("r3d_frontcheck: %d frames, %ld calls: %s\n", n, calls, bad ? "FAIL" : "the front end's calls are the model's");
    return bad != 0;
}
