/* ============================================================
 *  hx422_mv1 -- the PSRAM -> cart SRAM mover (core rev 0.38;
 *  docs/sram-collision-sfx.md, step 1).
 *
 *  Writes a known pattern into PSRAM ($41:0000, 32 KB), moves blocks of it
 *  into the cart SRAM with hx_move, and checks every block with the SRAM's
 *  checksum engine ($3CB0) against the same Fletcher sum worked out here
 *  from the pattern. The mover times each move itself ($3C1C, 96 MHz
 *  clocks), so each row shows the rate the design is sized on:
 *
 *    SIZE   bytes asked for (101 rounds down to 100)
 *    CLOCKS 96 MHz clocks the move took
 *    MB/S   the rate, and KB300 the bytes it would move in 300 us
 *    OK     the checksum matched (BAD: it didn't), and the bytes moved
 *
 *  The last rows run with all 16 mixer voices keyed on (silent: gain 0)
 *  reading 16-bit stereo samples from the SRAM, the mixer's heaviest load,
 *  so the mover gets only what is left of the bus.
 *
 *  Pass: every row OK, ALL OK at the bottom. The cart SRAM runs at the
 *  access length games use (5).
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "hx422_int.h"
#include "build_id.h"

#define REG(a)   (*(volatile u8 *)(a))

#define SRC      0x410000UL              /* PSRAM: $41:0000 */
#define DST      0x39000UL               /* cart SRAM: the data region */
#define NPAT     32768u

/* the cart SRAM's checksum engine, $3CB0 (hx_sram2.v): Fletcher-16x2 */
#define CK(o)    REG(0x003CB0 + (o))

static u8 pat(u16 i) { return (u8)(i * 7u + (i >> 8) * 3u + 0x5Bu); }

u16 row, bad_rows;

static void halt(void) {
    for (;;) hx_wait_vblank();
}

/* four decimal digits, zero padded */
static void dec4(u16 x, u16 y, u16 v) {
    if (v > 9999) v = 9999;
    hx_text_dec2(x, y, v / 100);
    hx_text_dec2(x + 2, y, v % 100);
}

/* the checksum of SRAM [at, at+len): starts it and waits */
static void sram_sum(u32 at, u16 len, u16 *s1, u16 *s2) {
    CK(0) = (u8)at; CK(1) = (u8)(at >> 8); CK(2) = (u8)(at >> 16);
    CK(3) = (u8)len; CK(4) = (u8)(len >> 8); CK(5) = 0;
    CK(6) = 1;
    while (CK(6) & 1) ;
    *s1 = (u16)CK(8) | ((u16)CK(9) << 8);
    *s2 = (u16)CK(10) | ((u16)CK(11) << 8);
}

/* one move and its row: from pattern byte off (at PSRAM src, which the caller
   passes whole: 816-tcc drops the high word of SRC + a u16 variable), to
   SRAM dst, len bytes */
static void case_row(const char *label, u16 off, u32 src, u32 dst, u16 len) {
    u16 i, n, s1, s2, w1, w2, moved, mbs, kb;
    u32 clk;
    u8 c0, c1, c2, c3;

    hx_move(src, dst, len);
    c0 = HX_MV_CLOCKS[0]; c1 = HX_MV_CLOCKS[1]; c2 = HX_MV_CLOCKS[2]; c3 = HX_MV_CLOCKS[3];
    clk = (u32)c0 | ((u32)c1 << 8) | ((u32)c2 << 16) | ((u32)c3 << 24);
    moved = REG(0x003C1A) | ((u16)REG(0x003C1B) << 8);

    n = len & 0xFFFE;                    /* what it should have moved */
    w1 = 0; w2 = 0;
    for (i = 0; i < n; i++) { w1 += pat(off + i); w2 += w1; }
    sram_sum(dst, n, &s1, &s2);

    mbs = clk ? (u16)((u32)n * 9600UL / clk) : 0;        /* MB/s x 100 */
    kb  = clk ? (u16)((u32)n * 28800UL / clk) : 0;       /* bytes in 300 us */

    REG(0x002100) = 0x80;
    hx_text_print(1, row, label);
    hx_text_hex16(8, row, len);
    hx_text_hex16(13, row, (u16)(clk >> 16)); hx_text_hex16(17, row, (u16)clk);
    hx_text_dec2(22, row, mbs / 100); hx_text_print(24, row, "."); hx_text_dec2(25, row, mbs % 100);
    dec4(28, row, kb);
    if (s1 == w1 && s2 == w2 && moved == n && !hx_move_stuck) hx_text_print(1, row + 1, "   OK");
    else { hx_text_print(1, row + 1, "   BAD"); bad_rows++; }
    hx_text_hex16(8, row + 1, moved);
    hx_text_hex16(13, row + 1, s1); hx_text_hex16(18, row + 1, w1);
    REG(0x002100) = 0x0F;
    row += 2;
}

/* all 16 voices on, gain 0, 16-bit stereo, looping over SRAM $40000 */
static void mixer_load(u16 on) {
    u16 v;
    if (!on) { REG(0x003C97) = 0xFF; REG(0x003C98) = 0xFF; return; }
    for (v = 0; v < 16; v++) {
        u16 w;
        u32 val[5];
        val[0] = 0x40000UL | (1UL << 24) | (1UL << 25) | (1UL << 26);   /* base, 16-bit, stereo, loop */
        val[1] = 4096;                   /* length, frames */
        val[2] = 0;                      /* loop start */
        val[3] = 0x10000UL + v * 0x1111UL;   /* step 1.0 and up: all different */
        val[4] = 0;                      /* gains: silent */
        for (w = 0; w < 5; w++) {
            REG(0x003C90) = (u8)((v << 4) | w);
            REG(0x003C91) = (u8)val[w];
            REG(0x003C92) = (u8)(val[w] >> 8);
            REG(0x003C93) = (u8)(val[w] >> 16);
            REG(0x003C94) = (u8)(val[w] >> 24);      /* writes the word */
        }
    }
    REG(0x003C99) = 1;                   /* the mixer on */
    REG(0x003C95) = 0xFF; REG(0x003C96) = 0xFF;      /* key on all 16 */
}

int main(void) {
    u16 i;
    u8 *ps;

    hx_text_init();
    hx_text_print(1, 1, "HX422 MV1 MOVER");
    hx_text_print(22, 1, HX_BUILD);
    if (!hx_sig_ok || hx_core_rev < 38) {
        hx_text_print(1, 3, "NEEDS THE HX-422 CORE 0.38");
        hx_text_print(1, 4, "REV");
        hx_text_dec2(5, 4, hx_core_rev);
        hx_text_screen_on();
        halt();
    }
    /* the second bus's checksum (core 0.54) and the mover's clocks and
       counts (0.57) are bring-up tools: $3C73 bit 0 says they're built */
    if (!(REG(0x003C73) & 1)) {
        hx_text_print(1, 3, "NEEDS A -BRINGUP CORE");
        hx_text_print(1, 4, "(NO CHECKSUM OR MOVE CLOCKS)");
        hx_text_screen_on();
        halt();
    }
    hx_text_screen_on();

    /* the pattern, written into PSRAM by the CPU */
    ps = (u8 *)SRC;
    for (i = 0; i < NPAT; i++) ps[i] = pat(i);
    REG(0x003C72) = 5;                   /* the SRAM's access length, as games set it */

    REG(0x002100) = 0x80;
    hx_text_print(1, 3, "CASE   SIZE CLOCKS    MB/S KB300");
    hx_text_print(1, 4, "       MOVD SUM  WANT");
    REG(0x002100) = 0x0F;
    row = 6; bad_rows = 0;

    case_row("512",   0,    SRC + 0UL, DST,        512);
    case_row("4K",    0,    SRC + 0UL, DST,        4096);
    case_row("16K",   100,  SRC + 100UL, DST,        16384);
    case_row("ODDDST",8,    SRC + 8UL, DST + 1,    4096);
    case_row("ODDLEN",32,   SRC + 32UL, DST + 0x5000UL, 101);

    mixer_load(1);
    for (i = 0; i < 4; i++) hx_wait_vblank();          /* let it run */
    case_row("MIX 4K", 0,   SRC + 0UL, DST,        4096);
    case_row("MIX16K", 200, SRC + 200UL, DST,        16384);
    mixer_load(0);

    REG(0x002100) = 0x80;
    hx_text_print(1, 22, bad_rows ? "FAIL" : "ALL OK");
    hx_text_print(1, 23, "RETRIES"); hx_text_hex8(9, 23, HX_MV_RETRIES);
    REG(0x002100) = 0x0F;
    halt();
    return 0;
}
