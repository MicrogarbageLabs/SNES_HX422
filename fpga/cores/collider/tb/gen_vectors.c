/* ============================================================
 *  gen_vectors.c -- scenes and golden contact lists for the hx_collider co-sim
 *
 *  Each case is a 64 KB PSRAM image (random garbage everywhere the engine
 *  must not look), an actor table and a set of frame descriptors, plus the
 *  golden result from collide_ref.c. Deliberately awkward:
 *    - table and descriptors at odd addresses (byte-lane handling)
 *    - garbage in flag/layer bits the engine must ignore, and in spare bytes
 *    - dirty padding bits past w in every mask row (must be masked off)
 *    - box-only frames, 1-wide and 64-wide masks, negative coordinates
 *    - empty table, one actor, and a scene that overflows the contact list
 *
 *  Writes vec/caseNN_{psram,gold,params}.hex and vec/ncases.txt.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "collide_ref.h"

#define MEMSZ   65536u
#define NCASES  28

static uint8_t mem[MEMSZ];
static uint32_t rng;

static uint32_t rnd(void) { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng; }
static int rr(int lo, int hi) { return lo + (int)(rnd() % (uint32_t)(hi - lo + 1)); }

enum { SHAPE_NOISE, SHAPE_BLOB, SHAPE_SOLID };

static uint32_t put_desc(uint32_t *cur, int w, int h, int boxonly, int shape) {
    const uint32_t a = *cur + (uint32_t)rr(0, 3);       /* any alignment */
    const int st = (w + 7) / 8;
    mem[a + 0] = (uint8_t)w;
    mem[a + 1] = (uint8_t)h;
    mem[a + 2] = (uint8_t)(boxonly ? 0 : st);
    mem[a + 3] = (uint8_t)(int8_t)rr(-8, 8);
    mem[a + 4] = (uint8_t)(int8_t)rr(-8, 8);
    if (boxonly) { *cur = a + 5; return a; }
    for (int y = 0; y < h; ++y)
        for (int bi = 0; bi < st; ++bi) {
            uint8_t b = 0;
            for (int bit = 0; bit < 8; ++bit) {
                const int x = bi * 8 + bit;
                int on;
                if (x >= w)                     on = (int)(rnd() & 1u);   /* dirty pad */
                else if (shape == SHAPE_NOISE)  on = rr(0, 99) < 35;
                else if (shape == SHAPE_BLOB) {
                    const long ex = 2L * x + 1 - w, ey = 2L * y + 1 - h;
                    on = ex * ex * h * h + ey * ey * w * w <= (long)w * w * h * h;
                } else                          on = 1;
                if (on) b |= (uint8_t)(0x80u >> bit);
            }
            mem[a + 5 + (uint32_t)(y * st + bi)] = b;
        }
    *cur = a + 5 + (uint32_t)(h * st);
    return a;
}

static void put_actor(uint32_t tab, int i, int x, int y, uint32_t desc,
                      int active, int layer, int cmask) {
    const uint32_t e = tab + 16u * (uint32_t)i;
    mem[e + 0] = (uint8_t)(x & 0xFF);
    mem[e + 1] = (uint8_t)((x >> 8) & 0xFF);
    mem[e + 2] = (uint8_t)(y & 0xFF);
    mem[e + 3] = (uint8_t)((y >> 8) & 0xFF);
    mem[e + 4] = (uint8_t)(desc & 0xFF);
    mem[e + 5] = (uint8_t)((desc >> 8) & 0xFF);
    mem[e + 6] = (uint8_t)((desc >> 16) & 0xFF);
    mem[e + 7] = (uint8_t)((active ? 0x80u : 0u) | (rnd() & 0x7Fu));   /* junk flag bits */
    mem[e + 8] = (uint8_t)((rnd() & 0xF8u) | ((unsigned)layer & 7u));   /* junk above layer */
    mem[e + 9] = (uint8_t)cmask;
    /* 10-15: left as the random fill */
}

static int pick_size(void) {
    static const int common[] = { 8, 12, 16, 24, 32 };
    switch (rr(0, 9)) {
    case 0:  return 1;
    case 1:  return 64;
    case 2:  return rr(1, 64);
    default: return common[rr(0, 4)];
    }
}

static int build_case(int c, uint32_t *tab_out) {
    rng = 0x9E3779B9u ^ (uint32_t)(c * 7919 + 1);
    for (unsigned k = 0; k < MEMSZ; ++k) mem[k] = (uint8_t)rnd();
    const uint32_t tab = 0x0100u + (uint32_t)(c & 1);   /* odd table on odd cases */
    uint32_t cur = 0x0800u;
    *tab_out = tab;

    if (c == 0) return 0;                                /* empty table */
    if (c == 1) {                                        /* one actor, no pairs */
        put_actor(tab, 0, 10, 10, put_desc(&cur, 16, 16, 0, SHAPE_SOLID), 1, 0, 0xFF);
        return 1;
    }
    if (c == 2) {                                        /* guaranteed mask hit */
        const uint32_t d = put_desc(&cur, 16, 16, 0, SHAPE_BLOB);
        put_actor(tab, 0, 40, 40, d, 1, 1, 0xFF);
        put_actor(tab, 1, 45, 43, d, 1, 2, 0xFF);
        return 2;
    }
    if (c == 3) {                                        /* one-sided masks: no hits */
        const uint32_t d = put_desc(&cur, 16, 16, 0, SHAPE_SOLID);
        put_actor(tab, 0, 40, 40, d, 1, 1, 0x04);        /* wants layer 2 */
        put_actor(tab, 1, 44, 44, d, 1, 2, 0x01);        /* wants layer 0, not 1 */
        put_actor(tab, 2, 48, 48, d, 0, 3, 0xFF);        /* inactive */
        return 3;
    }
    if (c == 4) {                                        /* overflow */
        const uint32_t d = put_desc(&cur, 16, 16, 1, SHAPE_SOLID);
        for (int i = 0; i < 40; ++i) put_actor(tab, i, 100 + rr(-3, 3), 100 + rr(-3, 3), d, 1, 0, 0xFF);
        return 40;
    }

    /* random scenes */
    const int nd = rr(3, 16);
    uint32_t desc[16];
    for (int d = 0; d < nd; ++d)
        desc[d] = put_desc(&cur, pick_size(), pick_size(), rr(0, 99) < 20, rr(0, 2));

    const int n = (c % 3 == 0) ? 64 : rr(2, 64);
    int xlo, xhi, ylo, yhi;
    switch (c % 4) {
    case 0:  xlo = 0;   xhi = 96;  ylo = 0;   yhi = 80;  break;   /* dense */
    case 1:  xlo = 0;   xhi = 256; ylo = 0;   yhi = 224; break;   /* screen */
    case 2:  xlo = -96; xhi = 160; ylo = -64; yhi = 160; break;   /* negative */
    default: xlo = 0;   xhi = 512; ylo = 0;   yhi = 448; break;   /* sparse */
    }
    for (int i = 0; i < n; ++i) {
        const int cm = (rr(0, 3) == 0) ? 0xFF : (int)((rnd() & 0xFFu) | (1u << rr(0, 7)));
        put_actor(tab, i, rr(xlo, xhi), rr(ylo, yhi), desc[rr(0, nd - 1)],
                  rr(0, 99) < 85, rr(0, 7), cm);
    }
    return n;
}

int main(void) {
    uint8_t res[HX422_COLL_RES_BYTES];
    char name[64];
    unsigned total = 0;
    for (int c = 0; c < NCASES; ++c) {
        uint32_t tab;
        const int n = build_case(c, &tab);
        hx422_collide_ref(mem, MEMSZ, tab, (unsigned)n, res);
        total += res[0];

        FILE *f;
        snprintf(name, sizeof name, "vec/case%02d_psram.hex", c);
        if (!(f = fopen(name, "w"))) { perror(name); return 1; }
        for (unsigned k = 0; k < MEMSZ; ++k) fprintf(f, "%02x\n", mem[k]);
        fclose(f);

        snprintf(name, sizeof name, "vec/case%02d_gold.hex", c);
        if (!(f = fopen(name, "w"))) { perror(name); return 1; }
        for (unsigned k = 0; k < HX422_COLL_RES_BYTES; ++k) fprintf(f, "%02x\n", res[k]);
        fclose(f);

        snprintf(name, sizeof name, "vec/case%02d_params.hex", c);
        if (!(f = fopen(name, "w"))) { perror(name); return 1; }
        fprintf(f, "%06x\n%02x\n", (unsigned)tab, (unsigned)n);
        fclose(f);

        printf("gen case %2d: n=%2d contacts=%2u overflow=%u\n", c, n, res[0], res[1]);
    }
    FILE *f = fopen("vec/ncases.txt", "w");
    if (!f) { perror("vec/ncases.txt"); return 1; }
    fprintf(f, "%d\n", NCASES);
    fclose(f);
    printf("gen: %d cases, %u contacts total\n", NCASES, total);
    return 0;
}
