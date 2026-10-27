/* ============================================================
 *  hx422_vc1 -- VC1: steering playing sounds (core rev 0.50): HX_STEER,
 *  a playing handle's volume, pan and pitch changed every frame by the
 *  FPGA's play machine, as a game moves a sound or bends an engine's pitch;
 *  and hx_voice_mix / hx_voice_bend, the asm functions for voices the
 *  65816 starts itself, for comparison.
 *
 *  A loop (g2bloop.wav, handle 0, until stopped) plays on one voice; the
 *  pad steers it while it plays (HX_STEER every frame):
 *
 *    A        the loop on / off (HX_SFX_PLAY / HX_SFX_STOP; the voice is
 *             hx_sfx_voice() after the play)
 *    LEFT/RIGHT  pan, held: 4 a frame (-128 .. 127)
 *    UP/DOWN  volume, held: 4 a frame (0 .. 511, 256 as recorded)
 *    L / R    a semitone down / up (-24 .. 24, HX_SEMITONE)
 *    X        ORBIT on / off: every frame the pan sweeps side to side and
 *             a vibrato bends the pitch
 *    B        STORM on / off: twelve more voices of the arpeggio (handle 1,
 *             looping), each steered every frame: the pans spread across,
 *             the pitches a chord
 *    Y        the storm's way, in turn: STEER (HX_STEER per voice, a C
 *             loop over arrays), LIST (one hx_steer_list over the twelve)
 *             or FUNCS (hx_voice_mix + hx_voice_bend per voice, asm)
 *    SELECT   everything back to the start
 *
 *  By ear: the loop follows the pad at once, steps in semitones with L/R,
 *  wobbles and circles in ORBIT, and the storm's chord holds, the same both
 *  ways. On screen (hex microseconds): STEER US one HX_STEER, FN US one
 *  hx_voice_mix, NULL US the timing itself (take it off the others), ALL US
 *  the storm's twelve, the way Y chose; OK 00 when the last steer was made
 *  (FF: ignored, e.g. the loop stopped and its voice taken). LAG must stay
 *  0000 and OVR 00.
 *
 *  Needs core rev 0.50+ and g2bloop.wav and g2bone.wav on the card
 *  (build-rom.ps1 writes them).
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "hx_audio.h"
#include "hx_internal.h"
#include "build_id.h"

#define K_B      0x8000
#define K_Y      0x4000
#define K_SELECT 0x2000
#define K_UP     0x0800
#define K_DOWN   0x0400
#define K_LEFT   0x0200
#define K_RIGHT  0x0100
#define K_A      0x0080
#define K_X      0x0040
#define K_L      0x0020
#define K_R      0x0010

#define H_LOOP   0
#define H_ARP    1
#define NSTORM   12

hx_sfx loop_snd, arp_snd;
u16 st, nw, held, voice, on, orbit, storm, way, vol, ratio, lag0, k, ok;
s16 pan, semi, opan, vib, vdir, odir;
u16 steer_us, fn_us, null_us, all_us;
u16 sv[NSTORM];                         /* the storm's voices */
s16 sp[NSTORM];                         /*   their pans */
u16 sr[NSTORM];                         /*   and pitch ratios */
hx_steer slist[NSTORM];                 /* the same as hx_steer_list's list */
u32 t1;

static void halt(void) {
    for (;;) hx_wait_vblank();
}

static void fail(const char *what, u16 code) {
    hx_text_print(1, 3, what);
    hx_text_print(1, 4, "STATUS");
    hx_text_hex8(8, 4, code);
    halt();
}

/* the storm's chord: semitones from the arpeggio's own pitch */
static s16 chord(u16 i) {
    switch (i) {
    case 0: return -12; case 1: return -8; case 2: return -5; case 3: return 0;
    case 4: return 4;   case 5: return 7;  case 6: return 12; case 7: return 16;
    case 8: return 19;  case 9: return 24; case 10: return -24; default: return -17;
    }
}

static void storm_on(void) {
    for (k = 0; k < NSTORM; k++) {
        HX_SFX_PLAY(H_ARP);
        sv[k] = hx_sfx_voice();
        sp[k] = (s16)((s16)k * 21 - 115);
        sr[k] = HX_SEMITONE(chord(k));
        slist[k].voice = (u8)sv[k];
        slist[k].handle = H_ARP;
        slist[k].vol = 80;
        slist[k].ratio = sr[k];
        slist[k].pan = (s8)sp[k];
    }
    storm = 1;
}

static void storm_off(void) {
    HX_SFX_STOP(H_ARP);
    storm = 0;
}

static void reset_all(void) {
    if (on) HX_SFX_STOP(H_LOOP);
    if (storm) storm_off();
    on = 0; orbit = 0; vol = 256; pan = 0; semi = 0; ratio = HX_PITCH_ONE;
    vib = 0; vdir = 64; odir = 3; opan = 0;
    voice = HX_NO_VOICE;
}

static void stats(void) {
    hx_text_print(9, 5, on ? "ON " : "OFF");
    if (voice == HX_NO_VOICE) hx_text_print(21, 5, "--"); else hx_text_hex8(21, 5, voice);
    hx_text_hex16(9, 6, vol);
    hx_text_hex8(21, 6, (u8)pan);
    hx_text_hex8(9, 7, (u8)semi);
    hx_text_hex16(21, 7, ratio);
    hx_text_print(9, 8, orbit ? "ON " : "OFF");
    hx_text_print(21, 8, storm ? "ON " : "OFF");
    hx_text_print(25, 8, way == 2 ? "FUNCS" : way == 1 ? "LIST " : "STEER");
    hx_text_hex16(9, 10, steer_us);
    hx_text_hex16(21, 10, fn_us);
    hx_text_hex16(9, 11, all_us);
    hx_text_hex16(21, 11, null_us);
    hx_text_hex16(9, 12, hx_lag_frames - lag0);
    hx_text_hex8(21, 12, hx_mixer_overruns());
    hx_text_hex16(9, 13, hx_voices_active());
    hx_text_hex8(21, 13, ok);
}

int main(void) {
    hx_text_init();
    if (hx_sig_ok) hx_text_shadow_on();
    hx_text_print(1, 1, "VC1 STEERING SOUNDS");
    hx_text_print(24, 1, HX_BUILD);
    hx_text_screen_on();
    if (!hx_sig_ok || hx_core_rev < 50) {
        hx_text_print(1, 3, "NEEDS CORE REV 0.50+   REV");
        hx_text_hex8(28, 3, hx_core_rev);
        halt();
    }
    hx_apu_init();
    st = hx_audio_init();
    if (st) fail("AUDIO INIT FAILED", st);
    st = hx_sfx_load("g2bloop.wav", &loop_snd);
    if (st) fail("LOOP LOAD FAILED", st);
    st = hx_sfx_load("g2bone.wav", &arp_snd);
    if (st) fail("ARPEG LOAD FAILED", st);
    hx_sfx_set_loop(H_LOOP, &loop_snd, 256, 0, 3333UL, 0UL, HX_SFX_FOREVER);
    hx_sfx_set_loop(H_ARP, &arp_snd, 80, 0, 0UL, 0UL, HX_SFX_FOREVER);
    lag0 = hx_lag_frames;

    hx_text_print(1, 5, "LOOP           VOICE");
    hx_text_print(1, 6, "VOL            PAN");
    hx_text_print(1, 7, "SEMI           RATIO");
    hx_text_print(1, 8, "ORBIT          STORM");
    hx_text_print(1, 10, "STEER US       FN US");
    hx_text_print(1, 11, "ALL US         NULL US");
    hx_text_print(1, 12, "LAG            OVR");
    hx_text_print(1, 13, "ACTIVE         OK");
    hx_text_print(1, 16, "A LOOP ON/OFF");
    hx_text_print(1, 17, "LEFT/RIGHT PAN  UP/DOWN VOL");
    hx_text_print(1, 18, "L/R A SEMITONE DOWN/UP");
    hx_text_print(1, 19, "X ORBIT  B STORM OF 12  Y ITS WAY");
    hx_text_print(1, 20, "SELECT RESET");
    hx_text_print(1, 22, "LAG 0000 AND OVR 00 ALWAYS");
    reset_all();

    for (;;) {
        hx_wait_vblank();
        hx_frame_begin();
        nw = hx_pad_new[0];
        held = hx_pad_held[0];

        if (nw & K_SELECT) { reset_all(); lag0 = hx_lag_frames; }
        if (nw & K_A) {
            if (on) { HX_SFX_STOP(H_LOOP); on = 0; }
            else { HX_SFX_PLAY(H_LOOP); voice = hx_sfx_voice(); on = (u16)(voice != HX_NO_VOICE); }
        }
        if (nw & K_X) orbit = (u16)!orbit;
        if (nw & K_B) { if (storm) storm_off(); else storm_on(); }
        if (nw & K_Y) way = (way == 2) ? 0 : (u16)(way + 1);
        if ((held & K_LEFT) && pan > -124) pan -= 4;
        if ((held & K_RIGHT) && pan < 123) pan += 4;
        if ((held & K_UP) && vol < 508) vol += 4;
        if ((held & K_DOWN) && vol > 3) vol -= 4;
        if ((nw & K_L) && semi > -24) semi--;
        if ((nw & K_R) && semi < 24) semi++;
        ratio = HX_SEMITONE(semi);

        if (orbit) {                    /* a sound circling, with vibrato */
            opan += odir;
            if (opan > 120 || opan < -120) odir = (s16)-odir;
            pan = opan;
            vib += vdir;
            if (vib > 512 || vib < -512) vdir = (s16)-vdir;
            /* up to about +-3%: 16-bit maths (a s32 multiply is a slow
             * library call in 816-tcc) */
            ratio = (u16)(ratio + (s16)(((s16)(ratio >> 8) * (s16)(vib >> 3)) >> 3));
        }

        t1 = hx_ticks();
        null_us = (u16)(hx_ticks() - t1);
        if (voice != HX_NO_VOICE) {     /* the loop's voice, every frame (after a stop: harmless) */
            t1 = hx_ticks();
            HX_STEER(voice, H_LOOP, vol, pan, ratio);
            steer_us = (u16)(hx_ticks() - t1);
            ok = hx_st.voice;
            if (on) {                   /* the function, for comparison */
                t1 = hx_ticks();
                hx_voice_mix(voice, vol, pan);
                fn_us = (u16)(hx_ticks() - t1);
            }
        }
        if (storm && way == 1) {        /* twelve more, every frame: one call */
            t1 = hx_ticks();
            hx_steer_list(slist, NSTORM);
            all_us = (u16)(hx_ticks() - t1);
        } else if (storm) {             /* or a loop */
            t1 = hx_ticks();
            for (k = 0; k < NSTORM; k++) {
                if (sv[k] == HX_NO_VOICE) continue;
                if (way == 2) {
                    hx_voice_mix(sv[k], 80, sp[k]);
                    hx_voice_bend(sv[k], arp_snd.step, sr[k]);
                } else HX_STEER(sv[k], H_ARP, 80, sp[k], sr[k]);
            }
            all_us = (u16)(hx_ticks() - t1);
        }
        stats();
    }
    return 0;
}
