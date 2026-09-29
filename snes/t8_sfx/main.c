/* ============================================================
 *  hx422_t8_sfx — T8 gate ROM: a one-shot plays on cue from a ROM loop.
 *
 *  The whole audio path in one test. The sample is opened with T3's file
 *  API and read SD -> PSRAM by the ARM inside a release. Then the 65816
 *  goes back to running from PSRAM and the core does the rest: the queue
 *  filler moves samples PSRAM -> block RAM in the windows the release
 *  stub and the vblank handler open, the mixer reads the queues at
 *  46.875 kHz, and the DAC stage sends the result out.
 *
 *  What makes it a gate rather than a demo is the underrun counter. It
 *  counts every sample the mixer asked for that the filler had not
 *  delivered, and the game loop here never releases the bus, so the only
 *  refill window is the vblank handler's. Zero underruns over minutes of
 *  playback is the result that matters; the sound is the confirmation.
 *
 *    A       play a one-shot
 *    B       play four at once, panned across
 *    Y       hold: play one every few frames, the stress case
 *    Left/Right   pan the next one-shot
 *    Up/Down      volume
 *    Start   stop everything and zero the counters
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "build_id.h"

#define PAD_B      0x8000
#define PAD_Y      0x4000
#define PAD_START  0x1000
#define PAD_UP     0x0800
#define PAD_DOWN   0x0400
#define PAD_LEFT   0x0200
#define PAD_RIGHT  0x0100
#define PAD_A      0x0080
#define PAD_L      0x0020
#define PAD_R      0x0010
#define PAD_SELECT 0x2000

#define REG_INIDISP (*(volatile u8 *)0x002100)

#define SND_ADDR   0x100000UL          /* where the sample lands in PSRAM */
#define SND_RATE   22050
#define VOICE_LO   2                   /* 0 and 1 are the stream lanes */
#define VOICE_HI   15
#define STREAM_RATE 44100              /* what channels 0 and 1 are sized for */

/* The auto-joypad result, read here in the main loop as well as by the
 * handler. If this moves when a button is pressed but hx_pad_held does
 * not, the pads are fine and the handler's copy is the problem. */
#define REG_JOY1    (*(volatile u16 *)0x004218)

u16 frame_count;

static void blanked_print(u16 x, u16 y, const char *t) {
    REG_INIDISP = 0x8F; tm_print(x, y, t); REG_INIDISP = 0x0F;
}
static void blanked_hex16(u16 x, u16 y, u16 v) {
    REG_INIDISP = 0x8F; tm_hex16(x, y, v); REG_INIDISP = 0x0F;
}
static void blanked_hex8(u16 x, u16 y, u16 v) {
    REG_INIDISP = 0x8F; tm_hex8(x, y, v); REG_INIDISP = 0x0F;
}

int main(void) {
    u16 st, pressed, held;
    u16 next_voice = VOICE_LO;
    u16 vol = 0xFF;
    u16 nsust = 0;                     /* sustained 22 kHz voices wanted */
    u16 cap = 0;                       /* voices allowed at once, 0 = all 16 */
    u16 sustain = 0, streams = 0, hold = 0;
    u16 fills_prev = 0, fills_rate = 0;
    u16 yld_prev = 0, yld_rate = 0;
    u16 playing, c, live;
    u16 raw, raw_prev = 0;
    u16 armw;
    u32 snd_samples, snd_bytes, addr;
    u32 t0, t1, t2, t3;

    tm_setup();
    tm_print(1, 1, "T8 BUILD");
    tm_print(10, 1, HX_BUILD);
    if (!hx_sig_ok || hx_core_rev < 12) {
        tm_print(1, 3, "NEEDS LEAN CORE 0 12 STOPPED");
        tm_print(1, 4, "CORE REV");
        tm_dec2(10, 4, hx_core_rev);
        tm_screen_on();
        for (;;) ;
    }
    tm_print(1, 3, "CORE REV");
    tm_dec2(10, 3, hx_core_rev);
    /* Write the ARMED bit and read it straight back. If it reads 0 the
     * core is refusing the write, which it does whenever it believes the
     * SNES clock is dead -- and that same branch swallows YIELD, so the
     * handler and the audio window die together. */
    HX_REG_ARMED = 1;
    armw = HX_REG_ARMED;

    hx_audio_reset();                  /* before anything can be heard */
    tm_print(1, 5, "WAKING THE APU");
    tm_screen_on();
    hx_apu_init();
    blanked_print(1, 5, "APU AWAKE     ");

    /* ---- the sample, through the file API (T3) ---- */
    blanked_print(1, 6, "LOADING T8SND BIN");
    /* One release, not three. OPEN, READ and CLOSE each wait for the ARM's
     * in-game loop to come round, so the round trip is paid per call; LOAD
     * does all three on the ARM's side of one release. The two timings are
     * shown side by side so the difference is visible rather than asserted. */
    addr = SND_ADDR;
    t0 = hx_ticks();
    st = hx_load("t8snd.bin", addr, 65536);
    t1 = hx_ticks();
    /* LOAD treats its length as exact, so asking for more than the file holds
     * comes back SHORT with the whole file moved -- which is what "load all of
     * it" looks like. Take the length from what the ARM reports it moved. */
    if (st && st != 0x20) {
        blanked_print(1, 7, "LOAD FAILED ST");
        blanked_hex16(16, 7, st);
        for (;;) ;
    }
    snd_bytes   = hx_file_done;
    snd_samples = snd_bytes >> 1;
    if (snd_samples == 0) {
        blanked_print(1, 7, "LOAD MOVED NOTHING");
        for (;;) ;
    }

    /* and the three-call path, for comparison, into the same place */
    t2 = hx_ticks();
    st = hx_open(0, "t8snd.bin", HX_READ);
    if (!st) st = hx_read(0, 0, addr, snd_bytes);
    if (!st) hx_close(0);
    t3 = hx_ticks();
    blanked_print(1, 6, "LOADED  1-OP");
    blanked_hex16(14, 6, (u16)((t1 - t0) >> 10));
    blanked_print(20, 6, "3-OP");
    blanked_hex16(25, 6, (u16)((t3 - t2) >> 10));

    hx_audio_reset();
    hx_mix_headroom(2);
    hx_mix_enable(1);

    blanked_print(1, 8,  "WANT");
    blanked_print(11, 8, "LIVE");
    blanked_print(21, 8, "STREAMS");
    blanked_print(1, 9,  "UNDERRUNS");
    blanked_print(1, 10, "FILLS/FR");
    blanked_print(1, 11, "WINDOW US");
    blanked_print(1, 12, "HOLD US");
    blanked_print(18, 12, "CAP");
    blanked_print(25, 12, "DROP");
    blanked_print(1, 13, "PLAYING");
    blanked_print(1, 14, "PAD");
    blanked_print(11, 14, "RAW");
    blanked_print(21, 14, "STEP");
    blanked_print(1, 15, "EDGES");
    blanked_print(11, 15, "DEADS");
    blanked_print(19, 15, "ARM");
    blanked_print(25, 15, "W");
    blanked_print(28, 15, "DEAD");
    blanked_print(1, 17, "UP DOWN  VOICES WANTED");
    blanked_print(1, 18, "Y SUSTAIN THEM   B 2X 44K");
    blanked_print(1, 19, "A ONE SHOT   L WIDEN WINDOW");
    blanked_print(1, 20, "R CAP  SELECT CAP TO WINDOW");
    blanked_print(1, 21, "START SILENCE AND ZERO");

    for (;;) {
        hx_wait_vblank();
        frame_count++;

        /* Read the pad here rather than trusting the handler's copy: on the
         * cart $4218 moves and hx_pad_held does not, so the fault is in the
         * handler's path and this ROM should not wait for it to be found.
         * Auto-joypad is long finished by the time the main loop runs. */
        raw      = REG_JOY1;
        pressed  = raw & ~raw_prev;
        raw_prev = raw;
        held     = hx_pad_held[0];      /* still shown, for the comparison */
        playing = HX_MIX_PLAYING;

        fills_rate = HX_MIX_ACCESSES - fills_prev;
        fills_prev = HX_MIX_ACCESSES;
        yld_rate   = HX_MIX_YIELD_US - yld_prev;
        yld_prev   = HX_MIX_YIELD_US;

        if ((pressed & PAD_UP)   && nsust < 14) nsust++;
        if ((pressed & PAD_DOWN) && nsust > 0)  nsust--;
        if (pressed & PAD_Y)     sustain ^= 1;
        if (pressed & PAD_B)     streams ^= 1;
        if (pressed & PAD_L) {
            hold = hold == 0 ? 250 : hold == 250 ? 500 : hold == 500 ? 1000 : 0;
            hx_audio_us = hold;
        }
        /* The cap is the point of the exercise: with more voices wanted than
         * the window carries, UNDERRUNS moves and every voice breaks up
         * together. Cap at what the window affords and the extra starts land
         * in DROP instead, leaving the ones that fit clean. */
        if (pressed & PAD_R) {
            cap = cap >= 16 ? 0 : cap + 1;
            hx_mix_max_voices(cap);
        }
        /* Same thing without counting: take the cap from the window the
         * handler actually measured last frame. */
        if (pressed & PAD_SELECT) cap = hx_mix_autocap(yld_rate);
        if (pressed & PAD_A) {
            hx_voice_play(next_voice, addr, snd_samples, SND_RATE, vol, 255, 255);
            if (++next_voice > VOICE_HI) next_voice = VOICE_LO;
        }
        if (pressed & PAD_START) {
            hx_audio_reset();
            hx_mix_headroom(2);
            hx_mix_enable(1);
            sustain = 0; streams = 0; nsust = 0; cap = 0;
            fills_prev = HX_MIX_ACCESSES;
        }

        /* Sustain: keep exactly the wanted number of voices alive, restarting
         * each one the moment the core releases it. That is a steady load, so
         * the count where UNDERRUNS starts moving is the honest capacity. */
        if (sustain) {
            for (c = 0; c < nsust; c++)
                if (!(playing & (1 << (c + VOICE_LO))))
                    hx_voice_play(c + VOICE_LO, addr, snd_samples, SND_RATE,
                                  vol, 255, 255);
        }
        /* The two lanes channels 0 and 1 are sized for: 44.1 kHz, which is
         * twice the fills per frame of a 22 kHz voice each. */
        if (streams) {
            if (!(playing & 1))
                hx_voice_play(0, addr, snd_samples, STREAM_RATE, vol, 255, 0);
            if (!(playing & 2))
                hx_voice_play(1, addr, snd_samples, STREAM_RATE, vol, 0, 255);
        }

        if ((frame_count & 15) == 0) {
            live = 0;
            for (c = 0; c < 16; c++) if (playing & (1 << c)) live++;
            blanked_hex8(6,  8,  nsust);
            blanked_hex8(16, 8,  live);
            blanked_print(29, 8, streams ? "ON " : "OFF");
            blanked_hex16(11, 9,  HX_MIX_UNDERRUNS);
            blanked_hex16(11, 10, fills_rate);
            blanked_hex16(11, 11, yld_rate);
            blanked_hex16(11, 12, hold);
            blanked_hex8(22,  12, cap);
            blanked_hex8(30,  12, (u8)hx_mix_drops());
            blanked_hex16(11, 13, playing);
            blanked_hex16(5,  14, held);
            blanked_hex16(15, 14, REG_JOY1);
            blanked_hex16(26, 14, HX_MIX_STEP);
            blanked_hex16(7,  15, HX_REG_CLKED);
            blanked_hex16(17, 15, HX_REG_DEADS);
            blanked_hex8(22,  15, HX_REG_ARMED);
            blanked_hex8(26,  15, armw);
            blanked_hex8(31,  15, HX_REG_BUSST);
        }
    }
    return 0;
}
