/* ============================================================
 *  hx422_stream_test.c -- host test for the SD -> ring arbiter.
 *
 *  The arbiter is pure bookkeeping, so all of it can be checked here
 *  against a mock card and a simulated drain. That matters because the
 *  alternative is finding an off-by-one as a click on a cart, where the
 *  only instrument is an ear.
 *
 *  Build:  gcc -Wall -Wextra -O2 -I firmware/audio tools/hx422_stream_test.c \
 *              firmware/audio/hx422_stream.c -o hx422_stream_test
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "hx422_stream.h"

#define PSRAM_BYTES  (1u << 21)
#define FILE_BYTES   (1u << 18)

static unsigned char psram[PSRAM_BYTES];
static unsigned char card[FILE_BYTES];

typedef struct {
    uint32_t read_samples[16];
    uint32_t guard[16];
    int      busy;
    int      offloads;
    uint32_t max_src;
} Mock;

static int mock_offload(void *ctx, int slot, uint32_t dst, uint32_t src, uint32_t n) {
    Mock *m = (Mock *)ctx;
    (void)slot;
    if (m->busy) return 1;
    if (dst + n > PSRAM_BYTES) { printf("FAIL offload past PSRAM\n"); exit(1); }
    if (src + n > FILE_BYTES)  { printf("FAIL offload past file: %u+%u\n", src, n); exit(1); }
    if (src + n > m->max_src) m->max_src = src + n;
    memcpy(psram + dst, card + src, n);
    m->offloads++;
    return 0;
}
static uint32_t mock_read(void *ctx, int chan) { return ((Mock *)ctx)->read_samples[chan]; }
static void mock_guard(void *ctx, int chan, uint32_t w) { ((Mock *)ctx)->guard[chan] = w; }

static int fails = 0;
static void ck(const char *what, long got, long want) {
    if (got != want) { printf("FAIL %s: got %ld want %ld\n", what, got, want); fails++; }
    else             printf("  ok  %s = %ld\n", what, got);
}

/*  Every sample in the file is its own index, so a sample read back out of a
 *  ring says exactly which file sample it came from. An off-by-one anywhere
 *  shows as a wrong number rather than as "it sounds odd".  */
static void fill_card(void) {
    uint32_t i;
    for (i = 0; i < FILE_BYTES / 2; i++) {
        card[i * 2]     = (unsigned char)(i & 0xFF);
        card[i * 2 + 1] = (unsigned char)((i >> 8) & 0xFF);
    }
}
static uint32_t ring_sample(uint32_t base, uint32_t idx) {
    uint32_t a = base + idx * 2;
    return (uint32_t)psram[a] | ((uint32_t)psram[a + 1] << 8);
}

int main(void) {
    Mock m;
    Hx422StreamArb a;
    Hx422StreamPlat plat;
    uint32_t i, n;

    fill_card();
    memset(&m, 0, sizeof m);
    plat.ctx = &m;
    plat.offload = mock_offload;
    plat.read_samples = mock_read;
    plat.publish_guard = mock_guard;

    /* ---- 1. the constraints the core imposes are refused up front ---- */
    hx422_stream_arb_init(&a, &plat, 1024);
    ck("a zero-length ring is refused",
       hx422_stream_start(&a, 0, 0, 0x1000, 0, 0, FILE_BYTES, 0, 0, 0, 1, 0), -2);
    ck("a ring smaller than two chunks is refused",
       hx422_stream_start(&a, 0, 0, 0x1000, 256, 0, FILE_BYTES, 0, 0, 0, 1, 0), -3);

    /*  And a ring that is NOT a power of two is now accepted, which is the
     *  point of relaxing it -- 6,144 samples is the 12 KB lane ring, and
     *  rounding it down to 4,096 to satisfy a mask would have cost 46 ms of
     *  latency cover. Checking the acceptance and not just the absence of
     *  the old rejection: a constraint can be removed and the arithmetic
     *  behind it still be wrong.  */
    ck("a non-power-of-two ring is now accepted",
       hx422_stream_start(&a, 0, 0, 0x1000, 6144, 0, FILE_BYTES, 0, 0, 0, 1, 0), 0);
    {
        /*  It fills to its TARGET, which is the ring less a chunk of slack,
         *  not to the brim -- so the last sample written is 5,631 and not
         *  6,143. Asserting the brim was my mistake and it caught itself.  */
        while (hx422_stream_service(&a)) { }
        ck("a non-power-of-two ring fills in order", ring_sample(0x1000, 5631), 5631);
        ck("and stops at its target", hx422_stream_fill(&a, 0), 6144 - 512);

        /*  Now force the wrap, which is the case a mask would have got
         *  right by accident and a modulo has to get right on purpose:
         *  let the reader consume 2,000 samples and refill. The write
         *  position passes 6,144 and must land back at the ring's base
         *  with the NEXT file samples, not re-read the old ones.  */
        m.read_samples[0] = 2000;
        while (hx422_stream_service(&a)) { }
        ck("and wraps to the base with the samples that follow",
           ring_sample(0x1000, 0), 6144);
        ck("continuing in order past the wrap",
           ring_sample(0x1000, 100), 6244);
    }
    hx422_stream_arb_init(&a, &plat, 1024);
    memset(&m, 0, sizeof m);
    ck("a loop point past the data is refused",
       hx422_stream_start(&a, 0, 0, 0x1000, 4096, 0, 2048, 4096, 0, 0, 1, 0), -5);
    ck("an interleave that cannot advance is refused",
       hx422_stream_start(&a, 0, 0, 0x1000, 4096, 0, 2048, 0, 512, 256, 1, 0), -6);

    /* ---- 2. a mono stream fills in file order ---- */
    memset(&m, 0, sizeof m);
    ck("a mono stream starts", hx422_stream_start(&a, 0, 0, 0x1000, 4096,
                                                 0, FILE_BYTES, 0, 0, 0, 1, 0), 0);
    ck("the guard starts at zero", m.guard[0], 0);
    while (hx422_stream_service(&a)) { }
    ck("it fills to its target and stops", hx422_stream_fill(&a, 0), 4096 - 512);
    ck("the guard matches what was written", m.guard[0], hx422_stream_fill(&a, 0));
    n = 0;
    for (i = 0; i < 2048; i++) if (ring_sample(0x1000, i) != i) n++;
    ck("the ring holds the file samples in order", n, 0);

    /* ---- 3. it follows the reader, and the ring wraps by mask ---- */
    /*  The reader can never be ahead of the guard -- that is what the guard
     *  is for -- so a test that puts it there is testing a state the
     *  hardware cannot reach. The first version of this set 4000 against
     *  3584 written, and the fill subtraction duly went negative.  */
    m.read_samples[0] = 3000;
    while (hx422_stream_service(&a)) { }
    ck("it tops up once the reader advances", hx422_stream_fill(&a, 0), 4096 - 512);
    ck("the guard passed one lap", (m.guard[0] > 4096), 1);
    ck("the wrap lands at the ring start", ring_sample(0x1000, 0), 4096);

    /* ---- 4. a busy platform loses nothing ---- */
    {
        uint32_t before = m.guard[0];
        m.read_samples[0] += 2048;
        m.busy = 1;
        ck("a busy platform moves nothing", hx422_stream_service(&a), 0);
        ck("and publishes nothing", m.guard[0], before);
        m.busy = 0;
        ck("and the next pass still works", hx422_stream_service(&a), 1);
    }

    /* ---- 5. the loop point: what gives a track an intro ---- */
    memset(&m, 0, sizeof m);
    hx422_stream_arb_init(&a, &plat, 512);
    ck("an intro-and-loop stream starts",
       hx422_stream_start(&a, 0, 3, 0x8000, 1024, 0, 2048, 512, 0, 0, 1, 0), 0);
    for (i = 0; i < 60; i++) { m.read_samples[3] = i * 64; hx422_stream_service(&a); }
    ck("it runs on well past the end of the file", (m.guard[3] > 1024), 1);
    ck("and never reads past the data", (m.max_src <= 2048), 1);

    /* ---- 6. block-interleaved stereo is two slots with a stride ---- */
    memset(&m, 0, sizeof m);
    hx422_stream_arb_init(&a, &plat, 512);
    ck("the left slot starts",
       hx422_stream_start(&a, 0, 0, 0x100000, 1024, 0,   4096, 0, 512, 1024, 0, 0), 0);
    ck("the right slot starts",
       hx422_stream_start(&a, 1, 1, 0x180000, 1024, 512, 4096, 0, 512, 1024, 0, 0), 0);
    while (hx422_stream_service(&a)) { }
    n = 0;
    for (i = 0; i < 256; i++) if (ring_sample(0x100000, i) != i) n++;
    for (i = 0; i < 256; i++) if (ring_sample(0x100000, 256 + i) != 512 + i) n++;
    ck("the left ring takes only left blocks", n, 0);
    n = 0;
    for (i = 0; i < 256; i++) if (ring_sample(0x180000, i) != 256 + i) n++;
    for (i = 0; i < 256; i++) if (ring_sample(0x180000, 256 + i) != 768 + i) n++;
    ck("the right ring takes only right blocks", n, 0);

    /* ---- 7. priority decides a contended card ---- */
    memset(&m, 0, sizeof m);
    hx422_stream_arb_init(&a, &plat, 512);
    hx422_stream_start(&a, 0, 4, 0x30000, 1024, 0, FILE_BYTES, 0, 0, 0, 1, 0);
    hx422_stream_start(&a, 1, 5, 0x40000, 1024, 0, FILE_BYTES, 0, 0, 0, 1, 3);
    hx422_stream_service(&a);
    ck("the high-priority stream is served first", (m.guard[5] > 0), 1);
    ck("and the low-priority one waits", m.guard[4], 0);

    if (fails == 0) printf("STREAM TB PASS\n");
    else            printf("STREAM TB FAIL: %d\n", fails);
    return fails ? 1 : 0;
}
