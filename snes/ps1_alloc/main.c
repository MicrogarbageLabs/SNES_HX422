/* ============================================================
 *  hx422_ps1 — PSRAM placement (hx_psram_*) and the data region's
 *  32-bit masks.
 *
 *  Each line is one check, OK or BAD with what it got and what it
 *  should have:
 *    - the fast and bulk stacks' first blocks, 4-byte rounding;
 *    - a block that fits a bank's tail exactly, and one that doesn't
 *      (skipped to the next bank), and one over 64 KB (never skipped);
 *    - a mark and its release, what's free, a block too big for it;
 *    - hx_psram_ptr: a pattern written through it into each stack and
 *      read back through the 65816's own address;
 *    - hx_data_alloc of over 64 KB, and hx_bank_kept_top above $10000
 *      (both lost their top 16 bits to 816-tcc's ~3UL before).
 *
 *  Pass: every line OK and ALL OK at the bottom.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "hx_audio.h"
#include "build_id.h"

#define FB HX_PSRAM_FAST_BASE      /* the fast stack's base (moves with cart RAM) */

u16 row, bad;
u32 got_v;

static void halt(void) {
    for (;;) hx_wait_vblank();
}

static void hex32(u16 x, u16 y, u32 v) {
    hx_text_hex16(x, y, (u16)(v >> 16));
    hx_text_hex16(x + 4, y, (u16)v);
}

/* one line: name, then OK, or BAD and got / want */
static void check(const char *name, u32 got, u32 want) {
    hx_text_print(1, row, name);
    if (got == want) {
        hx_text_print(13, row, "OK");
    } else {
        hx_text_print(13, row, "BAD");
        hex32(17, row, got);
        hx_text_print(25, row, "/");
        bad++;
    }
    if (got != want) {                  /* the want on the next line, under the got */
        row++;
        hex32(17, row, want);
    }
    row++;
}

/* writes 256 bytes through p, reads them back through q (the same memory) */
static u32 pattern(u8 *p, u8 *q, u16 seed) {
    u16 i, n = 0;
    for (i = 0; i < 256; i++) p[i] = (u8)(i ^ seed);
    for (i = 0; i < 256; i++) if (q[i] != (u8)(i ^ seed)) n++;
    return n;
}

int main(void) {
    u32 a, m;
    u8 *p, *q;
    u16 st;

    hx_text_init();
    if (hx_sig_ok) hx_text_shadow_on();
    hx_text_print(1, 1, "PS1 PSRAM PLACEMENT");
    hx_text_print(22, 1, HX_BUILD);
    hx_text_screen_on();

    st = hx_boot(0);
    if (st) hx_fail("BOOT FAILED", st);
    row = 3;

    /* the stacks start empty: first blocks at each base, rounded to 4. FB is
       the fast stack's base: $08:0000, or $09:0000 with cart RAM in $C8 */
    check("FAST FIRST", hx_psram_alloc(HX_PSRAM_FAST, 10UL), FB);
    check("FAST NEXT", hx_psram_alloc(HX_PSRAM_FAST, 4UL), FB + 0xCUL);
    /* FB + $10 + $FFF0 ends exactly at the bank's end: no skip */
    check("BANK EXACT", hx_psram_alloc(HX_PSRAM_FAST, 0xFFF0UL), FB + 0x10UL);
    check("BANK NEXT", hx_psram_alloc(HX_PSRAM_FAST, 0x100UL), FB + 0x10000UL);
    /* +$1:0100 + $FF80 would cross: to the next bank */
    check("BANK SKIP", hx_psram_alloc(HX_PSRAM_FAST, 0xFF80UL), FB + 0x20000UL);
    /* over 64 KB: from where it is */
    check("OVER 64K", hx_psram_alloc(HX_PSRAM_FAST, 0x18000UL), FB + 0x2FF80UL);

    m = hx_psram_mark(HX_PSRAM_FAST);
    check("MARK", m, FB + 0x47F80UL);
    hx_psram_alloc(HX_PSRAM_FAST, 0x1234UL);
    hx_psram_release(HX_PSRAM_FAST, m);
    check("RELEASE", hx_psram_mark(HX_PSRAM_FAST), m);
    check("FREE", hx_psram_free(HX_PSRAM_FAST), HX_PSRAM_FAST_END - (FB + 0x47F80UL));
    check("TOO BIG", hx_psram_alloc(HX_PSRAM_FAST, 0x400000UL), 0UL);
    check("UNCHANGED", hx_psram_mark(HX_PSRAM_FAST), m);

    check("BULK FIRST", hx_psram_alloc(HX_PSRAM_BULK, 2UL), 0x410000UL);
    check("BULK FREE", hx_psram_free(HX_PSRAM_BULK), 0x3CFFFCUL);

    /* the pointers: written through hx_psram_ptr, read at the 65816's own address */
    a = hx_psram_alloc(HX_PSRAM_FAST, 256UL);
    p = hx_psram_ptr(a);
    q = (u8 *)(0xC00000UL | (FB + 0x47F80UL));    /* the mark, seen from $C0 up */
    check("FAST PTR", pattern(p, q, 0x5A), 0UL);
    a = hx_psram_alloc(HX_PSRAM_BULK, 256UL);
    p = hx_psram_ptr(a);
    q = (u8 *)0x410004UL;
    check("BULK PTR", pattern(p, q, 0xA5), 0UL);

    hx_psram_reset();
    check("RESET", hx_psram_alloc(HX_PSRAM_FAST, 1UL), FB);

    /* the data region: a block over 64 KB moves the top by all of it */
    m = hx_data_mark();
    a = hx_data_alloc(0x12345UL);
    check("DATA 64K+", hx_data_alloc(4UL) - a, 0x12348UL);
    hx_data_release(m);
    /* a kept copy above $10000: its end, rounded to 4 */
    hx_bank_keep(0x500000UL, 0x40000UL, 0x101UL);
    check("KEPT TOP", hx_bank_kept_top(), 0x40104UL);
    hx_bank_release(m);                 /* the kept copy goes with the mark */

    row++;
    if (bad) {
        hx_text_print(1, row, "BAD");
        hx_text_hex16(5, row, bad);
    } else {
        hx_text_print(1, row, "ALL OK");
    }
    halt();
    return 0;
}
