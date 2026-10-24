/* ============================================================
 *  hx422_ps1 -- PS1: sound effects from PSRAM (core rev 0.42;
 *  docs/sram-collision-sfx.md, step 3a).
 *
 *  Four PCM sounds are loaded into PSRAM, each with its head in the data
 *  region, and put in handles 0-3; a play is one store (HX_PSFX_PLAY), and
 *  hx_frame_begin's feeder tops the voices' rings up every frame. One of them is also loaded whole into the data region as an
 *  ordinary sound effect, so the two can be compared by ear.
 *
 *    A       sweep  (ps1sw16.wav, 16-bit 44.1 kHz, 1.5 s: 200 Hz -> 4 kHz)
 *    B       voice  (g4voice.wav, 16-bit 22 kHz, 4 s of "syllables")
 *    Y       ramp   (ps1ramp8.wav, 8-bit 22 kHz, 2 s: a rising tone)
 *    X       blip   (g2bpcm8.wav, 8-bit 11 kHz, short)
 *    L       the sweep again, RESIDENT (hx_sfx_play): must sound the same as A
 *    R       music on / off (g3song.wav on its stream lane)
 *    SELECT  storm: 12 PSRAM voices at once (4 sweeps, 4 voices, 4 ramps)
 *    START   a 16 KB copy queued into the data region, beside the feeding;
 *            and UNDER, LAG and the maxima back to 0
 *
 *  PLAY US is how long the last button's plays took (the storm's twelve,
 *  each with a volume and pan); DROPPED counts plays with no voice free (a
 *  second storm while the first plays).
 *
 *  Pass: everything sounds clean (no clicks, no repeats, no gaps), L and A
 *  sound the same, UNDER stays 00 (the guard never refused a fetch), OVR
 *  stays 00, and FEEDING clears as each sound finishes (the voice ends
 *  itself at its length). FEED US is how long hx_frame_begin took.
 *
 *  Needs core rev 0.42+, firmware with WAVINFO and LOAD2, and the files
 *  above on the card (build-rom.ps1 writes them).
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "hx_audio.h"
#include "build_id.h"

#define K_B      0x8000
#define K_Y      0x4000
#define K_SELECT 0x2000
#define K_START  0x1000
#define K_A      0x0080
#define K_X      0x0040
#define K_L      0x0020
#define K_R      0x0010

#define NSND     4
#define PS_BASE  0x500000UL             /* PSRAM: $50:0000 up */
#define COPY_LEN 16384

hx_psfx snd[NSND];
hx_psfx_info_t inf;
hx_sfx sweep_res;
u32 ps_at, copy_dst;
u16 st, k, held, nw, fb, music, dt, dt_max, fed, fed_max, feeding, play_us, lag0;
u32 t0, t1;

/* 816-tcc: a static table of pointers keeps only their low 16 bits, so
   names and slots come from switches (pointers made at run time) */
static const char *name_of(u16 i) {
    switch (i) {
    case 0: return "ps1sw16.wav";
    case 1: return "g4voice.wav";
    case 2: return "ps1ramp8.wav";
    default: return "g2bpcm8.wav";
    }
}
static const char *label_of(u16 i) {
    switch (i) {
    case 0: return "SWEEP";
    case 1: return "VOICE";
    case 2: return "RAMP ";
    default: return "BLIP ";
    }
}
static hx_psfx *snd_of(u16 i) {
    switch (i) {
    case 0: return &snd[0];
    case 1: return &snd[1];
    case 2: return &snd[2];
    default: return &snd[3];
    }
}

static void halt(void) {
    for (;;) hx_wait_vblank();
}

static void fail(const char *what, u16 code) {
    tm_print(1, 3, what);
    tm_print(1, 4, "STATUS");
    tm_hex8(8, 4, code);
    halt();
}

static void load_all(void) {
    u32 len;
    ps_at = PS_BASE;
    for (k = 0; k < NSND; k++) {
        st = hx_psfx_info(name_of(k), &inf);
        if (st) fail("INFO FAILED", st);
        len = (inf.len + 1UL) & 0xFFFFFFFEUL;
        st = hx_psfx_load(name_of(k), ps_at, hx_data_alloc(inf.head_len), snd_of(k));
        if (st) fail("PSFX LOAD FAILED", st);
        ps_at += len;
        tm_print(1, 9 + k, label_of(k));
        tm_hex16(7, 9 + k, (u16)(snd[k].bytes >> 16));
        tm_hex16(11, 9 + k, (u16)snd[k].bytes);
        tm_hex16(17, 9 + k, snd[k].head_bytes);
        tm_print(23, 9 + k, snd[k].resident ? "RESIDENT" : "FED     ");
        hx_psfx_set(k, snd_of(k), 256, 0);              /* handle k */
    }
    st = hx_sfx_load("ps1sw16.wav", &sweep_res);        /* the same sweep, whole */
    if (st) fail("RESIDENT LOAD FAILED", st);
    copy_dst = hx_data_alloc(COPY_LEN);
}

/* the storm's twelve, written out with constants, as game code would play
   them: a loop over tables cost more than the plays (816-tcc reads a table
   through a built pointer, and sign-extends with an 8-step loop), so PLAY US
   measured the loop. Each line is four stores to hx_tg. */
static void storm(void) {
    hx_psfx_play_at(0, 140, -115);
    hx_psfx_play_at(1, 140, -94);
    hx_psfx_play_at(2, 140, -73);
    hx_psfx_play_at(0, 140, -52);
    hx_psfx_play_at(1, 140, -31);
    hx_psfx_play_at(2, 140, -10);
    hx_psfx_play_at(0, 140, 11);
    hx_psfx_play_at(1, 140, 32);
    hx_psfx_play_at(2, 140, 53);
    hx_psfx_play_at(0, 140, 74);
    hx_psfx_play_at(1, 140, 95);
    hx_psfx_play_at(2, 140, 116);
}

static void stats(void) {
    tm_hex16(9, 3, dt);    tm_hex16(14, 3, dt_max);
    tm_hex16(9, 4, fed);   tm_hex16(14, 4, fed_max);
    tm_hex8(7, 5, hx_psfx_underruns());
    tm_hex8(15, 5, hx_mixer_overruns());
    tm_hex16(23, 5, hx_lag_frames - lag0);
    tm_hex16(9, 7, play_us);
    tm_hex8(23, 7, hx_psfx_dropped());
    tm_hex16(8, 6, hx_voices_active());
    tm_print(23, 6, hx_feeding() ? "YES" : "NO ");
    tm_print(7, 14, music ? "ON " : "OFF");
    tm_dec2(23, 14, hx_data_pending());
    if (fb & HX_FB_STUCK) tm_print(1, 15, "MOVER STUCK");
    if (hx_feed_stuck) tm_print(1, 16, "FEED PASS STUCK");
}

int main(void) {
    tm_setup();
    if (hx_sig_ok) tm_shadow_on();
    tm_print(1, 1, "PS1 PSRAM SFX");
    tm_print(22, 1, HX_BUILD);
    tm_screen_on();
    if (!hx_sig_ok || hx_core_rev < 42) {
        tm_print(1, 3, "NEEDS CORE REV 0.42+   REV");
        tm_hex8(28, 3, hx_core_rev);
        halt();
    }
    hx_apu_init();                              /* unmutes the console's audio */
    st = hx_audio_init();
    if (st) fail("AUDIO INIT FAILED", st);
    tm_print(1, 8, "SOUND  BYTES      HEAD");
    load_all();
    st = hx_music_load("g3song.wav", 88200UL);
    if (st) fail("MUSIC LOAD FAILED", st);
    hx_psfx_underruns_clear();
    lag0 = hx_lag_frames;                       /* the loads above were long releases */

    tm_print(1, 3, "FEED US      MAX");
    tm_print(1, 4, "FED B        MAX");
    tm_print(1, 5, "UNDER    OVR     LAG");
    tm_print(1, 6, "ACTIVE         FEEDING");
    tm_print(1, 7, "PLAY US        DROPPED");
    tm_print(1, 14, "MUSIC        COPIES");
    tm_print(1, 19, "A SWEEP  B VOICE  Y RAMP  X BLIP");
    tm_print(1, 20, "L SWEEP RESIDENT  R MUSIC");
    tm_print(1, 21, "SELECT STORM OF 12");
    tm_print(1, 22, "START 16K COPY, ZERO THE COUNTS");
    tm_print(1, 24, "UNDER AND OVR MUST STAY 00");

    for (;;) {
        hx_wait_vblank();
        t0 = hx_ticks();
        fb = hx_frame_begin();
        dt = (u16)(hx_ticks() - t0);
        fed = hx_feed_bytes();
        if (dt > dt_max) dt_max = dt;
        if (fed > fed_max) fed_max = fed;

        held = hx_pad_held[0];
        nw = hx_pad_new[0];
        t1 = hx_ticks();
        if (nw & K_A) HX_PSFX_PLAY(0);
        if (nw & K_B) HX_PSFX_PLAY(1);
        if (nw & K_Y) HX_PSFX_PLAY(2);
        if (nw & K_X) HX_PSFX_PLAY(3);
        if (nw & K_L) hx_sfx_play(&sweep_res, 256, 0);
        if (nw & K_R) {
            if (music) { hx_music_stop(); music = 0; }
            else if (!hx_music_play()) music = 1;
        }
        if (nw & K_SELECT) storm();
        if (nw & (K_A | K_B | K_X | K_Y | K_L | K_SELECT)) play_us = (u16)(hx_ticks() - t1);
        if (nw & K_START) {
            hx_data_copy(PS_BASE, copy_dst, COPY_LEN);
            dt_max = 0;
            fed_max = 0;
            hx_psfx_underruns_clear();
            hx_psfx_dropped_clear();
            lag0 = hx_lag_frames;
        }
        stats();
    }
    return 0;
}
