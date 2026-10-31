/* ============================================================
 *  hx422_fx1 -- FX1: the mixer's echo and reverb (core rev 0.49).
 *
 *  Two sounds in four handles, each with its own sends (hx_sfx_set_send):
 *
 *    A       the arpeggio (g2bone.wav), dry
 *    B       the arpeggio, all into the echo
 *    Y       the arpeggio, all into the reverb
 *    X       the blip (g2bpcm8.wav), into both, through HX_SFX_SEND (a
 *            one-play override on a dry handle)
 *    L       the next echo: OFF, SLAP (80 ms, few repeats), PING (250 ms,
 *            ping-pong, darker each time), LONG (600 ms, dark, many), FREEZE
 *            (LONG's line stops taking sound: what is in it repeats on)
 *    R       the next reverb: OFF, ROOM, HALL, HUGE
 *    SELECT  music on / off (g3song.wav on its stream lane)
 *    START   the music's sends: dry / into the reverb (hx_voice_send)
 *
 *  Each new echo or reverb restarts its line, so it fades in from silence
 *  (what the SRAM held is never heard). PASS is the mixer's last pass in
 *  clocks of 2,048 (the effects add about 650); OVR counts passes that
 *  overran and must stay 00, with the storm of a held SELECT + A + B + Y
 *  too.
 *
 *  The second bus: the bank from $2D000 as always, the echo's line at
 *  $5C000 (up to 612 ms), the reverb's 32 KB at $78000.
 *
 *  Needs core rev 0.49+ and the files above on the card (build-rom.ps1
 *  writes them).
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "hx_audio.h"
#include "hx_internal.h"
#include "hx_audio_hw.h"
#include "build_id.h"

#define K_B      0x8000
#define K_Y      0x4000
#define K_SELECT 0x2000
#define K_START  0x1000
#define K_A      0x0080
#define K_X      0x0040
#define K_L      0x0020
#define K_R      0x0010

#define ECHO_AT  0x5C000UL
#define REV_AT   0x78000UL
#define MX_PASS_LO (*(volatile u8 *)0x003C9D)
#define MX_PASS_HI (*(volatile u8 *)0x003C9E)

hx_sfx arp, blip;
u16 st, nw, echo, rev, music, msend, pass, pass_max;

static void halt(void) {
    for (;;) hx_wait_vblank();
}

static void fail(const char *what, u16 code) {
    hx_text_print(1, 3, what);
    hx_text_print(1, 4, "STATUS");
    hx_text_hex8(8, 4, code);
    halt();
}

/* the echoes: each a restart of the line, then its mix */
static void echo_next(void) {
    echo = (echo == 4) ? 0 : (u16)(echo + 1);
    switch (echo) {
    case 1:                                             /* SLAP: 80 ms */
        hx_echo_fir(HX_FIR4(127, 0, 0, 0), 0UL);
        hx_echo_mix(0x2400, 0x5800, 0x5800, 0);
        hx_echo_on(ECHO_AT, 3750, 0);
        break;
    case 2:                                             /* PING: 250 ms, crossing, darker */
        hx_echo_fir(HX_FIR4(70, 34, 14, 6), HX_FIR4(3, 1, 0, 0));
        hx_echo_mix(0x4600, 0x6000, 0x6000, HX_FX_PINGPONG);
        hx_echo_on(ECHO_AT, 11719, 0);
        break;
    case 3:                                             /* LONG: 600 ms, dark, many */
        hx_echo_fir(HX_FIR4(40, 30, 22, 14), HX_FIR4(9, 6, 4, 2));
        hx_echo_mix(0x6000, 0x5000, 0x5000, 0);
        hx_echo_on(ECHO_AT, 28125, 0);
        break;
    case 4:                                             /* FREEZE: LONG's line, held */
        hx_echo_mix(0x7FFF, 0x5000, 0x5000, HX_FX_FREEZE);
        break;
    default:
        hx_echo_off();
        break;
    }
}

static void rev_next(void) {
    rev = (rev == 3) ? 0 : (u16)(rev + 1);
    switch (rev) {
    case 1: hx_reverb_mix(0x7000, 0x4000, 0x0800, 0x1800, 0x1800); break;   /* ROOM */
    case 2: hx_reverb_mix(0x7B00, 0x2000, 0x0800, 0x1C00, 0x1C00); break;   /* HALL */
    case 3: hx_reverb_mix(0x7E00, 0x1000, 0x0700, 0x2000, 0x2000); break;   /* HUGE */
    default: hx_reverb_off(); return;
    }
    if (rev == 1) hx_reverb_on(REV_AT, 0);              /* a restart only from OFF */
}

static const char *echo_name(void) {
    switch (echo) {
    case 1: return "SLAP  ";
    case 2: return "PING  ";
    case 3: return "LONG  ";
    case 4: return "FREEZE";
    default: return "OFF   ";
    }
}

static const char *rev_name(void) {
    switch (rev) {
    case 1: return "ROOM";
    case 2: return "HALL";
    case 3: return "HUGE";
    default: return "OFF ";
    }
}

int main(void) {
    hx_text_init();
    if (hx_sig_ok) hx_text_shadow_on();
    hx_text_print(1, 1, "FX1 ECHO AND REVERB");
    hx_text_print(22, 1, HX_BUILD);
    hx_text_screen_on();
    if (!hx_sig_ok || hx_core_rev < 49) {
        hx_text_print(1, 3, "NEEDS CORE REV 0.49+   REV");
        hx_text_hex8(28, 3, hx_core_rev);
        halt();
    }
    hx_apu_init();                              /* unmutes the console's audio */
    st = hx_audio_init();
    if (st) fail("AUDIO INIT FAILED", st);
    st = hx_sfx_load("g2bone.wav", &arp);
    if (st) fail("ARPEGGIO LOAD FAILED", st);
    st = hx_sfx_load("g2bpcm8.wav", &blip);
    if (st) fail("BLIP LOAD FAILED", st);
    st = hx_music_load_at("g3song.wav", 88200UL, 0UL);
    if (st) fail("MUSIC LOAD FAILED", st);
    if (hx_bank_top > ECHO_AT) fail("BANK OVER THE ECHO", 0);
    hx_sfx_set(0, &arp, 256, 0);
    hx_sfx_set(1, &arp, 256, 0);
    hx_sfx_set_send(1, 256, 15, 0);
    hx_sfx_set(2, &arp, 256, 0);
    hx_sfx_set_send(2, 256, 0, 15);
    hx_sfx_set(3, &blip, 256, 0);

    hx_text_print(1, 3, "ECHO          REVERB");
    hx_text_print(1, 4, "MUSIC         SENDS");
    hx_text_print(1, 5, "PASS      MAX       OVR");
    hx_text_print(1, 19, "A DRY  B ECHO  Y REVERB  X BOTH");
    hx_text_print(1, 20, "L NEXT ECHO  R NEXT REVERB");
    hx_text_print(1, 21, "SELECT MUSIC  START MUSIC SENDS");
    hx_text_print(1, 23, "OVR MUST STAY 00");

    for (;;) {
        hx_wait_vblank();
        hx_frame_begin();
        nw = hx_pad_new[0];
        if (nw & K_A) HX_SFX_PLAY(0);
        if (nw & K_B) HX_SFX_PLAY(1);
        if (nw & K_Y) HX_SFX_PLAY(2);
        if (nw & K_X) { HX_SFX_SEND(15, 15); HX_SFX_PLAY(3); }
        if (nw & K_L) echo_next();
        if (nw & K_R) rev_next();
        if (nw & K_SELECT) {
            if (music) { hx_music_stop(); music = 0; }
            else if (!hx_music_play()) music = 1;
        }
        if (nw & K_START) msend = (u16)!msend;
        if (music) {                            /* the stream voices, every frame: a restart rewrites them */
            hx_voice_send(0, 0, msend ? 6 : 0);
            hx_voice_send(1, 0, msend ? 6 : 0);
        }
        pass = (u16)MX_PASS_LO | ((u16)MX_PASS_HI << 8);
        if (pass > pass_max) pass_max = pass;
        hx_text_print(6, 3, echo_name());
        hx_text_print(22, 3, rev_name());
        hx_text_print(7, 4, music ? "ON " : "OFF");
        hx_text_print(21, 4, msend ? "REVERB" : "DRY   ");
        hx_text_hex16(6, 5, pass);
        hx_text_hex16(15, 5, pass_max);
        hx_text_hex8(25, 5, hx_mixer_overruns());
    }
    return 0;
}
