/* ============================================================
 *  hx422_g3b -- the SPI burst path on its own: ARM buffer -> $CC burst ->
 *  the second bus's write FIFO -> the chip, read back with the core's
 *  checksum engine (core 0.27: the 65816 has no window on that bus).
 *
 *  G3's ring check found the first ~1 KB after every ring wrap unwritten,
 *  though the FPGA counted every byte into its write queue. This takes
 *  FatFs and the stream out of it: firmware op 14 sends one burst of a
 *  known pattern (byte i = seed + i*7 + (i >> 8)) to any address, and the
 *  ROM checks every byte. Runs by itself; no buttons.
 *
 *    T0  the checksum engine itself: a 1 KB burst at $30000, its sums
 *        against the sums computed here, and a byte-by-byte check
 *    T1  one 4 KB burst at $10000 (where the ring starts)
 *    T2  the stream's own pattern: 956 bytes ending at $1FFFF, then 4 KB at
 *        $10000 -- the burst after a ring-end split
 *    T3  a 4-byte burst at $40000
 *    T4  sixteen 4 KB bursts back to back from $20000 (64 KB)
 *    T5  T0 again, two seconds later, while the mixer plays a voice
 *        from elsewhere on the bus (the engine is its lowest priority)
 *
 *  Row 18, read BEFORE any test: the state this ROM inherited.
 *    ACT   the mixer's active-voice mask ($3C95/96): 0000 on a freshly
 *          configured FPGA (and hx_init keys everything off anyway)
 *    PS    the mixer's pass counter ($3C9F): moving = the mixer runs
 *    WR    lane 0's write index in the FPGA ($3CA0): 00000 when fresh
 *    FL    lane 0's flags in the ARM's mirror ($2B7C): 01 = the ARM still
 *          has the lane open
 *  Row 20: OWN, the second bus's live state ($3C88: bit 0 an access in
 *  flight, bits 3:1 FIFO depth, bit 4 the mixer requesting, bit 5 the
 *  self-test, bit 6 the checksum) at the start and the end, and T0's sums:
 *  S the engine's s1 s2, E the ROM's.
 *
 *  Each row: BAD (wrong bytes), AT (the first wrong address), G/E (the byte
 *  read there and the byte expected), P (bytes the FPGA counted into its
 *  queue for that test, low 16 bits -- must equal the burst length).
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "build_id.h"
#include "b2sum.h"

#define REG_INIDISP   (*(volatile u8 *)0x002100)
#define SR2_LEN       (*(volatile u8 *)0x003C72)
#define B2_CNT0       (*(volatile u8 *)0x003C80)   /* W: clear */
#define B2_CNT1       (*(volatile u8 *)0x003C81)
#define OP_SBURST     14

static volatile u8 *blk;
static u8 cmd_seq;

static void blanked_print(u16 x, u16 y, const char *t) {
    REG_INIDISP = 0x8F; hx_text_print(x, y, t); REG_INIDISP = 0x0F;
}
static void blanked_hex8(u16 x, u16 y, u16 v) {
    REG_INIDISP = 0x8F; hx_text_hex8(x, y, v); REG_INIDISP = 0x0F;
}
static void blanked_hex16(u16 x, u16 y, u16 v) {
    REG_INIDISP = 0x8F; hx_text_hex16(x, y, v); REG_INIDISP = 0x0F;
}

static u8 rd_win(u32 a) { return b2_byte(a); }

static u8 pat(u8 seed, u16 i) { return (u8)(seed + i * 7 + (i >> 8)); }

static u16 burst(u32 dst, u16 len, u8 seed) {
    u32 t0;
    blk[4] = seed;
    blk[8] = (u8)dst; blk[9] = (u8)(dst >> 8); blk[10] = (u8)(dst >> 16);
    blk[11] = (u8)len; blk[12] = (u8)(len >> 8); blk[13] = 0;
    blk[3] = 0;
    blk[1] = OP_SBURST;
    cmd_seq = (u8)(blk[0] + 1);
    t0 = hx_ticks();
    blk[0] = cmd_seq;
    while (blk[2] != cmd_seq) if (hx_ticks() - t0 > 5000000UL) return 0xFF;
    return blk[3];
}

/* one result row */
static u16 bad, got, exp;
static u32 at;
static void check(u32 base, u16 len, u8 seed) {
    u16 i;
    u8 g;
    for (i = 0; i < len; i++) {
        g = rd_win(base + i);
        if (g != pat(seed, i)) {
            if (!bad) { at = base + i; got = g; exp = pat(seed, i); }
            bad++;
        }
    }
}
static void row(u16 y, const char *name) {
    u16 p = (u16)B2_CNT0 | ((u16)B2_CNT1 << 8);
    blanked_print(1, y, name);
    blanked_print(4, y, "BAD");
    blanked_hex16(8, y, bad);
    blanked_hex8(13, y, (u16)(at >> 16)); blanked_hex16(15, y, (u16)at);
    blanked_hex8(20, y, got); blanked_hex8(23, y, exp);
    blanked_hex16(26, y, p);
}
static void start_test(void) { bad = 0; at = 0; got = 0; exp = 0; B2_CNT0 = 0; }

int main(void) {
    u16 i;

    blk = (volatile u8 *)0x002B00UL;

    hx_text_init();
    hx_text_print(1, 1, "G3B BUILD");
    hx_text_print(11, 1, HX_BUILD);
    if (!hx_sig_ok || hx_core_rev < 27) {
        hx_text_print(1, 3, "NEEDS LEAN CORE 0 27 STOPPED");
        hx_text_screen_on();
        for (;;) ;
    }
    hx_text_print(1, 3, "SPI BURST PATH  BAD AT G E P");
    /* what we inherited -- before touching anything */
    hx_text_print(1, 18, "ACT");
    hx_text_hex8(5, 18, *(volatile u8 *)0x003C96); hx_text_hex8(7, 18, *(volatile u8 *)0x003C95);
    hx_text_print(10, 18, "PS");
    hx_text_hex8(13, 18, *(volatile u8 *)0x003C9F);
    hx_text_print(16, 18, "WR");
    hx_text_hex8(19, 18, *(volatile u8 *)0x003CA2);
    hx_text_hex16(21, 18, (u16)(*(volatile u8 *)0x003CA0) | ((u16)(*(volatile u8 *)0x003CA1) << 8));
    hx_text_print(26, 18, "FL");
    hx_text_hex8(29, 18, blk[0x7C]);
    hx_text_print(1, 20, "OWN");
    hx_text_hex8(5, 20, *(volatile u8 *)0x003C88);
    hx_text_print(11, 20, "S");
    hx_text_print(22, 20, "E");
    hx_text_screen_on();
    SR2_LEN = 5;

    /* T0: the checksum engine against sums computed here */
    {
        u16 e1 = 0, e2 = 0;
        start_test();
        burst(0x30000UL, 1024, 0x5A);
        for (i = 0; i < 1024; i++) { e1 += pat(0x5A, i); e2 += e1; }
        b2_sum(0x30000UL, 1024UL);
        check(0x30000UL, 1024, 0x5A);
        row(5, "T0");
        blanked_hex16(13, 20, b2_s1); blanked_hex16(17, 20, b2_s2);
        blanked_hex16(24, 20, e1);    blanked_hex16(28, 20, e2);
    }

    /* T1: one 4 KB burst where the ring starts */
    start_test();
    burst(0x10000UL, 4096, 0x11);
    check(0x10000UL, 4096, 0x11);
    row(7, "T1");

    /* T2: the stream's pattern -- 956 to the ring's end, then 4 KB at its start */
    start_test();
    burst(0x1FC44UL, 956, 0x22);
    burst(0x10000UL, 4096, 0x33);
    check(0x1FC44UL, 956, 0x22);
    check(0x10000UL, 4096, 0x33);
    row(9, "T2");

    /* T3: a tiny burst */
    start_test();
    burst(0x40000UL, 4, 0x44);
    check(0x40000UL, 4, 0x44);
    row(11, "T3");

    /* T4: sixteen 4 KB bursts back to back */
    start_test();
    for (i = 0; i < 16; i++) burst(0x20000UL + (u32)i * 4096UL, 4096, (u8)(0x50 + i));
    for (i = 0; i < 16; i++) check(0x20000UL + (u32)i * 4096UL, 4096, (u8)(0x50 + i));
    row(13, "T4");

    /* T5: T0 again later, with a mixer voice looping silently at $50000
     * so the engine has to wait its turn */
    for (i = 0; i < 120; i++) hx_wait_vblank();
    *(volatile u8 *)0x003C90 = 0xF4; *(volatile u8 *)0x003C91 = 0; *(volatile u8 *)0x003C92 = 0;
    *(volatile u8 *)0x003C93 = 0; *(volatile u8 *)0x003C94 = 0;           /* v15 vol 0 */
    *(volatile u8 *)0x003C90 = 0xF2; *(volatile u8 *)0x003C91 = 0; *(volatile u8 *)0x003C92 = 0;
    *(volatile u8 *)0x003C93 = 0; *(volatile u8 *)0x003C94 = 0;           /* loop from 0 */
    *(volatile u8 *)0x003C90 = 0xF0; *(volatile u8 *)0x003C91 = 0; *(volatile u8 *)0x003C92 = 0;
    *(volatile u8 *)0x003C93 = 0x05; *(volatile u8 *)0x003C94 = 0x05;     /* $50000, W16, loop */
    *(volatile u8 *)0x003C90 = 0xF1; *(volatile u8 *)0x003C91 = 0; *(volatile u8 *)0x003C92 = 0x10;
    *(volatile u8 *)0x003C93 = 0; *(volatile u8 *)0x003C94 = 0;           /* 4096 frames */
    *(volatile u8 *)0x003C90 = 0xF3; *(volatile u8 *)0x003C91 = 0xD8; *(volatile u8 *)0x003C92 = 0xF0;
    *(volatile u8 *)0x003C93 = 0; *(volatile u8 *)0x003C94 = 0;           /* 1.0 step */
    *(volatile u8 *)0x003C95 = 0x00; *(volatile u8 *)0x003C96 = 0x80;     /* key on v15 */
    start_test();
    burst(0x30000UL, 1024, 0x6B);
    check(0x30000UL, 1024, 0x6B);
    row(15, "T5");
    blanked_hex8(8, 20, *(volatile u8 *)0x003C88);
    *(volatile u8 *)0x003C97 = 0x00; *(volatile u8 *)0x003C98 = 0x80;     /* key off */
    blanked_print(1, 16, "DONE");
    for (;;) hx_wait_vblank();
    return 0;
}
