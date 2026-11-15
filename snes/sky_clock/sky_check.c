/* sky_check.c -- host checks of the sky module (sky.c, the 65816's code with the multiplier in C).
 *
 *   sky_check cmp N   random (yaw, pitch, az, el): sky.c's projection against the reference renderer's body_screen_tbl
 *                     (fpga/hx422_3d/ref/r3d_ref.c). Prints the count of disagreements; 0 is expected.
 *   sky_check seq N   the sweep's commands for N frames, one "cmd:" line per op, as the emulator logs them
 *                     (HX422CMDLOG): compare with the log of the sky_clock ROM.
 *
 * Build (from this folder):  gcc -O2 -o sky_check.exe sky_check.c -lm
 * Public domain (CC0). No warranty. */

#define main r3d_ref_main                    /* the reference renderer, as emu/r3d.c includes it */
#include "../../fpga/hx422_3d/ref/r3d_ref.c"
#undef main

#define SKY_HOST
#include "sky.c"

int main(int argc, char **argv) {
    int n = argc > 2 ? atoi(argv[2]) : 1000, i, bad = 0, vis = 0;

    if (argc < 2) { fprintf(stderr, "usage: sky_check cmp N | seq N\n"); return 1; }
    sky_init();
    if (!strcmp(argv[1], "cmp")) {
        srand(12345);
        for (i = 0; i < n; i++) {
            u16 yaw = (u16)(rand() & 1023), pitch = (u16)(rand() & 1023), az = (u16)(rand() & 1023);
            s16 el = (s16)(rand() % 420 - 120);
            int rx = 0, ry = 0, okr, oks;
            s16 sx = 0, sy = 0;
            okr = body_screen_tbl(yaw, pitch, az, el, &rx, &ry);
            oks = sk_body(yaw, pitch, az, el, &sx, &sy);
            if (okr) vis++;
            if (okr != oks || (okr && (rx != sx || ry != sy))) {
                if (bad < 10)
                    printf("MISMATCH yaw %u pitch %u az %u el %d: reference %d (%d, %d), module %d (%d, %d)\n",
                           yaw, pitch, az, el, okr, rx, ry, oks, sx, sy);
                bad++;
            }
        }
        printf("cmp: %d random poses, %d visible in the reference, %d disagree\n", n, vis, bad);
        return bad != 0;
    }
    if (!strcmp(argv[1], "seq")) {
        for (i = 0; i < n; i++) sky_frame(sky_test_yaw((u16)i), sky_test_pitch((u16)i));
        return 0;
    }
    fprintf(stderr, "usage: sky_check cmp N | seq N\n");
    return 1;
}
