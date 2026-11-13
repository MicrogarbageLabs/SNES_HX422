/* ============================================================
 *  hx422_w2 -- W2: the card loads into PSRAM while a program runs frames
 *  from work RAM, the screen on.
 *
 *  A load from the card (hx_load) is a release: the 65816 parks in a stub
 *  in work RAM and spins there until the ARM has copied the file into
 *  PSRAM, so a game stands still for it. (The stub once painted the
 *  backdrop dark blue while parked, a bring-up aid: with the screen up
 *  that flashed on every load. Off since 2026-10-22 unless a test asks.)
 *
 *  What the cart has shown: the parked load (T2 and every game since),
 *  and a program in work RAM running frames while a core reads PSRAM
 *  (W1). Not this: frames running from work RAM, the screen on, while
 *  the card's DMA writes PSRAM.
 *
 *  The test: W2's routine takes the stub's place (extra.asm). It keeps
 *  the stub's handshake, and between BUSY and DONE it runs frames as W1's
 *  loop did: the vblank's handler (the core's block RAM), the pads, a PPU
 *  write. Then 64 loads of 960 KB from w2data.bin into PSRAM at $D0:0000,
 *  each from another place in the file (so each must really write), each
 *  checked in part by the 65816 once it is back in ROM, the last one
 *  whole. Nothing is printed while it runs: the screen should stay as it
 *  is, and anything that flashes is the answer.
 *
 *    LOADS    the loads made (40 hex), and those the ARM failed
 *    FRAMES   the frames run from work RAM inside the loads
 *    TIME     the core's clock over the loads, tenths of a second, and
 *             the frames' own: OK if they agree (no frame was lost)
 *    PARTS    the bytes wrong in the checks after each load: 0
 *    WHOLE    the bytes wrong in the last load, all of it: 0
 *
 *  The same numbers go to the card as w2res.bin.
 *
 *  Pass: the screen stays still, the text comes back, ALL OK.
 *
 *  Runs on the game's own core (0.38 or later).
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "hx422_int.h"
#include "build_id.h"

#define REG(a)   (*(volatile u8 *)(a))

#define DST      0x100000UL              /* PSRAM: $D0:0000 */
#define DBANK    0xD0u
#define LEN      0x0F0000UL              /* 960 KB: $D0-$DE */
#define NPAGE    3840u                   /* in pages of 256 */
#define ROUNDS   64u

extern u16 w2_frames;
extern u16 w2_pad;
u16 w2_install(void);
void w2_restore(void);
u16 w2_page(u16 at, u16 bank, u16 base);

static void halt(void) {
    for (;;) hx_wait_vblank();
}

/* The file: byte p = (p + 3 * (p >> 8) + 5 * (p >> 16) + $5B) & $FF. A load from 4 KB x k puts the file's page
   pg + 16k at the PSRAM's page pg. Every step-th page checked: the bytes wrong (it stops counting past 60,000). */
static u16 check(u16 k, u16 step) {
    u16 pg, pp, base, bad = 0;
    for (pg = 0; pg < NPAGE; pg += step) {
        pp = pg + (k << 4);
        base = (3u * (pp & 0xFFu) + 5u * (pp >> 8) + 0x5Bu) & 0xFFu;
        bad += w2_page((pg & 0xFFu) << 8, DBANK + (pg >> 8), base);
        if (bad > 60000u) break;
    }
    return bad;
}

int main(void) {
    u16 r, k = 0, st = 0, done = 0, fails = 0, bad = 0, whole = 0, ms, want, tol, ok, sz;
    u32 t0, tl = 0;

    hx_text_init();
    hx_text_print(1, 1, "HX422 W2 SD TO PSRAM");
    hx_text_print(23, 1, HX_BUILD);
    if (!hx_sig_ok || hx_core_rev < 38) {
        hx_text_print(1, 3, "NEEDS THE HX-422 CORE 0.38");
        hx_text_screen_on();
        halt();
    }
    hx_text_print(1, 3, "THE 65816 RUNS FRAMES FROM");
    hx_text_print(1, 4, "WORK RAM WHILE THE CARD LOADS");
    hx_text_print(1, 5, "960 KB INTO PSRAM 64 TIMES.");
    hx_text_print(1, 7, "THE SCREEN SHOULD STAY STILL");
    hx_text_print(1, 8, "UNTIL THE RESULTS. START ENDS");
    hx_text_print(1, 9, "IT SOONER.");
    sz = w2_install();
    if (sz > 384) {
        hx_text_print(1, 11, "THE ROUTINE IS TOO BIG");
        hx_text_screen_on();
        halt();
    }
    hx_text_screen_on();
    hx_wait_vblank();

    for (r = 0; r < ROUNDS; r++) {
        k = r & 15;
        hx_load_off = (u32)(k << 12);
        t0 = hx_ticks();
        st = hx_load("w2data.bin", DST, LEN);
        tl += hx_ticks() - t0;
        done++;
        if (st) fails++;
        else bad += check(k, 16);
        if (bad > 60000u) bad = 60000u;
        if (w2_pad & 0x1000) break;
    }
    w2_restore();
    if (!st) whole = check(k, 1);

    ms = (u16)(tl / 100000UL);                                /* tenths of a second */
    want = (u16)(((u32)w2_frames * 1664UL) / 10000UL);        /* 16.64 ms a frame (NTSC) */
    tol = want / 50 + 2 + done;                               /* a load starts and ends between vblanks: up to 0.1 s each */
    ok = 1;

    REG(0x002100) = 0x80;
    hx_text_print(1, 11, "LOADS");  hx_text_hex16(9, 11, done); hx_text_hex16(14, 11, fails);
    if (!fails) hx_text_print(20, 11, "OK"); else { hx_text_print(20, 11, "BAD"); hx_text_hex8(24, 11, hx_cmd_status); ok = 0; }
    hx_text_print(1, 12, "FRAMES"); hx_text_hex16(9, 12, w2_frames);
    if (w2_frames) hx_text_print(20, 12, "OK"); else { hx_text_print(20, 12, "BAD"); ok = 0; }
    hx_text_print(1, 13, "TIME");   hx_text_hex16(9, 13, ms); hx_text_hex16(14, 13, want);
    if ((ms > want ? ms - want : want - ms) <= tol) hx_text_print(20, 13, "OK"); else { hx_text_print(20, 13, "BAD"); ok = 0; }
    hx_text_print(1, 14, "PARTS");  hx_text_hex16(9, 14, bad);
    if (!bad) hx_text_print(20, 14, "OK"); else { hx_text_print(20, 14, "BAD"); ok = 0; }
    hx_text_print(1, 15, "WHOLE");  hx_text_hex16(9, 15, whole);
    if (!whole && !st) hx_text_print(20, 15, "OK"); else { hx_text_print(20, 15, "BAD"); ok = 0; }
    hx_text_print(1, 17, ok ? "ALL OK" : "FAIL");
    REG(0x002100) = 0x0F;

    /* the same numbers to the card, w2res.bin (16 B): the loads, the failed, the frames, the time, the frames'
       time, the bytes wrong in the parts, in the whole, the last status, ok */
    {
        u8 *q = (u8 *)0x420000UL;
        q[0] = (u8)done; q[1] = (u8)fails;
        q[2] = (u8)w2_frames; q[3] = (u8)(w2_frames >> 8);
        q[4] = (u8)ms; q[5] = (u8)(ms >> 8); q[6] = (u8)want; q[7] = (u8)(want >> 8);
        q[8] = (u8)bad; q[9] = (u8)(bad >> 8); q[10] = (u8)whole; q[11] = (u8)(whole >> 8);
        q[12] = hx_cmd_status; q[13] = (u8)ok; q[14] = (u8)sz; q[15] = 0x58;
        if (!hx_sd_unlock()) {
            if (!hx_open(0, "w2res.bin", HX_WRITE | HX_CREATE | HX_TRUNC)) { hx_write(0, 0UL, 0x420000UL, 16UL); hx_close(0); }
            hx_sd_lock();
        }
    }
    halt();
    return 0;
}
