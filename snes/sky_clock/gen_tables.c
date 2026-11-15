/* gen_tables.c -- writes sky_tables.h, the sky's trig and reciprocal tables. The 65816 copies them into WRAM at
 * start; the reference renderer includes the same header, so both use the same numbers.
 *
 *   gcc -O2 -o gen_tables gen_tables.c -lm
 *   ./gen_tables sky_tables.h
 *
 * SKY_SIN[i]   = sin(2 pi i / 1024) in Q14 (16384 = 1.0), for the angles in 1024ths of a turn.
 * SKY_RECIP[i] = 2^27 / ((i + 0.5) * 32), the reciprocal of the depth czv (Q14) for czv in [32 i, 32 i + 32).
 *                Entries below 128 are never used (the depth must be at least 4096) and hold 32767.
 *
 * Public domain (CC0). No warranty. */

#include <stdio.h>
#include <math.h>

int main(int argc, char **argv) {
    FILE *f;
    int i;

    if (argc != 2) { fprintf(stderr, "usage: gen_tables OUT.h\n"); return 1; }
    f = fopen(argv[1], "w");
    if (!f) { perror(argv[1]); return 1; }

    fprintf(f, "/* sky_tables.h -- made by gen_tables.c; do not edit by hand. The sky's trig and reciprocal tables. */\n");
    fprintf(f, "#ifndef SKY_TABLES_H\n#define SKY_TABLES_H\n\n");

    fprintf(f, "/* SKY_SIN[i] = sin(2 pi i / 1024), Q14 (16384 = 1.0): the angles in 1024ths of a turn. */\n");
    fprintf(f, "static const short SKY_SIN[1024] = {\n");
    for (i = 0; i < 1024; i++) {
        long v = lrint(sin(i * 2 * M_PI / 1024) * 16384.0);
        fprintf(f, "%s%ld%s", (i % 16 == 0) ? "  " : "", v,
                (i == 1023) ? "\n" : ((i % 16 == 15) ? ",\n" : ", "));
    }
    fprintf(f, "};\n\n");

    fprintf(f, "/* SKY_RECIP[i] = 2^27 / ((i + 0.5) * 32): (x * SKY_RECIP[i]) >> 13 is x * 2^14 / czv for czv in [32 i, 32 i + 32). */\n");
    fprintf(f, "static const unsigned short SKY_RECIP[512] = {\n");
    for (i = 0; i < 512; i++) {
        long v = (i < 128) ? 32767 : lrint(134217728.0 / ((i + 0.5) * 32.0));
        if (v > 32767) v = 32767;
        fprintf(f, "%s%ld%s", (i % 16 == 0) ? "  " : "", v,
                (i == 511) ? "\n" : ((i % 16 == 15) ? ",\n" : ", "));
    }
    fprintf(f, "};\n\n");

    fprintf(f, "#endif /* SKY_TABLES_H */\n");
    fclose(f);
    return 0;
}
