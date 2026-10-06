/* ============================================================
 *  gen_budget.c -- scenes for measuring the collider's frame budget.
 *
 *  This is NOT the correctness suite. gen_vectors.c builds deliberately
 *  awkward scenes to catch bugs: odd addresses, 1-wide and 64-wide masks,
 *  dirty padding, negative coordinates. Those make a cost measurement
 *  meaningless, because the cost would be of a scene no game produces.
 *
 *  Here the scenes are ordinary and the ONLY variable is actor count, so
 *  the numbers answer one question: how long must the 65816 stay parked
 *  for the collider to finish a frame? That decides whether the HX-422
 *  stays on FastROM-from-PSRAM with release-gated engines, or moves game
 *  logic into WRAM so the engines can run concurrently (docs/t9-rework.md
 *  has the arithmetic: WRAM wins once total engine time exceeds about a
 *  third of the game's own CPU time).
 *
 *  Two densities per count, because the collider's cost is dominated by
 *  how many pairs survive the broad phase, not by the actor count itself:
 *
 *    SPREAD  actors over a 256x224 screen. Distance rejects most pairs in
 *            the broad phase, so few mask reads. The ordinary case.
 *    DENSE   the same actors inside 96x80. Most pairs survive to the
 *            narrow phase and every one of them reads mask rows from
 *            PSRAM. The worst case a real scene plausibly reaches -- a
 *            crowd in a corridor, a pile-up at a door.
 *
 *  Every actor carries the same 16x16 blob mask, which is a typical sprite
 *  and keeps mask-read cost constant so the pair count is what varies.
 *  Golden output is emitted too, so the sweep also verifies the engine is
 *  computing the right answer: a cost measured from a broken run is worth
 *  nothing.
 *
 *  Writes vec/budNN_{psram,gold,params}.hex and vec/nbud.txt.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "collide_ref.h"

#define MEMSZ  65536u

/*  The sweep. 8 is a quiet room, 16-24 a normal fight, 32 busy, 64 the
 *  engine's clamp -- so this brackets the whole range the game can ask
 *  for rather than guessing where it will sit.  */
static const int COUNTS[] = { 8, 16, 24, 32, 48, 64 };
#define NCOUNTS ((int)(sizeof COUNTS / sizeof COUNTS[0]))
#define NBUD    (NCOUNTS * 2)

static uint8_t  mem[MEMSZ];
static uint32_t rng;

static uint32_t rnd(void) { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng; }
static int rr(int lo, int hi) { return lo + (int)(rnd() % (uint32_t)(hi - lo + 1)); }

/*  A 16x16 elliptical blob: a plausible sprite footprint. Placed at an even
 *  address with no dirty padding -- the awkward cases belong in the
 *  correctness suite, not here.  */
static uint32_t put_blob16(uint32_t *cur) {
    const uint32_t a = *cur;
    const int w = 16, h = 16, st = 2;
    mem[a + 0] = (uint8_t)w;
    mem[a + 1] = (uint8_t)h;
    mem[a + 2] = (uint8_t)st;
    mem[a + 3] = 0;
    mem[a + 4] = 0;
    for (int y = 0; y < h; ++y)
        for (int bi = 0; bi < st; ++bi) {
            uint8_t b = 0;
            for (int bit = 0; bit < 8; ++bit) {
                const int x = bi * 8 + bit;
                const long ex = 2L * x + 1 - w, ey = 2L * y + 1 - h;
                if (ex * ex * h * h + ey * ey * w * w <= (long)w * w * h * h)
                    b |= (uint8_t)(0x80u >> bit);
            }
            mem[a + 5 + (uint32_t)(y * st + bi)] = b;
        }
    *cur = a + 5 + (uint32_t)(h * st);
    return a;
}

static void put_actor(uint32_t tab, int i, int x, int y, uint32_t desc, int layer) {
    const uint32_t e = tab + 16u * (uint32_t)i;
    mem[e + 0] = (uint8_t)(x & 0xFF);
    mem[e + 1] = (uint8_t)((x >> 8) & 0xFF);
    mem[e + 2] = (uint8_t)(y & 0xFF);
    mem[e + 3] = (uint8_t)((y >> 8) & 0xFF);
    mem[e + 4] = (uint8_t)(desc & 0xFF);
    mem[e + 5] = (uint8_t)((desc >> 8) & 0xFF);
    mem[e + 6] = (uint8_t)((desc >> 16) & 0xFF);
    mem[e + 7] = 0x80;                      /* active */
    mem[e + 8] = (uint8_t)(layer & 7);
    mem[e + 9] = 0xFF;                      /* collides with every layer */
    for (unsigned k = 10; k < 16; ++k) mem[e + k] = 0;
}

int main(void) {
    uint8_t res[HX422_COLL_RES_BYTES];
    char name[64];

    for (int c = 0; c < NBUD; ++c) {
        const int n     = COUNTS[c / 2];
        const int dense = c & 1;
        const int xhi   = dense ? 96 : 256;
        const int yhi   = dense ? 80 : 224;

        /*  Same seed per case index, so a re-run reproduces the scene and
         *  therefore the cycle count.  */
        rng = 0x5BD1E995u ^ (uint32_t)(c * 2654435761u);
        memset(mem, 0, MEMSZ);

        const uint32_t tab = 0x0100u;
        uint32_t cur = 0x0800u;
        const uint32_t desc = put_blob16(&cur);

        for (int i = 0; i < n; ++i)
            put_actor(tab, i, rr(0, xhi), rr(0, yhi), desc, 0);

        hx422_collide_ref(mem, MEMSZ, tab, (unsigned)n, res);

        FILE *f;
        snprintf(name, sizeof name, "vec/bud%02d_psram.hex", c);
        if (!(f = fopen(name, "w"))) { perror(name); return 1; }
        for (unsigned k = 0; k < MEMSZ; ++k) fprintf(f, "%02x\n", mem[k]);
        fclose(f);

        snprintf(name, sizeof name, "vec/bud%02d_gold.hex", c);
        if (!(f = fopen(name, "w"))) { perror(name); return 1; }
        for (unsigned k = 0; k < HX422_COLL_RES_BYTES; ++k) fprintf(f, "%02x\n", res[k]);
        fclose(f);

        snprintf(name, sizeof name, "vec/bud%02d_params.hex", c);
        if (!(f = fopen(name, "w"))) { perror(name); return 1; }
        fprintf(f, "%06x\n%02x\n", (unsigned)tab, (unsigned)n);
        fclose(f);

        printf("gen bud %2d: n=%2d %-6s contacts=%2u overflow=%u\n",
               c, n, dense ? "DENSE" : "SPREAD", res[0], res[1]);
    }

    FILE *f = fopen("vec/nbud.txt", "w");
    if (!f) { perror("vec/nbud.txt"); return 1; }
    fprintf(f, "%d\n", NBUD);
    fclose(f);
    printf("gen: %d budget scenes\n", NBUD);
    return 0;
}
