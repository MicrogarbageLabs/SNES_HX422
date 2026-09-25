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

#define REG_INIDISP (*(volatile u8 *)0x002100)

#define SND_ADDR   0x100000UL          /* where the sample lands in PSRAM */
#define SND_RATE   22050
#define VOICE_LO   2                   /* 0 and 1 are the stream lanes */
#define VOICE_HI   9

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
    u16 vol = 0xFF, pan = 0;           /* pan: 0 centre, 1 left, 2 right */
    u16 played = 0, auto_gap = 0;
    u16 fills_prev = 0, fills_rate = 0, hold = 0;
    u16 yld_prev = 0, yld_rate = 0;
    u32 snd_samples, snd_bytes;
    u32 addr;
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
    tm_print(1, 5, "WAKING THE APU");
    tm_screen_on();
    hx_apu_init();                     /* else the console mutes the cart */
    blanked_print(1, 5, "APU AWAKE     ");

    /* ---- the sample, through the file API (T3) ---- */
    blanked_print(1, 6, "LOADING T8SND BIN");
    t0 = hx_ticks();
    st = hx_open(0, "t8snd.bin", HX_READ);
    t1 = hx_ticks();
    if (st) {
        blanked_print(1, 7, "OPEN FAILED ST");
        blanked_hex16(16, 7, st);
        for (;;) ;
    }
    snd_bytes   = hx_size();
    snd_samples = snd_bytes >> 1;      /* 16-bit mono */
    addr = SND_ADDR;
    st = hx_read(0, 0, addr, snd_bytes);
    t2 = hx_ticks();
    if (st) {
        blanked_print(1, 7, "READ FAILED ST");
        blanked_hex16(16, 7, st);
        for (;;) ;
    }
    hx_close(0);
    t3 = hx_ticks();
    blanked_print(1, 6, "SAMPLE LOADED    ");
    /* Each file op is one release, so one ARM round trip. Shown in units
     * of 1,024 us -- near enough milliseconds, and no division. */
    blanked_print(17, 6, "OPN RD CLS");
    blanked_hex8(17, 7, (u16)((t1 - t0) >> 10));
    blanked_hex8(21, 7, (u16)((t2 - t1) >> 10));
    blanked_hex8(25, 7, (u16)((t3 - t2) >> 10));
    blanked_print(1, 7, "SAMPLES");
    blanked_hex16(10, 7, (u16)snd_samples);

    /* The sample peaks at about a third of full scale, so halving the sum
     * leaves five voices' worth of room before the mixer starts clipping,
     * and one voice still plays loud enough to judge by ear. */
    /* The core silences itself on a console reset (rev 0.12), but a ROM
     * that starts any other way -- loaded over the top of a running one --
     * would inherit whatever was still playing. */
    {   u16 c;
        for (c = 0; c < 16; c++) hx_voice_stop(c);
    }
    hx_mix_headroom(1);
    hx_mix_enable(1);

    blanked_print(1, 9,  "PLAYED");
    blanked_print(1, 10, "UNDERRUNS");
    blanked_print(1, 11, "FILLS");
    blanked_print(1, 12, "PLAYING");
    blanked_print(1, 13, "FRAMES");
    blanked_print(17, 11, "RENDERS");
    blanked_print(17, 12, "OUT L");
    blanked_print(1, 14, "WINDOW US");
    blanked_print(17, 13, "FILLS/FR");
    blanked_print(17, 14, "HOLD US");
    blanked_print(1, 15, "A ONE SHOT   B FOUR AT ONCE");
    blanked_print(1, 16, "Y HOLD FOR THE STRESS TEST");
    blanked_print(1, 17, "LEFT RIGHT PAN   UP DOWN VOL");
    blanked_print(1, 18, "START STOP AND ZERO   L WIDEN");
    blanked_print(1, 20, "REQ      POS      DRN");
    blanked_print(1, 21, "FST      YLD/FR         STEP");

    for (;;) {
        hx_wait_vblank();
        frame_count++;

        pressed = hx_pad_new[0];
        held    = hx_pad_held[0];

        /* fills since the last frame: one voice at 22,050 Hz needs 368 */
        fills_rate = HX_MIX_ACCESSES - fills_prev;
        fills_prev = HX_MIX_ACCESSES;
        yld_rate   = HX_MIX_YIELD_US - yld_prev;
        yld_prev   = HX_MIX_YIELD_US;

        /* L steps the window the handler holds open: 0, 250, 500, 1000 us */
        if (pressed & PAD_L) {
            hold = hold == 0 ? 250 : hold == 250 ? 500 : hold == 500 ? 1000 : 0;
            hx_audio_us = hold;
        }

        if (pressed & PAD_A) {
            hx_voice_play(next_voice, addr, snd_samples, SND_RATE, vol,
                          pan == 2 ? 0 : 255, pan == 1 ? 0 : 255);
            if (++next_voice > VOICE_HI) next_voice = VOICE_LO;
            played++;
        }
        if (pressed & PAD_B) {
            /* four at once, spread across the stereo field */
            hx_voice_play(2, addr, snd_samples, SND_RATE, vol, 255,  40);
            hx_voice_play(3, addr, snd_samples, SND_RATE, vol, 190, 120);
            hx_voice_play(4, addr, snd_samples, SND_RATE, vol, 120, 190);
            hx_voice_play(5, addr, snd_samples, SND_RATE, vol,  40, 255);
            played += 4;
        }
        if ((held & PAD_Y) && ++auto_gap >= 6) {
            auto_gap = 0;
            hx_voice_play(next_voice, addr, snd_samples, SND_RATE, vol, 255, 255);
            if (++next_voice > VOICE_HI) next_voice = VOICE_LO;
            played++;
        }
        if (pressed & PAD_LEFT)  pan = 1;
        if (pressed & PAD_RIGHT) pan = 2;
        if ((pressed & PAD_UP) && vol < 0xF0)   vol += 0x10;
        if ((pressed & PAD_DOWN) && vol > 0x10) vol -= 0x10;
        if (pressed & PAD_START) {
            u16 c;
            for (c = VOICE_LO; c <= VOICE_HI; c++) hx_voice_stop(c);
            hx_mix_enable(0);
            hx_mix_enable(1);          /* the counters are free running */
            played = 0;
        }

        if ((frame_count & 7) == 0) {
            blanked_hex16(11, 9,  played);
            blanked_hex16(11, 10, HX_MIX_UNDERRUNS);
            blanked_hex16(11, 11, HX_MIX_ACCESSES);
            blanked_hex16(11, 12, HX_MIX_PLAYING);
            blanked_hex16(11, 13, frame_count);
            blanked_hex16(25, 11, HX_MIX_RENDERS);
            blanked_hex16(25, 12, HX_MIX_OUT_L);
            blanked_hex16(11, 14, hx_yield_us);
            blanked_hex16(26, 13, fills_rate);
            blanked_hex16(26, 14, hold);
            blanked_hex16(5,  20, HX_MIX_REQS);
            blanked_hex16(14, 20, HX_MIX_POS);
            blanked_hex16(23, 20, HX_MIX_DRAIN);
            blanked_hex8(5,   21, HX_MIX_FSTATE);
            blanked_hex16(14, 21, yld_rate);
            /* what the core holds for the last channel touched: a slow tone
             * would show up here as a step well under 786B */
            blanked_hex16(26, 21, HX_MIX_STEP);
        }
    }
    return 0;
}
