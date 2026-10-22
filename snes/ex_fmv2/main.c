/* ============================================================
 *  ex_fmv2 -- two-layer full-motion video through the hxaudio library.
 *
 *  Plays fmv2.hxv (240x192, 20 fps, gray layer, subtitles, with its
 *  soundtrack; made by tools/encode-fmv2l.ps1 -Height 192) from the ROM's
 *  folder, then shows what the player counted:
 *
 *    ST       0 = played; otherwise why not ($44 = no fmv2.hxv,
 *             $10 = not a version 3 or 4 two-layer file, $13 = core too old)
 *    FRAMES   frames in the clip
 *    SHOWN    frames flipped: FRAMES, less any skipped
 *    SKIPPED  frames dropped to keep up with the sound: should be 0
 *    STALLS   pictures with no siphon because the record wasn't in yet
 *             (the first ring fill counts here)
 *    WAITS    windows held back for the sound: a few per clip is right
 *    UND      the soundtrack's underruns: must stay 00
 *    LATE     bursts that ran past line 16 (the top lines black)
 *    SIPMISS  siphons dropped because a burst ran past line 33
 *    LINES    the most lines each burst (V1, V2, V0) took from line 209
 *    PORT UND the stream port's underruns: must stay 0000
 *
 *    L / R    choose the subtitle track, or OFF (the file's language tags
 *             are shown; a clip without tracks has just one)
 *    SELECT   choose the soundtrack (a language: a full mix each)
 *    START    play it again with them (and, while it plays, stop it)
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "hx_audio.h"
#include "hx_fmv2.h"
#include "build_id.h"

#define K_START  0x1000
#define K_SELECT 0x2000
#define K_L      0x0020
#define K_R      0x0010

#define REG(a)   (*(volatile u8 *)(a))

u16 plays, last_st, sub, aud;

/* the track choice, on rows 21-22 (the screen is on: blank around it) */
static void tracks(void) {
    REG(0x002100) = 0x80;
    tm_print(1, 21, "SUBTITLES                     ");
    if (sub == HX_FMV2_SUBS_OFF) tm_print(12, 21, "OFF");
    else { tm_dec2(12, 21, sub); tm_print(15, 21, hx_fmv2_subtag[sub]); }
    tm_print(20, 21, "OF"); tm_dec2(23, 21, hx_fmv2_nsub);
    tm_print(1, 22, "SOUNDTRACK                    ");
    tm_dec2(12, 22, aud); tm_print(15, 22, hx_fmv2_audtag[aud]);
    tm_print(20, 22, "OF"); tm_dec2(23, 22, hx_fmv2_naudio);
    tm_print(1, 24, "L R SUBTITLES  SELECT SOUND");
    REG(0x002100) = 0x0F;
}

static void screen(void) {
    u16 und;
    und = (u16)REG(0x003C54) | ((u16)REG(0x003C55) << 8);
    REG(0x002100) = 0x80;
    REG(0x00420C) = 0;
    REG(0x002125) = 0; REG(0x002130) = 0; REG(0x002131) = 0;   /* the clip's window and colour math, off */
    REG(0x00212D) = 0;
    tm_setup();
    REG(0x00210D) = 0; REG(0x00210D) = 0;         /* the clip's scroll, undone */
    REG(0x00210E) = 0xFF; REG(0x00210E) = 0x03;
    tm_print(1, 1, "EX FMV2");
    tm_print(9, 1, HX_BUILD);
    tm_print(1, 3, "PLAYS");     tm_hex16(12, 3, plays);
    tm_print(1, 4, "ST");        tm_hex8(12, 4, last_st);
    tm_print(1, 6, "FRAMES");    tm_hex16(12, 6, hx_fv2_frames);
    tm_print(1, 7, "SHOWN");     tm_hex16(12, 7, hx_fv2_shown);
    tm_print(1, 8, "SKIPPED");   tm_hex16(12, 8, hx_fv2_skipped);
    tm_print(1, 9, "STALLS");    tm_hex16(12, 9, hx_fv2_stalls);
    tm_print(1, 10, "WAITS");    tm_hex16(12, 10, hx_fv2_waits);
    tm_print(1, 11, "UND");      tm_hex8(12, 11, hx_music_underruns());
    tm_print(1, 12, "QUIT");     tm_hex8(12, 12, hx_fv2_quit);
    tm_print(1, 13, "LATE");     tm_hex16(12, 13, hx_fv2_late);
    tm_print(1, 14, "SIPMISS");  tm_hex16(12, 14, hx_fv2_sipmiss);
    tm_print(1, 15, "LINES");    tm_dec2(12, 15, hx_fv2_vmax[0]);
    tm_dec2(15, 15, hx_fv2_vmax[1]); tm_dec2(18, 15, hx_fv2_vmax[2]);
    tm_print(1, 16, "PORT UND"); tm_hex16(12, 16, und);
    tm_print(1, 17, "SEEKS");    tm_hex16(12, 17, hx_fv2_seeks);
    tm_print(1, 19, "START PLAYS FMV2 HXV");
    tm_screen_on();
}

int main(void) {
    u16 st;

    plays = 0; last_st = 0;              /* power-on WRAM is $55s, not zeros */
    REG(0x002100) = 0x80;
    tm_setup();
    tm_print(1, 1, "EX FMV2");
    tm_print(9, 1, HX_BUILD);
    if (!hx_sig_ok || hx_core_rev < 36) {
        tm_print(1, 3, "NEEDS CORE 0 36");
        tm_screen_on();
        for (;;) ;
    }
    tm_screen_on();

    hx_apu_init();
    st = hx_audio_init();
    if (st) { REG(0x002100) = 0x80; tm_print(1, 3, "NEEDS LEAN CORE"); tm_screen_on(); for (;;) ; }

    sub = 0; aud = 0;
    for (;;) {
        last_st = hx_fmv2_play("fmv2.hxv", sub, aud);
        plays++;
        screen();
        tracks();
        do hx_wait_vblank(); while (hx_pad_held[0] & K_START);   /* a START that quit it */
        for (;;) {
            hx_wait_vblank();
            if (hx_pad_new[0] & K_START) break;
            if (hx_pad_new[0] & K_R) {           /* subtitles: 0 .. n-1, then OFF */
                if (sub == HX_FMV2_SUBS_OFF) sub = 0;
                else if (sub + 1 >= hx_fmv2_nsub) sub = HX_FMV2_SUBS_OFF;
                else sub++;
                tracks();
            }
            if (hx_pad_new[0] & K_L) {
                if (sub == HX_FMV2_SUBS_OFF) sub = hx_fmv2_nsub - 1;
                else if (sub == 0) sub = HX_FMV2_SUBS_OFF;
                else sub--;
                tracks();
            }
            if (hx_pad_new[0] & K_SELECT) {      /* soundtracks: 0 .. n-1 */
                aud++;
                if (aud >= hx_fmv2_naudio) aud = 0;
                tracks();
            }
        }
    }
    return 0;
}
