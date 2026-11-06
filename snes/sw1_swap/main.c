/* ============================================================
 *  hx422_sw1 -- SW1: a core swap mid-game. The ARM reloads the FPGA from
 *  /sd2snes/fpga_hx422.bi3 (firmware op 20, hx_core_swap) while the 65816
 *  waits in WRAM, three times, and this ROM checks what a 3D core swapped
 *  in at a zone change would need: how long it takes, that the FPGA really
 *  started over, and that the cart SRAM (the second bus) and PSRAM kept
 *  their contents through it.
 *
 *  The SRAM is checked with the second bus's checksum engine, a bring-up
 *  tool, so the core (and the file the swap reloads) must be a -BringUp
 *  build. The 65816 never reads the second bus.
 *
 *  Rows:
 *    LOAD SRAM      g1data.bin, 512 KB, to the second bus (LOAD2)
 *    SUM BEFORE     the checksum of each 64 KB of the 512 KB (Fletcher s1, s2;
 *                   the first chunk's shown). Not one sum of it all: g1data.bin's
 *                   low byte runs through all 256 values in every 256 bytes, so
 *                   its whole-bus sums are 0 mod 65,536. A chunk's s1 is $8000.
 *    SWAP 1-3       the status, the ms the ARM's fpga_pgm took (10 ms steps),
 *                   and the tick counter just after it: it restarts at 0
 *                   when the FPGA configures, so a small value (against the
 *                   seconds before) proves a reload happened
 *    SUM AFTER      the same eight chunks, the same sums (the count that differ)
 *    PSRAM AFTER    16 KB of a pattern at $D0:0000, written before
 *    PING AFTER     the command window works on the new core (the ARM
 *                   forgets the old core's sequence)
 *    MISSING        a swap to a file that isn't there is refused ($05),
 *                   and the game carries on
 *
 *  Pass: every row OK, ALL OK at the bottom.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "hx422_int.h"
#include "hx_audio.h"
#include "hx_internal.h"          /* hx_cmd_path */
#include "build_id.h"

#define REG(a)        (*(volatile u8 *)(a))
#define REG_INIDISP   REG(0x002100)
#define REG_HVBJOY    REG(0x004212)
#define REG_CGADD     REG(0x002121)
#define REG_CGDATA    REG(0x002122)
#define CK(o)         REG(0x003CB0 + (o))   /* the second bus's checksum (hx_sram2.v) */

#define OP_LOAD2      9
#define ST_BADPATH    0x05
#define CHECK_LEN     16384u

u16 fails;
static volatile u8 *blk;
static volatile u8 *psram;

static void bprint(u16 x, u16 y, const char *t) {
    REG_INIDISP = 0x8F; hx_text_print(x, y, t); REG_INIDISP = 0x0F;
}
static void bhex16(u16 x, u16 y, u16 v) {
    REG_INIDISP = 0x8F; hx_text_hex16(x, y, v); REG_INIDISP = 0x0F;
}
static void bdec4(u16 x, u16 y, u16 v) {
    if (v > 9999) v = 9999;
    REG_INIDISP = 0x8F; hx_text_dec2(x, y, v / 100); hx_text_dec2(x + 2, y, v % 100); REG_INIDISP = 0x0F;
}

static void backdrop(u16 c) {
    while (REG_HVBJOY & 0x80) ;
    while (!(REG_HVBJOY & 0x80)) ;
    REG_CGADD = 0;
    REG_CGDATA = (u8)c;
    REG_CGDATA = (u8)(c >> 8);
}

static void step(u16 row, u16 ok, u16 v) {
    bprint(24, row, ok ? "OK" : "NO");
    bhex16(27, row, v);
    if (!ok) fails++;
}

static u8 psram_pat(u16 i) { return (u8)(i * 7 + (i >> 8) + 0x33); }

/* LOAD2: a file into the second bus, by the sequence (no release) */
static u16 load2(const char *path, u32 dst, u32 len) {
    u8 seq;
    u32 t0;
    hx_cmd_wait();
    hx_cmd_path(path);
    blk[4] = 0; blk[5] = 0; blk[6] = 0; blk[7] = 0;
    blk[8] = (u8)dst; blk[9] = (u8)(dst >> 8); blk[10] = (u8)(dst >> 16);
    blk[11] = (u8)len; blk[12] = (u8)(len >> 8); blk[13] = (u8)(len >> 16);
    blk[3] = 0;
    blk[1] = OP_LOAD2;
    seq = (u8)(blk[0] + 1);
    t0 = hx_ticks();
    blk[0] = seq;
    while (blk[2] != seq) if (hx_ticks() - t0 > 10000000UL) return 0xFF;
    return blk[3];
}

/* the checksum of SRAM chunk c, [c * 64 KB, (c + 1) * 64 KB) */
static void sram_sum(u16 c, u16 *s1, u16 *s2) {
    CK(0) = 0; CK(1) = 0; CK(2) = (u8)c;
    CK(3) = 0; CK(4) = 0; CK(5) = 0x01;      /* $010000 bytes */
    CK(6) = 1;
    while (CK(6) & 1) ;
    *s1 = (u16)CK(8) | ((u16)CK(9) << 8);
    *s2 = (u16)CK(10) | ((u16)CK(11) << 8);
}

int main(void) {
    u16 i, e, s, n, ms, b1, b2;
    u16 a1[8], a2[8];
    u32 tk, tbefore;

    blk   = (volatile u8 *)0x002B00UL;
    psram = (volatile u8 *)0xD00000UL;

    hx_text_init();
    hx_text_print(1, 1, "HX422 SW1 CORE SWAP");
    hx_text_print(22, 1, HX_BUILD);
    if (!hx_sig_ok || hx_core_rev < 60) {
        hx_text_print(1, 3, "NEEDS THE HX-422 CORE 0.60");
        hx_text_print(1, 4, "REV");
        hx_text_dec2(5, 4, hx_core_rev);
        hx_text_screen_on();
        for (;;) hx_wait_vblank();
    }
    if (!(REG(0x003C73) & 1)) {
        hx_text_print(1, 3, "NEEDS A -BRINGUP CORE");
        hx_text_print(1, 4, "(THE SRAM CHECKSUM)");
        hx_text_screen_on();
        for (;;) hx_wait_vblank();
    }
    hx_text_print(1, 3,  "LOAD SRAM 512K");
    hx_text_print(1, 4,  "SUM BEFORE");
    hx_text_print(1, 5,  "SWAP 1      MS");
    hx_text_print(1, 6,  "SWAP 2      MS");
    hx_text_print(1, 7,  "SWAP 3      MS");
    hx_text_print(1, 8,  "TICKS AFTER (US)");
    hx_text_print(1, 9,  "SUM AFTER");
    hx_text_print(1, 10, "PSRAM AFTER");
    hx_text_print(1, 11, "PING AFTER");
    hx_text_print(1, 12, "MISSING CORE");
    hx_text_print(1, 13, "PING AFTER THAT");
    hx_text_screen_on();
    backdrop(0x5000);                        /* blue: running */

    REG(0x003C72) = 5;                       /* the SRAM's access length, as games set it */
    for (i = 0; i < CHECK_LEN; i++) psram[i] = psram_pat(i);

    s = load2("g1data.bin", 0UL, 524288UL);
    step(3, s == 0, s);
    e = 0;
    for (i = 0; i < 8; i++) { sram_sum(i, &a1[i], &a2[i]); if (!(a1[i] | a2[i])) e++; }
    step(4, e == 0, a1[0]);
    bhex16(19, 4, a2[0]);

    /* ---- three swaps ---- */
    tbefore = hx_ticks();                    /* seconds into this core */
    for (n = 0; n < 3; n++) {
        s = hx_core_swap("", &ms);
        tk = hx_ticks();                     /* since the new core configured */
        bdec4(8, 5 + n, ms);
        e = (s == 0 && hx_sig_ok && hx_core_rev >= 60) ? 0 : 1;
        if (tk >= tbefore || tk > 2000000UL) e |= 2;   /* no restart: no reload */
        step(5 + n, e == 0, (e << 8) | s);
        if (n == 2) {
            REG_INIDISP = 0x8F;
            hx_text_hex16(18, 8, (u16)(tk >> 16)); hx_text_hex16(22, 8, (u16)tk);
            REG_INIDISP = 0x0F;
        }
        REG(0x003C72) = 5;                  /* a fresh core: the access length is the game's */
        for (i = 0; i < 200; i++) hx_wait_vblank();   /* ~3 s on the new core before the next */
        tbefore = hx_ticks();
    }

    e = 0;
    for (i = 0; i < 8; i++) { sram_sum(i, &b1, &b2); if (b1 != a1[i] || b2 != a2[i]) e++; }
    step(9, e == 0, e);

    e = 0;
    for (i = 0; i < CHECK_LEN; i++) if (psram[i] != psram_pat(i)) e++;
    step(10, e == 0, e);

    step(11, hx_ping(0x1234) == 0xCBED, hx_cmd_status);

    s = hx_core_swap("nothere.bi3", &ms);
    step(12, s == ST_BADPATH, s);
    step(13, hx_ping(0x4321) == 0xDEBC, hx_cmd_status);

    if (fails == 0) {
        bprint(1, 20, "ALL OK");
        backdrop(0x03E0);
    } else {
        bprint(1, 20, "FAILS");
        bhex16(8, 20, fails);
        backdrop(0x001F);
    }
    for (;;) hx_wait_vblank();
    return 0;
}
