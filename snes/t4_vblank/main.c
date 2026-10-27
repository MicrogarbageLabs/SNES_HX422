/* ============================================================
 *  hx422_t4_vblank — T4 gate ROM: the vblank handler in the core's ISR
 *  block, and the microsecond tick counter.
 *
 *  1. HOLD: the ARM keeps a release parked for 3 s. The handler runs from
 *     the ISR block the whole time, so every vblank in those 3 s must be
 *     counted (as lag frames: the game wasn't waiting).
 *  2. RTC: the tick counter must advance 60,000,000 us between two of
 *     the ARM's published RTC second edges 60 s apart.
 *  3. RESET (by hand): press the console's RESET. The ROM boots again
 *     from its own vectors, and AT RESET reads 01: the intercept was armed
 *     when the reset came and the core disarmed it.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "hx422_int.h"

#define REG_STAT78  (*(volatile u8 *)0x00213F)
#define CLOCK_SEC   (*(volatile u8 *)0x002B49)   /* published RTC second */

u16 fails;
u16 live_k;
s16 mouse_x, mouse_y;

static void print_dec(u16 x, u16 y, u32 v) {
    static const u32 pw[8] = { 10000000UL, 1000000UL, 100000UL, 10000UL,
                               1000UL, 100UL, 10UL, 1UL };
    char buf[9];
    u16 i;
    u8 d;
    for (i = 0; i < 8; i++) {
        d = 0;
        while (v >= pw[i]) { v -= pw[i]; d++; }
        buf[i] = '0' + d;
    }
    buf[8] = 0;
    hx_text_print(x, y, buf);
}

static void verdict(u16 row, u16 ok) {
    if (ok) {
        hx_text_print(28, row, "OK");
    } else {
        hx_text_print(28, row, "NO");
        fails++;
    }
}

/* One field per frame, right after the handler: vblank is short and the
 * text layer writes VRAM directly. */
static void live(void) {
    u32 t;
    switch (live_k) {
    case 0: hx_text_hex16(8, 6, hx_frames); break;
    case 1: hx_text_hex16(8, 7, hx_lag_frames); break;
    case 2:
        t = hx_vblank_ticks;
        hx_text_hex16(8, 8, (u16)(t >> 16));
        hx_text_hex16(12, 8, (u16)t);
        break;
    case 3:
        hx_text_hex16(8, 9, hx_pad_held[0]);
        hx_text_hex16(18, 9, hx_pad_held[1]);
        break;
    default:
        mouse_x += hx_mouse_dx[0] + hx_mouse_dx[1];
        mouse_y += hx_mouse_dy[0] + hx_mouse_dy[1];
        if (hx_mouse_present[0] | hx_mouse_present[1]) {
            hx_text_hex16(8, 10, (u16)mouse_x);
            hx_text_hex16(13, 10, (u16)mouse_y);
            hx_text_hex16(18, 10, hx_mouse_buttons[0] | hx_mouse_buttons[1]);
        } else {
            hx_text_print(8, 10, "NONE          ");
        }
        break;
    }
    if (++live_k == 5) live_k = 0;
}

static void frame(void) {
    hx_wait_vblank();
    live();
}

int main(void) {
    u16 st, i, n, f0, f1, want, ok;
    u32 ta, tb, dt, period, e;
    u8 s;

    hx_text_init();
    hx_text_print(1, 1, "HX422 T4 VBLANK");
    if (!hx_sig_ok || hx_core_rev < 3) {
        hx_text_print(1, 3, "NEEDS LEAN CORE 0 3 STOPPED");
        hx_text_print(1, 4, "CORE REV");
        hx_text_dec2(10, 4, hx_core_rev);
        hx_text_screen_on();
        for (;;) ;
    }
    hx_text_print(1, 3, "CORE REV");
    hx_text_dec2(10, 3, hx_core_rev);
    hx_text_print(1, 4, "ARMED");
    hx_text_hex8(7, 4, HX_REG_ARMED);
    hx_text_print(11, 4, "AT RESET");
    hx_text_hex8(20, 4, hx_boot_armed);

    hx_text_print(1, 6, "FRAMES");
    hx_text_print(1, 7, "LAG");
    hx_text_print(1, 8, "TICKS");
    hx_text_print(1, 9, "PAD1");
    hx_text_print(13, 9, "PAD2");
    hx_text_print(1, 10, "MOUSE");
    hx_text_print(1, 24, "PRESS RESET: AT RESET MUST");
    hx_text_print(1, 25, "READ 01 AFTER THE REBOOT");
    hx_text_screen_on();

    period = (REG_STAT78 & 0x10) ? 19997UL : 16639UL;   /* PAL : NTSC, us */
    for (i = 0; i < 30; i++) frame();

    /* ---- 1. the handler through a 3 s release ---- */
    hx_text_print(1, 12, "HOLD 3 S");
    frame();
    f0 = hx_frames + hx_lag_frames;
    ta = hx_ticks();
    st = hx_release_hold(3000);
    f1 = hx_frames + hx_lag_frames;
    tb = hx_ticks();
    dt = tb - ta;
    want = 0;
    while (dt >= period) { dt -= period; want++; }
    n = f1 - f0;
    hx_text_print(10, 12, "ST");
    hx_text_hex8(13, 12, st);
    hx_text_print(1, 13, "VBLANKS");
    hx_text_hex16(9, 13, n);
    hx_text_print(14, 13, "WANT");
    hx_text_hex16(19, 13, want);
    ok = (st == 0) && (want >= 150) && (n + 2 >= want) && (n <= want + 2);
    verdict(13, ok);

    /* ---- 2. ticks against the RTC's second edges, 60 s apart ---- */
    hx_text_print(1, 15, "RTC 60 S");
    hx_text_print(10, 15, "SYNC");
    s = CLOCK_SEC;
    ta = hx_ticks();
    /* tight, to catch the edge closely, but never for ever: a clock that
     * has stopped is a result, not a reason to hang */
    while (CLOCK_SEC == s) {
        if (hx_ticks() - ta > 4000000UL) {
            hx_text_print(10, 15, "CLOCK STOPPED");
            fails++;
            hx_text_print(1, 19, "T4 FAIL");
            hx_text_hex16(9, 19, fails);
            for (;;) frame();
        }
    }
    ta = hx_ticks();
    s = CLOCK_SEC;
    n = 0;
    hx_text_print(10, 15, "    ");
    while (n < 59) {
        frame();
        if (CLOCK_SEC != s) {
            s = CLOCK_SEC;
            n++;
            hx_text_dec2(10, 15, n);
        }
    }
    tb = hx_ticks();
    while (CLOCK_SEC == s) {               /* the 60th edge, tightly again */
        if (hx_ticks() - tb > 4000000UL) break;
    }
    tb = hx_ticks();
    hx_text_dec2(10, 15, 60);
    dt = tb - ta;
    hx_text_print(1, 16, "TICKS");
    print_dec(7, 16, dt);
    hx_text_print(1, 17, "ERR US");
    if (dt >= 60000000UL) {
        e = dt - 60000000UL;
        hx_text_print(8, 17, "+");
    } else {
        e = 60000000UL - dt;
        hx_text_print(8, 17, "-");
    }
    print_dec(9, 17, e);
    verdict(17, e <= 20000UL);             /* 333 ppm: both crystals plus loop jitter */

    hx_text_print(1, 19, fails ? "T4 FAIL" : "T4 PASS");
    if (fails) hx_text_hex16(9, 19, fails);

    for (;;) frame();
    return 0;
}
