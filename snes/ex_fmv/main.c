/* ============================================================
 *  ex_fmv -- full-motion video through the hxaudio library (F2).
 *
 *  Plays fmv.hxv (240x200, 20 fps, with its soundtrack; made by
 *  tools/hx422_fmvpack from the HX-421 encoder's output) from the ROM's
 *  folder, then shows what the player counted:
 *
 *    ST       0 = played; otherwise why not ($44 = no fmv.hxv)
 *    FRAMES   frames in the clip
 *    SHOWN    frames flipped: FRAMES, less any skipped
 *    SKIPPED  frames dropped to keep up with the sound: should be 0
 *    STALLS   windows with no part ready (the first ring fill counts here)
 *    WAITS    flip windows held for the sound: about one in 600 at
 *             60.1 Hz against 20.00 fps, so a few per clip is right
 *    UND      the soundtrack's underruns: must stay 00
 *    ENDV     the latest line a DMA ended on, in hex: 0000 = always in
 *             vblank; up to 000C (line 12) is in time
 *    LATE     windows whose DMA ran past line 12 (the top lines black)
 *    CBUSY    times the picture came on with the next copy still running:
 *             its PSRAM burst can show as a faint line, so 0000 is best
 *
 *    START    play it again (and, while it plays, stop it)
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "hx_audio.h"
#include "hx_fmv.h"
#include "build_id.h"

#define K_START  0x1000

#define REG(a)   (*(volatile u8 *)(a))

u16 plays, last_st;

static void screen(void) {
    REG(0x002100) = 0x80;
    REG(0x002125) = 0; REG(0x002130) = 0;   /* the clip's colour window, off */
    tm_setup();
    REG(0x00210D) = 0; REG(0x00210D) = 0;         /* the clip's scroll, undone */
    REG(0x00210E) = 0xFF; REG(0x00210E) = 0x03;
    tm_print(1, 1, "EX FMV");
    tm_print(8, 1, HX_BUILD);
    tm_print(1, 3, "PLAYS");     tm_hex16(12, 3, plays);
    tm_print(1, 4, "ST");        tm_hex8(12, 4, last_st);
    tm_print(1, 6, "FRAMES");    tm_hex16(12, 6, hx_fmv_frames);
    tm_print(1, 7, "SHOWN");     tm_hex16(12, 7, hx_fmv_shown);
    tm_print(1, 8, "SKIPPED");   tm_hex16(12, 8, hx_fmv_skipped);
    tm_print(1, 9, "STALLS");    tm_hex16(12, 9, hx_fmv_stalls);
    tm_print(1, 10, "WAITS");    tm_hex16(12, 10, hx_fmv_waits);
    tm_print(1, 11, "UND");      tm_hex8(12, 11, hx_music_underruns());
    tm_print(1, 12, "QUIT");     tm_hex8(12, 12, hx_fmv_quit);
    tm_print(1, 13, "ENDV");     tm_hex16(12, 13, hx_fmv_endv);
    tm_print(1, 14, "LATE");     tm_hex16(12, 14, hx_fmv_late);
    tm_print(1, 15, "CBUSY");    tm_hex16(12, 15, hx_fmv_cbusy);
    tm_print(1, 16, "SD DELAY");  tm_hex16(12, 16, hx_fmv_sd_delay);
    tm_print(1, 17, "UB LATE");   tm_hex16(12, 17, hx_fmv_ublate);
    tm_print(1, 18, "UB MAX");    tm_hex16(12, 18, hx_fmv_ubmax);
    tm_print(1, 19, "STALE");     tm_hex16(12, 19, hx_fmv_stale);  tm_hex16(18, 19, hx_fmv_stalev);
    tm_print(1, 21, "START PLAYS FMV HXV");
    tm_screen_on();
}

int main(void) {
    u16 st;

    plays = 0; last_st = 0;              /* power-on WRAM is $55s, not zeros */
    REG(0x002100) = 0x80;
    tm_setup();
    tm_print(1, 1, "EX FMV");
    tm_print(8, 1, HX_BUILD);
    if (!hx_sig_ok || hx_core_rev < 33) {
        tm_print(1, 3, "NEEDS CORE 0 33");
        tm_screen_on();
        for (;;) ;
    }
    tm_screen_on();

    hx_apu_init();
    st = hx_audio_init();
    if (st) { REG(0x002100) = 0x80; tm_print(1, 3, "NEEDS LEAN CORE"); tm_screen_on(); for (;;) ; }

    for (;;) {
        if (plays & 1) hx_fmv_sd_delay = 80;  /* test: odd plays read 8 ms later */
        else hx_fmv_sd_delay = 0;
        last_st = hx_fmv_play("fmv.hxv");
        plays++;
        screen();
        do hx_wait_vblank(); while (hx_pad_held[0] & K_START);   /* a START that quit it */
        do hx_wait_vblank(); while (!(hx_pad_new[0] & K_START));
    }
    return 0;
}
