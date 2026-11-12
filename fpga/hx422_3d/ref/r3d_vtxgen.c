/* r3d_vtxgen.c -- a random R3V1 scene (step 3b, docs/3d-core.md) and its record by the specification
 * (emu/r3d_back.h), for the RTL's bench: the paths the model's flights seldom or never take, often.
 *   r3d_vtxgen SEED N PARITY out [fam]   -> out.vtx, out.prec (the record in PARITY's layout); fam: an R3F1
 *                                   scene (the colour families: its tables random too, far snow's rule on)
 * N calls (an eighth of them shadow casters): on the screen at all depths and sizes, either winding;
 * across the near plane, one corner behind or two; past the guard band; all behind; slivers. Opacity
 * and blend planes, see-through, materials, light, the flags, the haze and the focal length at random.
 * Each call's band byte is the bands its pieces touch, as the model's dump has it.
 *   gcc -O2 -o r3d_vtxgen r3d_vtxgen.c
 * Public domain (CC0). No warranty. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../../emu/r3d_back.h"

static uint32_t rs = 1;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5; return rs; }
static int64_t uni(int64_t lo, int64_t hi) { return lo + (int64_t)(rnd() % (uint32_t)(hi - lo + 1)); }
static int64_t clamp24(int64_t v) { return v > 8388607 ? 8388607 : v < -8388608 ? -8388608 : v; }
static void put(uint8_t *p, int64_t v, int n) { int i; for (i = 0; i < n; i++) p[i] = (uint8_t)(v >> (8 * i)); }

int main(int argc, char **argv) {
    static uint8_t rec[R3B_REC];
    uint8_t *sc;
    int n, nd, i, k, par, f16, hk, fam;
    uint32_t len, hb;
    char path[600];
    FILE *f;
    if (argc != 5 && argc != 6) { fprintf(stderr, "r3d_vtxgen SEED N PARITY out [fam]\n"); return 2; }
    rs = (uint32_t)atoi(argv[1]) * 2654435761u + 1; n = atoi(argv[2]); par = atoi(argv[3]) & 1; fam = argc == 6;
    nd = n - n / 8;
    hb = R3B_HDR + (fam ? R3F_LEN : 0);
    len = hb + (uint32_t)n * R3V_REC;
    sc = (uint8_t *)calloc(len, 1);
    memcpy(sc, fam ? "R3F1" : "R3V1", 4);
    if (fam) {                                        /* the tables: any values the fields hold */
        uint8_t *F = sc + R3B_HDR;
        for (i = 0; i < 32; i++) F[R3F_COL + i] = (uint8_t)rnd();
        F[R3F_WAT] = (uint8_t)uni(0, 15); F[R3F_WAT + 1] = (uint8_t)uni(0, 15);
        put(F + R3F_FLAT, rnd() & 0xFFFE, 2); put(F + R3F_FAR, uni(0, 3) ? uni(1, 400) : 0, 2);
        for (i = 0; i < 120; i++) F[R3F_SKYOFF + i] = (uint8_t)uni(0, 126);
        for (i = 0; i < 320; i++) F[R3F_SKYROW + i] = (uint8_t)uni(0, 63);
        for (i = 0; i < 2048; i++) F[R3F_V4 + i] = (uint8_t)uni(0, 127);
    }
    put(sc + 4, nd, 2); put(sc + 6, n - nd, 2); sc[8] = (uint8_t)par;
    hk = (int)uni(16, 400); f16 = (int)uni(100, 255) * 16;   /* (the haze strong: the model's ~13 moved no level here) */
    put(sc + 10, hk, 2); put(sc + 12, f16, 2);
    for (i = 0; i < 192; i++) sc[16 + i] = (uint8_t)uni(0, 47);
    for (i = 0; i < 256; i++) sc[256 + i] = (uint8_t)rnd();
    for (i = 0; i < n; i++) {
        uint8_t *r = sc + hb + (uint32_t)i * R3V_REC;
        int64_t cx[3], cy[3], cz[3], w[3];
        int kind = (int)uni(0, 99), mwp = uni(0, 9) < 3, cast = i >= nd;
        r3b_tri t[2];
        int np, q;
        if (kind < 60) {                              /* on the screen: a centre, a size, a depth */
            int64_t z = uni(0, 3) ? uni(300, 20000) : uni(256, 1200), sx = uni(-600, 4400), sy = uni(-600, 3600);
            int64_t size = uni(0, 3) ? uni(8, 400) : uni(400, 4000);
            for (k = 0; k < 3; k++) {
                int64_t x = sx + uni(-size, size), y = sy + uni(-size, size), zz = z + uni(-z / 5, z / 5);
                if (zz < 256) zz = 256;
                cz[k] = zz; cx[k] = (x - 1920) * zz / f16; cy[k] = (1536 - y) * zz / f16;
            }
        } else if (kind < 78) {                       /* across the near plane */
            int behind = (int)uni(1, 2);
            for (k = 0; k < 3; k++) {
                cz[k] = k < behind ? uni(-4000, 255) : uni(256, 4000);
                cx[k] = uni(-3000, 3000); cy[k] = uni(-3000, 1000);
            }
        } else if (kind < 88) {                       /* past the guard band, near */
            for (k = 0; k < 3; k++) { cz[k] = uni(256, 2000); cx[k] = uni(-4000000, 4000000); cy[k] = uni(-4000000, 4000000); }
            if (uni(0, 1)) { cx[0] = uni(-500, 500); cy[0] = uni(-500, 500); }   /* one corner on the screen */
        } else if (kind < 94) {                       /* all behind */
            for (k = 0; k < 3; k++) { cz[k] = uni(-8000000, 255); cx[k] = uni(-100000, 100000); cy[k] = uni(-100000, 100000); }
        } else {                                      /* a sliver: two corners near each other */
            int64_t z = uni(300, 6000);
            for (k = 0; k < 3; k++) { cz[k] = z + uni(-50, 50); cx[k] = uni(-z / 2, z / 2); cy[k] = uni(-z / 3, z / 3); }
            cx[2] = cx[1] + uni(-2, 2); cy[2] = cy[1] + uni(-2, 2);
        }
        if (uni(0, 1)) { int64_t s; s = cx[1]; cx[1] = cx[2]; cx[2] = s; s = cy[1]; cy[1] = cy[2]; cy[2] = s; s = cz[1]; cz[1] = cz[2]; cz[2] = s; }
        for (k = 0; k < 3; k++) w[k] = mwp ? uni(0, 4096) : (uni(0, 9) < 7 ? 4096 : uni(0, 4096));
        r[1] = (uint8_t)(uni(0, 3) | (cast ? uni(1, 2) : 0) << 2 | uni(0, 1) << 4 | mwp << 5 | (uni(0, 4) == 0) << 6);
        r[2] = (uint8_t)(uni(1, 15) | uni(0, 15) << 4);
        if (fam && uni(0, 5) == 0) r[2] = (uint8_t)(uni(0, 1) ? 12 | uni(0, 15) << 4 : uni(1, 15) | 12 << 4);   /* (snow: the far rule) */ r[3] = (uint8_t)uni(0, 16); r[4] = (uint8_t)uni(0, 48);
        r[5] = (uint8_t)(uni(0, 9) < 7 ? 16 : uni(0, 16)); r[6] = (uint8_t)uni(0, 7);
        for (k = 0; k < 3; k++) {
            put(r + 8 + 11 * k, clamp24(cx[k]), 3); put(r + 11 + 11 * k, clamp24(cy[k]), 3); put(r + 14 + 11 * k, clamp24(cz[k]), 3);
            put(r + 17 + 11 * k, w[k], 2);
        }
        np = r3v_tris(r, hk, f16, t);
        for (q = 0; q < np; q++) r3v_setband(sc, r, t[q].py0, t[q].py1);
    }
    memset(rec, 0xA5, sizeof rec);
    if (r3b_render_x(sc, len, rec, par, 0)) { fprintf(stderr, "r3d_vtxgen: not a scene?\n"); return 1; }
    snprintf(path, sizeof path, "%s.vtx", argv[4]);
    f = fopen(path, "wb"); if (!f) { fprintf(stderr, "can't write %s\n", path); return 1; }
    fwrite(sc, 1, len, f); fclose(f);
    snprintf(path, sizeof path, "%s.prec", argv[4]);
    f = fopen(path, "wb"); if (!f) { fprintf(stderr, "can't write %s\n", path); return 1; }
    fwrite(rec, 1, sizeof rec, f); fclose(f);
    printf("r3d_vtxgen: %d calls (%d casters), %u B; %ld cut at the near plane, %ld off the guard band, %ld facing away\n",
           n, n - nd, len, r3v_n_clip, r3v_n_guard, r3v_n_back);
    return 0;
}
