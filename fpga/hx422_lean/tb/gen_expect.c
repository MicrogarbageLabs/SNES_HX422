/* gen_expect.c -- the 3D core's test pattern (emu/r3d_pattern.h) for hx_3d_gen_tb.v: frames
 * 0 to n-1, 34,816 bytes each, one hex byte a line.
 *   gcc -o gen_expect gen_expect.c && ./gen_expect 5 > gen_expect.hex                       */
#include <stdio.h>
#include <stdlib.h>
#include "../../../emu/r3d_pattern.h"
int main(int argc, char **argv) {
    uint32_t n = argc > 1 ? (uint32_t)atoi(argv[1]) : 5, f, b;
    for (f = 0; f < n; f++)
        for (b = 0; b < R3P_REC; b++) printf("%02X\n", r3p_byte(b, f));
    return 0;
}
