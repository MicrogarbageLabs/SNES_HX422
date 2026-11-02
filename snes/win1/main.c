/* ============================================================
 *  win1 -- cart test of the PSRAM window (core rev 0.51): are the five
 *  windows separate memory, can card loads and DMA reach them, and does
 *  everything else stay put?
 *
 *  It only prints with window 1 selected: text goes through bank $FF.
 * ============================================================ */

#include "hx422.h"
#include "hx_audio.h"

#define HX_WIN      (*(volatile u8 *)0x003CD0)
#define W_MDMAEN    (*(volatile u8 *)0x00420B)
#define W_WMADDL    (*(volatile u8 *)0x002181)
#define W_WMADDM    (*(volatile u8 *)0x002182)
#define W_WMADDH    (*(volatile u8 *)0x002183)
#define W_D7P       (*(volatile u8 *)0x004370)
#define W_D7B       (*(volatile u8 *)0x004371)
#define W_D7A1      (*(volatile u8 *)0x004372)
#define W_D7A2      (*(volatile u8 *)0x004373)
#define W_D7A3      (*(volatile u8 *)0x004374)
#define W_D7L1      (*(volatile u8 *)0x004375)
#define W_D7L2      (*(volatile u8 *)0x004376)

#define WINS 5
static const u8 win[WINS] = { 1, 4, 5, 6, 7 };
static const u16 spots[6] = { 0x1000, 0x1002, 0x1004, 0x1006, 0x8000, 0xFFFE };

u16 w, b, i, s, v, errs, total, row, st;
u16 *p;
u8 *q;
u32 t0, t1, sum;

static void line(const char *name, u16 n) {
    HX_WIN = 1;
    hx_text_print(1, row, name);
    if (n) { hx_text_print(16, row, "ERR "); hx_text_hex16(20, row, n); }
    else hx_text_print(16, row, "OK");
    total += n;
    row++;
    hx_wait_vblank();
    hx_wait_vblank();
    hx_wait_vblank();
}

static u16 sweep_value(void) {
    return (u16) ((w << 13) ^ (b << 7) ^ (s << 1) ^ 0x5A5A);
}

/* a few words in every bank of every window, written all first, so that
 * aliasing between windows or banks shows when they're read back */
static void sweep(void) {
    errs = 0;
    for (w = 0; w < WINS; w++) {
        HX_WIN = win[w];
        for (b = 0; b < 32; b++) {
            p = (u16 *) ((u32) (0xE0 + b) << 16);
            for (s = 0; s < 6; s++) p[spots[s] >> 1] = sweep_value();
        }
    }
    for (w = 0; w < WINS; w++) {
        HX_WIN = win[w];
        for (b = 0; b < 32; b++) {
            p = (u16 *) ((u32) (0xE0 + b) << 16);
            for (s = 0; s < 6; s++) if (p[spots[s] >> 1] != sweep_value()) errs++;
        }
    }
}

/* every word of one bank in every window: the data lines and both chips */
static void full_bank(void) {
    errs = 0;
    p = (u16 *) 0xE50000UL;
    for (w = 0; w < WINS; w++) {
        HX_WIN = win[w];
        v = (u16) (w * 0x3331);
        i = 0;
        do { p[i] = v; v = (u16) (v * 5 + 1 + w); i++; } while (i != 0x8000);
    }
    for (w = 0; w < WINS; w++) {
        HX_WIN = win[w];
        v = (u16) (w * 0x3331);
        i = 0;
        do { if (p[i] != v) errs++; v = (u16) (v * 5 + 1 + w); i++; } while (i != 0x8000);
    }
}

/* w1.bin is words 0, 1, 2 ... xor $A5C3 */
static void check_load(u16 window) {
    HX_WIN = (u8) window;
    p = (u16 *) 0xE10000UL;
    i = 0;
    do { if (p[i] != (u16) (i ^ 0xA5C3)) errs++; i++; } while (i != 0x8000);
    HX_WIN = 1;
}

static void loads(void) {
    errs = 0;
    st = hx_asset_load("w1.bin", 0x810000UL, 65536UL);
    if (st) errs += 0x1000;
    st = hx_asset_load("w1.bin", 0xA10000UL, 65536UL);
    if (st) errs += 0x1000;
    st = hx_asset_load("w1.bin", 0xC10000UL, 65536UL);
    if (st) errs += 0x1000;
    st = hx_asset_load("w1.bin", 0xE10000UL, 65536UL);
    if (st) errs += 0x1000;
    check_load(4);
    check_load(5);
    check_load(6);
    check_load(7);
}

/* DMA reads the window like the 65816 does: 4 KB from it to WRAM */
static void dma(void) {
    errs = 0;
    HX_WIN = 6;
    W_WMADDL = 0;
    W_WMADDM = 0;
    W_WMADDH = 1;
    W_D7P = 0;
    W_D7B = 0x80;
    W_D7A1 = 0x00;
    W_D7A2 = 0x20;
    W_D7A3 = 0xE1;                      /* $E1:2000 */
    W_D7L1 = 0x00;
    W_D7L2 = 0x10;
    W_MDMAEN = 0x80;
    p = (u16 *) 0x7F0000UL;
    for (i = 0; i < 0x800; i++) if (p[i] != (u16) ((i + 0x1000) ^ 0xA5C3)) errs++;
    HX_WIN = 1;
}

int main(void) {
    u16 *rom, *cart, *slow, *under;
    u16 rom0, rom1;

    hx_text_init();
    if (hx_sig_ok) hx_text_shadow_on();
    hx_text_print(1, 1, "HX-422 PSRAM WINDOW");
    hx_text_screen_on();
    if (!hx_sig_ok) hx_fail("NO HX-422 CORE", 0);
    st = hx_boot(0);
    if (st) hx_fail("BOOT FAILED", st);
    hx_text_print(1, 2, "CORE REV");
    hx_text_hex8(10, 2, hx_core_rev);
    if (hx_core_rev < 51) hx_fail("NEEDS CORE REV 0.51", hx_core_rev);
    row = 4;

    errs = 0;
    if (HX_WIN != 1) errs++;
    HX_WIN = 7;
    if (HX_WIN != 7) errs++;
    HX_WIN = 0;
    if (HX_WIN != 1) errs++;            /* refused: would show the ROM */
    HX_WIN = 3;
    if (HX_WIN != 1) errs++;
    line("REGISTER", errs);

    /* the memory outside the window, marked before anything else runs */
    rom = (u16 *) 0xC00000UL;
    cart = (u16 *) 0xCF0000UL;
    slow = (u16 *) 0x410000UL;
    under = (u16 *) 0xDFF000UL;
    rom0 = rom[0x7FEE];                 /* the header's checksum */
    rom1 = rom[0x7FEF];
    *cart = 0x1357;
    *slow = 0x2468;
    *under = 0x369C;

    sweep();
    line("BANK SWEEP", errs);
    full_bank();
    line("FULL BANK", errs);
    loads();
    line("CARD LOADS", errs);
    dma();
    line("DMA", errs);

    errs = 0;
    if (rom[0x7FEE] != rom0 || rom[0x7FEF] != rom1) errs++;
    if ((u16) (rom0 + rom1) != 0xFFFF) errs += 0x10;
    if (*cart != 0x1357) errs++;
    if (*slow != 0x2468) errs++;
    if (*under != 0x369C) errs++;
    line("ELSE UNTOUCHED", errs);

    /* 2 MB off the card, into a hidden window */
    t0 = hx_ticks();
    st = hx_asset_load("big.bin", 0xA00000UL, 0x200000UL);
    t1 = hx_ticks();
    t1 -= t0;
    errs = st;
    HX_WIN = 5;
    p = (u16 *) 0xFF0000UL;
    if (p[0x7FFF] != 0xBEEF) errs++;
    p = (u16 *) 0xE00000UL;
    if (p[0] != 0xCAFE) errs++;
    HX_WIN = 1;
    line("2 MB LOAD", errs);
    hx_text_print(1, row, "MICROSECONDS");
    hx_text_hex16(16, row, (u16) (t1 >> 16));
    hx_text_hex16(20, row, (u16) t1);
    row += 2;

    hx_text_print(1, row, total ? "FAILED" : "ALL OK");
    row += 2;
    hx_text_print(1, row, "HOLD RESET FOR THE MENU, THEN");
    hx_text_print(1, row + 1, "CHECK IT AND START A GAME");
    for (;;) hx_wait_vblank();
    return 0;
}
