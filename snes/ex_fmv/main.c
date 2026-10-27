/* ============================================================
 *  ex_fmv -- full-motion video through the hxaudio library, either mode.
 *
 *  Plays fmv.hxv from the ROM's folder with hx_fmv_play, which reads the
 *  file's header and plays it in its own mode (tools/encode-hxv.ps1):
 *
 *    200    240x200, one 4bpp layer
 *    192hq  240x192, 4bpp + a gray layer, subtitles
 *
 *  Then it shows the mode, what the player counted, and the tracks:
 *
 *    ST       0 = played; otherwise why not ($44 = no fmv.hxv,
 *             $10 = not a clip this player knows, $13 = core too old)
 *    FRAMES   frames in the clip
 *    SHOWN    frames flipped: FRAMES, less any skipped
 *    SKIPPED  frames dropped to keep up with the sound: should be 0
 *    STALLS   200: windows with no part ready; 192hq: pictures with no
 *             siphon because the record wasn't in yet (the first ring
 *             fill counts here either way)
 *    WAITS    windows held back for the sound: a few per clip is right
 *    UND      the soundtrack's underruns: must stay 00
 *    LATE     windows whose DMA ran late (top lines black)
 *    200:     ENDV the latest line a window's DMA ended on (up to 000C is
 *             in time), CBUSY unblanks with the next copy still running
 *    192hq:   SIPMISS siphons dropped (a burst past line 33), LINES the
 *             most lines each burst (V1, V2, V0) took from line 209, PORT
 *             UND the stream port's underruns (must stay 0000)
 *
 *    L / R    the subtitle track, or OFF (192hq; the file's language tags
 *             are shown)
 *    SELECT   the soundtrack (a language: a full mix each)
 *    START    play it again with them (and, while it plays, stop it)
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "hx_audio.h"
#include "hx_internal.h"
#include "hx_fmv.h"
#include "hx_fmv2.h"                  /* the 192hq counters (hx_fv2_*) */
#include "build_id.h"

#define K_START  0x1000
#define K_SELECT 0x2000
#define K_L      0x0020
#define K_R      0x0010

#define REG(a)   (*(volatile u8 *)(a))

u16 plays, last_st, sub, aud;

/* the track choice, on rows 21-24 (the screen is on: blank around it) */
static void tracks(void) {
    REG(0x002100) = 0x80;
    hx_text_print(1, 21, "SUBTITLES                     ");
    if (!hx_fmv_nsub) hx_text_print(12, 21, "NONE IN THIS MODE");
    else {
        if (sub == HX_FMV2_SUBS_OFF) hx_text_print(12, 21, "OFF");
        else { hx_text_dec2(12, 21, sub); hx_text_print(15, 21, hx_fmv_subtag[sub]); }
        hx_text_print(20, 21, "OF"); hx_text_dec2(23, 21, hx_fmv_nsub);
    }
    hx_text_print(1, 22, "SOUNDTRACK                    ");
    hx_text_dec2(12, 22, aud); hx_text_print(15, 22, hx_fmv_audtag[aud]);
    hx_text_print(20, 22, "OF"); hx_text_dec2(23, 22, hx_fmv_naudio);
    hx_text_print(1, 24, "L R SUBTITLES  SELECT SOUND");
    REG(0x002100) = 0x0F;
}

static void screen(void) {
    u16 und;
    und = (u16)REG(0x003C54) | ((u16)REG(0x003C55) << 8);
    REG(0x002100) = 0x80;
    REG(0x00420C) = 0;
    REG(0x002125) = 0; REG(0x002130) = 0; REG(0x002131) = 0;   /* the clip's window and colour math, off */
    REG(0x00212D) = 0;
    hx_text_init();
    REG(0x00210D) = 0; REG(0x00210D) = 0;         /* the clip's scroll, undone */
    REG(0x00210E) = 0xFF; REG(0x00210E) = 0x03;
    hx_text_print(1, 1, "EX FMV");
    hx_text_print(8, 1, HX_BUILD);
    hx_text_print(1, 3, "PLAYS");     hx_text_hex16(12, 3, plays);
    hx_text_print(1, 4, "ST");        hx_text_hex8(12, 4, last_st);
    hx_text_print(18, 3, "MODE");
    if (hx_fmv_mode == HX_FMV_200) hx_text_print(23, 3, "200");
    else if (hx_fmv_mode == HX_FMV_192HQ) hx_text_print(23, 3, "192HQ");
    hx_text_print(1, 11, "UND");      hx_text_hex8(12, 11, hx_music_underruns());
    if (hx_fmv_mode == HX_FMV_192HQ) {
        hx_text_print(1, 6, "FRAMES");    hx_text_hex16(12, 6, hx_fv2_frames);
        hx_text_print(1, 7, "SHOWN");     hx_text_hex16(12, 7, hx_fv2_shown);
        hx_text_print(1, 8, "SKIPPED");   hx_text_hex16(12, 8, hx_fv2_skipped);
        hx_text_print(1, 9, "STALLS");    hx_text_hex16(12, 9, hx_fv2_stalls);
        hx_text_print(1, 10, "WAITS");    hx_text_hex16(12, 10, hx_fv2_waits);
        hx_text_print(1, 12, "QUIT");     hx_text_hex8(12, 12, hx_fv2_quit);
        hx_text_print(1, 13, "LATE");     hx_text_hex16(12, 13, hx_fv2_late);
        hx_text_print(1, 14, "SIPMISS");  hx_text_hex16(12, 14, hx_fv2_sipmiss);
        hx_text_print(1, 15, "LINES");    hx_text_dec2(12, 15, hx_fv2_vmax[0]);
        hx_text_dec2(15, 15, hx_fv2_vmax[1]); hx_text_dec2(18, 15, hx_fv2_vmax[2]);
        hx_text_print(1, 16, "PORT UND"); hx_text_hex16(12, 16, und);
    } else {
        hx_text_print(1, 6, "FRAMES");    hx_text_hex16(12, 6, hx_fmv_frames);
        hx_text_print(1, 7, "SHOWN");     hx_text_hex16(12, 7, hx_fmv_shown);
        hx_text_print(1, 8, "SKIPPED");   hx_text_hex16(12, 8, hx_fmv_skipped);
        hx_text_print(1, 9, "STALLS");    hx_text_hex16(12, 9, hx_fmv_stalls);
        hx_text_print(1, 10, "WAITS");    hx_text_hex16(12, 10, hx_fmv_waits);
        hx_text_print(1, 12, "QUIT");     hx_text_hex8(12, 12, hx_fmv_quit);
        hx_text_print(1, 13, "LATE");     hx_text_hex16(12, 13, hx_fmv_late);
        hx_text_print(1, 14, "ENDV");     hx_text_hex16(12, 14, hx_fmv_endv);
        hx_text_print(1, 15, "PORT UND"); hx_text_hex16(12, 15, und);
    }
    hx_text_print(1, 19, "START PLAYS FMV HXV");
    hx_text_screen_on();
}

int main(void) {
    u16 st;

    plays = 0; last_st = 0;              /* power-on WRAM is $55s, not zeros */
    REG(0x002100) = 0x80;
    hx_text_init();
    hx_text_print(1, 1, "EX FMV");
    hx_text_print(8, 1, HX_BUILD);
    if (!hx_sig_ok || hx_core_rev < 33) {
        hx_text_print(1, 3, "NEEDS CORE 0 33");
        hx_text_screen_on();
        for (;;) ;
    }
    hx_text_screen_on();

    hx_apu_init();
    st = hx_audio_init();
    if (st) { REG(0x002100) = 0x80; hx_text_print(1, 3, "NEEDS LEAN CORE"); hx_text_screen_on(); for (;;) ; }

    sub = 0; aud = 0;
    for (;;) {
        last_st = hx_fmv_play("fmv.hxv", sub, aud);
        plays++;
        screen();
        tracks();
        do hx_wait_vblank(); while (hx_pad_held[0] & K_START);   /* a START that quit it */
        for (;;) {
            hx_wait_vblank();
            if (hx_pad_new[0] & K_START) break;
            if ((hx_pad_new[0] & K_R) && hx_fmv_nsub) {        /* subtitles: 0 .. n-1, then OFF */
                if (sub == HX_FMV2_SUBS_OFF) sub = 0;
                else if (sub + 1 >= hx_fmv_nsub) sub = HX_FMV2_SUBS_OFF;
                else sub++;
                tracks();
            }
            if ((hx_pad_new[0] & K_L) && hx_fmv_nsub) {
                if (sub == HX_FMV2_SUBS_OFF) sub = hx_fmv_nsub - 1;
                else if (sub == 0) sub = HX_FMV2_SUBS_OFF;
                else sub--;
                tracks();
            }
            if (hx_pad_new[0] & K_SELECT) {                    /* soundtracks: 0 .. n-1 */
                aud++;
                if (aud >= hx_fmv_naudio) aud = 0;
                tracks();
            }
        }
    }
    return 0;
}
