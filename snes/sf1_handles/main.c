/* ============================================================
 *  hx422_sf1 -- SF1: sound handles, loops, pitch, envelopes, and the bank
 *  kept over an FMV (core rev 0.46; PS1 until rev 0.42 played the same
 *  sounds from PSRAM).
 *
 *  Five sounds are loaded with hx_sfx_load_kept: each file into PSRAM, its
 *  audio copied into the bank, both remembered. They go in handles 0-4; a
 *  play is one store (HX_SFX_PLAY).
 *
 *    A       sweep  (sf1sw16.wav, 16-bit 44.1 kHz, 1.5 s: 200 Hz -> 4 kHz)
 *    B       arpeggio (g2bone.wav, IMA ADPCM 22 kHz: the block align path)
 *    Y       ramp   (sf1ramp8.wav, 8-bit 22 kHz, 2 s: a rising tone), with a
 *            counted loop: 0.5-1.0 s two more times, then on to the end. You
 *            hear it climb, drop back twice, then climb all the way
 *    X       blip   (g2bpcm8.wav, 8-bit 11 kHz, short)
 *    L       loop on / off: g2bloop.wav (IMA) looping from frame 3,333 until
 *            stopped (HX_SFX_STOP, one store); the seam must be silent
 *    UP/DOWN the arpeggio (B's sound) again, a step higher / lower each
 *            press: HX_SFX_PITCH, the ratio up or down by 1/16 (about a
 *            semitone), shown as PITCH (4000 = as recorded)
 *    RIGHT   the arpeggio at PITCH 4000 again
 *    LEFT    the next envelope (handles 5-9 on the same sounds; the one
 *            before is stopped first, so a time release fades it out):
 *              ADSR   the loop tone: 100 ms in, 200 ms down to half, held;
 *                     the next press releases it over 0.5 s
 *              ZAP    the loop tone: 5 ms in, gone in 0.3 s, swept from an
 *                     octave up to an octave down in 150 ms
 *              BURST3 the arpeggio three times, fading and falling an
 *                     octave over all three
 *              BURST8 the same record with eight: the same shapes, longer
 *              CHARGE the loop tone four times, rising two octaves over
 *                     all four, fading in over the first quarter and out
 *                     over the last tenth
 *    R       music on / off (g3song.wav on its stream lane)
 *    SELECT  storm: 12 plays at once (4 sweeps, 4 arpeggios, 4 ramps)
 *    START   "an FMV": first press stops the sounds, overwrites the whole
 *            bank (as a clip's video ring does) and calls hx_data_reset, as
 *            the players do; the next press restores it (hx_bank_restore)
 *
 *  The bank is summed on the FPGA after loading (BANK SUM): after the wipe
 *  it must read BAD, after the restore OK again, and the sounds must play
 *  as before. RESTORE US is how long hx_bank_restore took. PLAY US is how
 *  long the last button's plays took; DROPPED counts plays with no voice
 *  free (a second storm while the first plays). FRAME US is hx_frame_begin:
 *  with nothing queued, no release at all. (PS1's L, the slow C path, is
 *  gone: with every sound resident both paths read the same bytes.)
 *
 *  Needs core rev 0.46+, firmware with WAVINFO and LOAD2, and the files
 *  above on the card (build-rom.ps1 writes them).
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "hx_audio.h"
#include "hx_internal.h"
#include "hx_audio_hw.h"         /* hx_keyoff */
#include "build_id.h"
#include "b2sum.h"

#define K_B      0x8000
#define K_Y      0x4000
#define K_SELECT 0x2000
#define K_START  0x1000
#define K_UP     0x0800
#define K_DOWN   0x0400
#define K_RIGHT  0x0100
#define K_LEFT   0x0200
#define NENV     5
#define H_ENV    5                      /* the envelope handles, 5-9 */
#define K_A      0x0080
#define K_X      0x0040
#define K_L      0x0020
#define K_R      0x0010

#define NSND     5
#define PS_BASE  0x500000UL             /* PSRAM: the kept files, $50:0000 up */

hx_sfx snd[NSND];
hx_wav wi;
u32 ps_at, bank_len;
u16 st, k, nw, fb, music, looping, pitch, env, dt, dt_max, play_us, restore_us, lag0, wiped;
u16 sum1, sum2;
u32 t0, t1;

/* 816-tcc: a static table of pointers keeps only their low 16 bits, so
   names and slots come from switches (pointers made at run time) */
static const char *name_of(u16 i) {
    switch (i) {
    case 0: return "sf1sw16.wav";
    case 1: return "g2bone.wav";
    case 2: return "sf1ramp8.wav";
    case 3: return "g2bpcm8.wav";
    default: return "g2bloop.wav";
    }
}
static const char *label_of(u16 i) {
    switch (i) {
    case 0: return "SWEEP";
    case 1: return "ARPEG";
    case 2: return "RAMP ";
    case 3: return "BLIP ";
    default: return "LOOP ";
    }
}
static hx_sfx *snd_of(u16 i) {
    switch (i) {
    case 0: return &snd[0];
    case 1: return &snd[1];
    case 2: return &snd[2];
    case 3: return &snd[3];
    default: return &snd[4];
    }
}

static void halt(void) {
    for (;;) hx_wait_vblank();
}

static void fail(const char *what, u16 code) {
    hx_text_print(1, 3, what);
    hx_text_print(1, 4, "STATUS");
    hx_text_hex8(8, 4, code);
    halt();
}

static void load_all(void) {
    ps_at = PS_BASE;
    for (k = 0; k < NSND; k++) {
        st = hx_wav_info(name_of(k), &wi);
        if (st) fail("INFO FAILED", st);
        st = hx_sfx_load_kept(name_of(k), ps_at, snd_of(k));
        if (st) fail("LOAD FAILED", st);
        ps_at += (wi.data_off + wi.size + 1UL) & 0xFFFFFFFEUL;
        hx_text_print(1, 9 + k, label_of(k));
        hx_text_hex16(7, 9 + k, (u16)(snd[k].at >> 16));
        hx_text_hex16(11, 9 + k, (u16)snd[k].at);
        hx_text_hex16(17, 9 + k, (u16)(wi.size >> 16));
        hx_text_hex16(21, 9 + k, (u16)wi.size);
        hx_sfx_set(k, snd_of(k), 256, 0);               /* handle k */
    }
    hx_sfx_set_loop(2, &snd[2], 256, 0, 11025UL, 22050UL, 2);          /* the ramp: twice more, then on */
    hx_sfx_set_loop(4, &snd[4], 256, 0, 3333UL, 0UL, HX_SFX_FOREVER);  /* until stopped */
    /* the envelopes */
    hx_sfx_set_loop(5, &snd[4], 256, 0, 3333UL, 0UL, HX_SFX_FOREVER);
    hx_sfx_set_env(5, HX_ADSR(HX_ENV_TIME, HX_ENV_MS(100), HX_ENV_MS(200), 128, HX_ENV_MS(500)), 0UL);
    hx_sfx_set_loop(6, &snd[4], 256, 0, 3333UL, 0UL, HX_SFX_FOREVER);
    hx_sfx_set_env(6, HX_ADSR(HX_ENV_TIME, HX_ENV_MS(5), HX_ENV_MS(310), 0, HX_ENV_MS(5)),
                   HX_SWEEP(HX_ENV_TIME, HX_ENV_MS(155), HX_ENV_SEMIS(12), HX_ENV_SEMIS(-12)));
    hx_sfx_set_loop(7, &snd[1], 256, 0, 0UL, 0UL, 2);
    hx_sfx_set_env(7, HX_ADSR(HX_ENV_WHOLE, HX_ENV_SHARE(1, 50), HX_ENV_SHARE(1, 1), 0, HX_ENV_SHARE(1, 50)),
                   HX_SWEEP(HX_ENV_WHOLE, HX_ENV_SHARE(1, 1), 0, HX_ENV_SEMIS(-12)));
    hx_sfx_set_loop(8, &snd[1], 256, 0, 0UL, 0UL, 7);
    hx_sfx_set_env(8, HX_ADSR(HX_ENV_WHOLE, HX_ENV_SHARE(1, 50), HX_ENV_SHARE(1, 1), 0, HX_ENV_SHARE(1, 50)),
                   HX_SWEEP(HX_ENV_WHOLE, HX_ENV_SHARE(1, 1), 0, HX_ENV_SEMIS(-12)));
    hx_sfx_set_loop(9, &snd[4], 256, 0, 3333UL, 0UL, 3);
    hx_sfx_set_env(9, HX_ADSR(HX_ENV_WHOLE, HX_ENV_SHARE(1, 4), HX_ENV_SHARE(1, 1), 255, HX_ENV_SHARE(1, 10)),
                   HX_SWEEP(HX_ENV_WHOLE, HX_ENV_SHARE(1, 1), HX_ENV_SEMIS(-12), HX_ENV_SEMIS(12)));
    bank_len = hx_bank_top - HX_BANK_BASE;
}

/* the bank's sum, against the one taken after loading */
static u16 bank_ok(void) {
    b2_sum(HX_BANK_BASE, bank_len);
    return (u16)(b2_s1 == sum1 && b2_s2 == sum2);
}

/* the storm's twelve, written out with constants, as game code would play
   them (a loop over tables cost more than the plays in 816-tcc) */
static void storm(void) {
    hx_sfx_play_at(0, 140, -115);
    hx_sfx_play_at(1, 140, -94);
    hx_sfx_play_at(2, 140, -73);
    hx_sfx_play_at(0, 140, -52);
    hx_sfx_play_at(1, 140, -31);
    hx_sfx_play_at(2, 140, -10);
    hx_sfx_play_at(0, 140, 11);
    hx_sfx_play_at(1, 140, 32);
    hx_sfx_play_at(2, 140, 53);
    hx_sfx_play_at(0, 140, 74);
    hx_sfx_play_at(1, 140, 95);
    hx_sfx_play_at(2, 140, 116);
}

/* what a clip does to the bank: the sounds stop, the video ring overwrites
   the second bus from $28000, and the player calls hx_data_reset */
static void fake_fmv(void) {
    hx_keyoff(0xFFF8);                                  /* the pool voices */
    looping = 0;
    env = 0;
    hx_bank_copy_now(PS_BASE + 0x1000UL, HX_BANK_BASE, bank_len);   /* other bytes over it all */
    hx_data_reset();
}

static const char *env_name(void) {
    switch (env) {
    case 1: return "ADSR  ";
    case 2: return "ZAP   ";
    case 3: return "BURST3";
    case 4: return "BURST8";
    case 5: return "CHARGE";
    default: return "      ";
    }
}

static void stats(void) {
    hx_text_hex16(10, 3, dt);   hx_text_hex16(15, 3, dt_max);
    hx_text_hex8(7, 4, hx_mixer_overruns());
    hx_text_hex16(18, 4, hx_lag_frames - lag0);
    hx_text_hex16(10, 5, play_us);
    hx_text_hex8(24, 5, hx_sfx_dropped());
    hx_text_hex16(8, 6, hx_voices_active());
    hx_text_hex16(13, 15, restore_us);
    hx_text_print(7, 14, music ? "ON " : "OFF");
    hx_text_print(18, 14, looping ? "ON " : "OFF");
    hx_text_hex16(7, 16, pitch);
    hx_text_print(18, 16, env_name());
    if (fb & HX_FB_STUCK) hx_text_print(1, 17, "MOVER STUCK");
}

static void show_bank(void) {
    if (wiped) hx_text_print(10, 7, "WIPED   ");
    if (!b2_present()) hx_text_print(19, 7, "N/A");   /* a core without -BringUp: no checksum */
    else hx_text_print(19, 7, bank_ok() ? "OK " : "BAD");
}

int main(void) {
    hx_text_init();
    if (hx_sig_ok) hx_text_shadow_on();
    hx_text_print(1, 1, "SF1 SOUND HANDLES");
    hx_text_print(22, 1, HX_BUILD);
    hx_text_screen_on();
    if (!hx_sig_ok || hx_core_rev < 46) {
        hx_text_print(1, 3, "NEEDS CORE REV 0.46+   REV");
        hx_text_hex8(28, 3, hx_core_rev);
        halt();
    }
    hx_apu_init();                              /* unmutes the console's audio */
    st = hx_audio_init();
    if (st) fail("AUDIO INIT FAILED", st);
    hx_text_print(1, 8, "SOUND  BANK AT    BYTES");
    load_all();
    st = hx_music_load_at("g3song.wav", 88200UL, 0UL);
    if (st) fail("MUSIC LOAD FAILED", st);
    b2_sum(HX_BANK_BASE, bank_len);
    sum1 = b2_s1;
    sum2 = b2_s2;
    lag0 = hx_lag_frames;                       /* the loads above were long releases */

    hx_text_print(1, 3, "FRAME US      MAX");
    hx_text_print(1, 4, "OVR      LAG");
    hx_text_print(1, 5, "PLAY US         DROPPED");
    hx_text_print(1, 6, "ACTIVE");
    hx_text_print(1, 7, "BANK SUM LOADED");
    show_bank();
    hx_text_print(1, 14, "MUSIC        LOOP");
    hx_text_print(1, 15, "RESTORE US");
    hx_text_print(1, 16, "PITCH      ENV");
    pitch = HX_PITCH_ONE;
    hx_text_print(1, 19, "A SWEEP  B ARPEG  Y RAMP x3  X BLIP");
    hx_text_print(1, 20, "L LOOP ON/OFF  R MUSIC");
    hx_text_print(1, 21, "SELECT STORM OF 12");
    hx_text_print(1, 22, "START WIPE THE BANK / RESTORE IT");
    hx_text_print(1, 23, "UP/DN B AT PITCH  RIGHT 4000");
    hx_text_print(1, 25, "LEFT NEXT ENVELOPE");
    hx_text_print(1, 24, "OVR MUST STAY 00");

    for (;;) {
        hx_wait_vblank();
        t0 = hx_ticks();
        fb = hx_frame_begin();
        dt = (u16)(hx_ticks() - t0);
        if (dt > dt_max) dt_max = dt;

        nw = hx_pad_new[0];
        t1 = hx_ticks();
        if (!wiped) {
            if (nw & K_A) HX_SFX_PLAY(0);
            if (nw & K_B) HX_SFX_PLAY(1);
            if (nw & K_Y) HX_SFX_PLAY(2);
            if (nw & K_X) HX_SFX_PLAY(3);
            if (nw & K_L) {
                if (looping) HX_SFX_STOP(4);
                else HX_SFX_PLAY(4);
                looping = (u16)!looping;
            }
            if (nw & K_SELECT) storm();
            if (nw & (K_UP | K_DOWN | K_RIGHT)) {
                if ((nw & K_UP) && pitch < 0xF000) pitch = (u16)(pitch + (pitch >> 4));
                if ((nw & K_DOWN) && pitch > 0x0400) pitch = (u16)(pitch - (pitch >> 4));
                if (nw & K_RIGHT) pitch = HX_PITCH_ONE;
                t1 = hx_ticks();
                HX_SFX_PITCH(pitch);
                HX_SFX_PLAY(1);
            }
            if (nw & K_LEFT) {
                t1 = hx_ticks();
                if (env) HX_SFX_STOP(H_ENV - 1 + env);
                env = (env == NENV) ? 1 : (u16)(env + 1);
                HX_SFX_PLAY(H_ENV - 1 + env);
            }
            if (nw & (K_A | K_B | K_X | K_Y | K_L | K_SELECT | K_UP | K_DOWN | K_RIGHT | K_LEFT))
                play_us = (u16)(hx_ticks() - t1);
        }
        if (nw & K_R) {
            if (music) { hx_music_stop(); music = 0; }
            else if (!hx_music_play()) music = 1;
        }
        if (nw & K_START) {
            if (!wiped) {
                fake_fmv();
                wiped = 1;
            } else {
                t1 = hx_ticks();
                hx_bank_restore();
                restore_us = (u16)(hx_ticks() - t1);
                wiped = 0;
                hx_text_print(10, 7, "RESTORED");
                dt_max = 0;
                hx_sfx_dropped_clear();
                lag0 = hx_lag_frames;
            }
            show_bank();
        }
        stats();
    }
    return 0;
}
