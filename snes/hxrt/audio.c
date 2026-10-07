/* ============================================================
 *  audio.c — the mixer's control path (T8).
 *
 *  All of these are writes to fabric registers, so they work at any
 *  time: during a release, inside the vblank callback, anywhere. None
 *  of them blocks and none needs a release of its own.
 *
 *  The registers address one channel at a time through the channel
 *  select at $3C41, which means these calls are NOT re-entrant. Call
 *  them from the main loop or from the vblank callback, not from both
 *  at once: a callback landing in the middle of a hx_voice_play would
 *  write its own fields into the wrong channel.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"

#define A_SRC_L   (*(volatile u8 *)0x003C30)
#define A_SRC_M   (*(volatile u8 *)0x003C31)
#define A_SRC_H   (*(volatile u8 *)0x003C32)
#define A_LEN_L   (*(volatile u8 *)0x003C33)
#define A_LEN_M   (*(volatile u8 *)0x003C34)
#define A_LEN_H   (*(volatile u8 *)0x003C35)
#define A_STEP0   (*(volatile u8 *)0x003C36)
#define A_STEP1   (*(volatile u8 *)0x003C37)
#define A_STEP2   (*(volatile u8 *)0x003C38)
#define A_STEP3   (*(volatile u8 *)0x003C39)
#define A_STEPI   (*(volatile u8 *)0x003C3A)
#define A_VOL     (*(volatile u8 *)0x003C3B)
#define A_PANL    (*(volatile u8 *)0x003C3C)
#define A_PANR    (*(volatile u8 *)0x003C3D)
#define A_FLAGS   (*(volatile u8 *)0x003C3E)
#define A_TRIG    (*(volatile u8 *)0x003C3F)
#define A_CTRL    (*(volatile u8 *)0x003C40)
#define A_CHSEL   (*(volatile u8 *)0x003C41)
#define A_HEADRM  (*(volatile u8 *)0x003C42)
#define A_RESET   (*(volatile u8 *)0x003C43)

/* Start from silence, deterministically: every channel inactive, every
 * voice released, the mixer off the DAC, the counters zeroed. Call this
 * before setting any voice up. The core also silences itself when it sees
 * a console reset, but that detection depends on how the console behaves,
 * and this does not. */
void hx_audio_reset(void) {
    A_RESET = 1;
    /* it is held a few core cycles; a couple of register writes is longer */
    (void)A_RESET;
    (void)A_RESET;
}

void hx_mix_enable(u16 on) {
    A_CTRL = (u8)(on ? 1 : 0);
}

void hx_mix_headroom(u16 shift) {
    A_HEADRM = (u8)shift;
}

/* The step is the source rate over the mixer's frame rate, in 16.16.
 * 65536/46875 is 1.3981013, and this builds it out of shifts alone:
 *
 *   1 + 2^-2 + 2^-3 + 2^-6 + 2^-8 + 2^-9 + 2^-10 = 1.39746
 *
 * which is 0.05% low -- under a cent of pitch, and inaudible. Shifts
 * rather than the obvious multiply because everything here stays in 16
 * bits then: no 32-bit multiply, so no dependence on what the compiler
 * emits for one, and no library call in a path a voice start waits on.
 * The mixer wants 32.32, so this 16.16 value lands in the top half of
 * the fraction with the integer part in its own register. */
static u16 step_for(u16 rate_hz) {
    return rate_hz
         + (rate_hz >> 2) + (rate_hz >> 3) + (rate_hz >> 6)
         + (rate_hz >> 8) + (rate_hz >> 9) + (rate_hz >> 10);
}

void hx_voice_play(u16 ch, u32 addr, u32 samples, u16 rate_hz,
                   u16 vol, u16 pan_l, u16 pan_r) {
    u16 step = step_for(rate_hz);

    A_CHSEL = (u8)ch;
    A_TRIG  = 0;                         /* stop first: a retrigger rewinds */

    A_SRC_L = (u8)addr;
    A_SRC_M = (u8)(addr >> 8);
    A_SRC_H = (u8)(addr >> 16);
    A_LEN_L = (u8)samples;
    A_LEN_M = (u8)(samples >> 8);
    A_LEN_H = (u8)(samples >> 16);

    A_STEP0 = 0;
    A_STEP1 = 0;
    A_STEP2 = (u8)step;
    A_STEP3 = (u8)(step >> 8);
    A_STEPI = 0;                         /* rates above the frame rate: T9 */

    A_VOL   = (u8)vol;
    A_PANL  = (u8)pan_l;
    A_PANR  = (u8)pan_r;
    A_FLAGS = 0;                         /* linear, not muted */
    A_TRIG  = 1;
}

void hx_voice_stop(u16 ch) {
    A_CHSEL = (u8)ch;
    A_TRIG  = 0;
}

void hx_voice_mix(u16 ch, u16 vol, u16 pan_l, u16 pan_r) {
    A_CHSEL = (u8)ch;
    A_VOL   = (u8)vol;
    A_PANL  = (u8)pan_l;
    A_PANR  = (u8)pan_r;
}

u16 hx_voice_playing(u16 ch) {
    A_CHSEL = (u8)ch;
    return (u16)(A_TRIG & 1);
}

void hx_mix_max_voices(u16 n) {
    HX_MIX_MAXCH = (u8)n;
}

u16 hx_mix_drops(void) {
    return HX_MIX_DROPS;
}

u16 hx_mix_autocap(u16 window_us) {
    u16 n = 0;
    u16 left = window_us;

    /*  58 us per 22,050 Hz voice, measured on the cart at 15.2 clocks a fill.
     *  Sixteen subtractions is cheaper here than a divide the 65816 lacks.  */
    while (n < 16 && left >= 58) { left -= 58; n++; }
    if (n == 0) n = 1;

    hx_mix_max_voices(n);
    return n;
}

/* ============================================================
 *  Streamed voices (T9): a head then a ring.
 *
 *  A streamed voice is a chain. Segment 0 is a head the game loaded
 *  into PSRAM itself, as an ordinary file read; segment 1 is a ring the
 *  ARM keeps filling from SD. The head buys the time the ARM needs to
 *  open the file and deliver its first chunk, and the core makes the
 *  handover with no software in the loop, so the seam never waits on a
 *  card.
 *
 *  Two things the caller has to respect, both of them enforced by the
 *  hardware rather than by this code:
 *
 *  - A RING'S LENGTH MUST BE A POWER OF TWO in samples. The wrap is a
 *    mask, which is what lets the core count absolute samples through
 *    the ring and so compare them against how far the ARM has written.
 *    A ring of any other size reads back at the wrong offsets, quietly.
 *  - THE GUARD ONLY EXISTS FOR CHANNELS 0-3. Those are the stream lanes
 *    in the channel plan; a one-shot plays from a span the game already
 *    holds whole and cannot underrun this way.
 * ============================================================ */

void hx_stream_setup(u16 ch, u32 head, u32 head_len,
                     u32 ring, u32 ring_len, u16 rate_hz,
                     u16 vol, u16 pan_l, u16 pan_r) {
    u16 step = step_for(rate_hz);

    /*  Segment 1 first. The write that commits segment 0 is the same
     *  write that starts the voice, so anything the voice will need
     *  afterwards has to be in place before it.  */
    A_CHSEL = (u8)(ch | 0x10);           /* segment 1 */
    A_SRC_L = (u8)ring;
    A_SRC_M = (u8)(ring >> 8);
    A_SRC_H = (u8)(ring >> 16);
    A_LEN_L = (u8)ring_len;
    A_LEN_M = (u8)(ring_len >> 8);
    A_LEN_H = (u8)(ring_len >> 16);
    A_FLAGS = 0x10;                      /* a ring: wraps, never ends */
    A_TRIG  = 0x02;                      /* commit only, do not start */

    A_CHSEL = (u8)ch;                    /* segment 0, the head */
    A_SRC_L = (u8)head;
    A_SRC_M = (u8)(head >> 8);
    A_SRC_H = (u8)(head >> 16);
    A_LEN_L = (u8)head_len;
    A_LEN_M = (u8)(head_len >> 8);
    A_LEN_H = (u8)(head_len >> 16);
    A_STEP0 = 0;
    A_STEP1 = 0;
    A_STEP2 = (u8)step;
    A_STEP3 = (u8)(step >> 8);
    A_STEPI = 0;
    A_VOL   = (u8)vol;
    A_PANL  = (u8)pan_l;
    A_PANR  = (u8)pan_r;
    A_FLAGS = 0x20;                      /* MORE: the ring follows */
    A_TRIG  = 1;
}

/*  How many samples the writer has put into this channel's ring, counted
 *  from the start of the stream and only ever going up. The core will not
 *  read past it, so a writer that stalls produces silence instead of the
 *  last few seconds of the same track played again -- which sounds like a
 *  stutter rather than like a fault, and is most of why this exists.  */
void hx_stream_guard(u16 ch, u32 written) {
    A_CHSEL       = (u8)ch;
    HX_MIX_GUARD_L = (u8)written;
    HX_MIX_GUARD_M = (u8)(written >> 8);
    HX_MIX_GUARD_H = (u8)(written >> 16);   /* commits */
}

void hx_stream_stop(u16 ch) {
    A_CHSEL = (u8)ch;
    A_TRIG  = 0;
}

/*  Music that lives wholly in PSRAM: an intro played once, then a body that
 *  repeats for ever. The core rewinds the body sample-exactly at its end, so
 *  both joins -- intro into body, and body back to its own start -- are
 *  seamless without the 65816 or the ARM being involved at all.
 *
 *  body_len is in samples and may be ANY length. That is the difference
 *  between this and a streamed ring: a ring wraps by mask and so must be a
 *  power of two, which is what lets the core count absolute samples for the
 *  underrun guard. A resident body has nobody filling it and needs no guard,
 *  so it wraps by comparison instead and a musical loop can be whatever
 *  length the composer wrote.
 *
 *  Pass intro_len 0 for a body with no intro.  */
void hx_music_loop(u16 ch, u32 intro, u32 intro_len,
                   u32 body, u32 body_len, u16 rate_hz,
                   u16 vol, u16 pan_l, u16 pan_r) {
    u16 step = step_for(rate_hz);

    if (intro_len == 0) {
        /*  No intro: the body alone, as segment 0.  */
        A_CHSEL = (u8)ch;
        A_SRC_L = (u8)body;  A_SRC_M = (u8)(body >> 8);  A_SRC_H = (u8)(body >> 16);
        A_LEN_L = (u8)body_len;
        A_LEN_M = (u8)(body_len >> 8);
        A_LEN_H = (u8)(body_len >> 16);
        A_STEP0 = 0; A_STEP1 = 0;
        A_STEP2 = (u8)step; A_STEP3 = (u8)(step >> 8);
        A_STEPI = 0;
        A_VOL = (u8)vol; A_PANL = (u8)pan_l; A_PANR = (u8)pan_r;
        A_FLAGS = 0x40;                  /* LOOP */
        A_TRIG  = 1;
        return;
    }

    /*  Segment 1 first: the trigger that commits segment 0 also starts the
     *  voice, so the body has to be in place before the intro begins.  */
    A_CHSEL = (u8)(ch | 0x10);
    A_SRC_L = (u8)body;  A_SRC_M = (u8)(body >> 8);  A_SRC_H = (u8)(body >> 16);
    A_LEN_L = (u8)body_len;
    A_LEN_M = (u8)(body_len >> 8);
    A_LEN_H = (u8)(body_len >> 16);
    A_FLAGS = 0x40;                      /* LOOP: repeats, any length */
    A_TRIG  = 0x02;                      /* commit only */

    A_CHSEL = (u8)ch;
    A_SRC_L = (u8)intro; A_SRC_M = (u8)(intro >> 8); A_SRC_H = (u8)(intro >> 16);
    A_LEN_L = (u8)intro_len;
    A_LEN_M = (u8)(intro_len >> 8);
    A_LEN_H = (u8)(intro_len >> 16);
    A_STEP0 = 0; A_STEP1 = 0;
    A_STEP2 = (u8)step; A_STEP3 = (u8)(step >> 8);
    A_STEPI = 0;
    A_VOL = (u8)vol; A_PANL = (u8)pan_l; A_PANR = (u8)pan_r;
    A_FLAGS = 0x20;                      /* MORE: the body follows */
    A_TRIG  = 1;
}

/*  A streamed voice with no head: segment 0 IS the ring.
 *
 *  For when the ring is already being filled. Start a voice on an EMPTY
 *  ring and it deadlocks: the deferred start waits for four queued
 *  samples, and the guard -- zero until the writer publishes -- will not
 *  let the filler fetch any. So fill first, then call this.
 *
 *  ring_samples must be a power of two, and the guard only applies to
 *  channels 0-3.  */
/*  A voice fed from an FPGA stream LANE, which is where a streamed voice
 *  lives after the T9 rework. No PSRAM and no guard: the ARM writes the
 *  lane over SPI and the filler is bounded by the lane's own write pointer,
 *  counted in hardware. Nothing is relayed through here at all, which is
 *  what the $2BA0 mailbox and hx_stream_pump used to do.
 *
 *  `lane` goes in SRC, because a lane has no address -- it IS the address.
 *  The length is the lane's 1,024 samples, which is also the ring mask, and
 *  RING is set because a lane wraps.
 *
 *  Starting one on an EMPTY lane is safe, unlike the old ring: an unwritten
 *  lane reads as empty rather than as willing, so it plays silence until
 *  the ARM has put something there. The old unarmed guard read as "no
 *  limit" and would have played whatever the RAM held.  */
void hx_stream_lane(u16 ch, u16 lane, u16 rate_hz,
                    u16 vol, u16 pan_l, u16 pan_r) {
    u16 step = step_for(rate_hz);

    A_CHSEL = (u8)ch;                    /* segment 0 */
    A_SRC_L = (u8)lane;
    A_SRC_M = 0;
    A_SRC_H = 0;
    A_LEN_L = 0x00;                      /* 1,024 samples: the whole lane */
    A_LEN_M = 0x04;
    A_LEN_H = 0;
    A_STEP0 = 0;
    A_STEP1 = 0;
    A_STEP2 = (u8)step;
    A_STEP3 = (u8)(step >> 8);
    A_STEPI = 0;
    A_VOL   = (u8)vol;
    A_PANL  = (u8)pan_l;
    A_PANR  = (u8)pan_r;
    A_FLAGS = 0x90;                      /* BRAM | RING */
    A_TRIG  = 1;
}

/*  A primed head in PSRAM handing over to a lane: the shape a streamed
 *  voice really wants, because the head covers the ARM's cold start -- a
 *  file open, a seek and a first read, measured at 11.8 ms, which is about
 *  1 KB of head at 44.1 kHz.
 *
 *  Segment 1 is committed first because the trigger that commits segment 0
 *  also starts playback. The source is chosen PER SEGMENT, so the filler
 *  crosses from PSRAM into block RAM on the chain logic it already has and
 *  there is no seam to get wrong.  */
void hx_stream_lane_head(u16 ch, u32 head, u32 head_len, u16 lane,
                         u16 rate_hz, u16 vol, u16 pan_l, u16 pan_r) {
    u16 step = step_for(rate_hz);

    A_CHSEL = (u8)(ch | 0x10);           /* segment 1: the lane */
    A_SRC_L = (u8)lane;
    A_SRC_M = 0;
    A_SRC_H = 0;
    A_LEN_L = 0x00;
    A_LEN_M = 0x04;                      /* 1,024 */
    A_LEN_H = 0;
    A_FLAGS = 0x90;                      /* BRAM | RING, and no MORE */
    A_TRIG  = 0x02;                      /* commit only, do not start */

    A_CHSEL = (u8)ch;                    /* segment 0: the head */
    A_SRC_L = (u8)head;
    A_SRC_M = (u8)(head >> 8);
    A_SRC_H = (u8)(head >> 16);
    A_LEN_L = (u8)head_len;
    A_LEN_M = (u8)(head_len >> 8);
    A_LEN_H = (u8)(head_len >> 16);
    A_STEP0 = 0;
    A_STEP1 = 0;
    A_STEP2 = (u8)step;
    A_STEP3 = (u8)(step >> 8);
    A_STEPI = 0;
    A_VOL   = (u8)vol;
    A_PANL  = (u8)pan_l;
    A_PANR  = (u8)pan_r;
    A_FLAGS = 0x20;                      /* MORE: the lane follows */
    A_TRIG  = 1;
}

void hx_stream_ring_only(u16 ch, u32 ring, u32 ring_samples, u16 rate_hz,
                         u16 vol, u16 pan_l, u16 pan_r) {
    u16 step = step_for(rate_hz);

    A_CHSEL = (u8)ch;                    /* segment 0 */
    A_SRC_L = (u8)ring;
    A_SRC_M = (u8)(ring >> 8);
    A_SRC_H = (u8)(ring >> 16);
    A_LEN_L = (u8)ring_samples;
    A_LEN_M = (u8)(ring_samples >> 8);
    A_LEN_H = (u8)(ring_samples >> 16);
    A_STEP0 = 0;
    A_STEP1 = 0;
    A_STEP2 = (u8)step;
    A_STEP3 = (u8)(step >> 8);
    A_STEPI = 0;
    A_VOL   = (u8)vol;
    A_PANL  = (u8)pan_l;
    A_PANR  = (u8)pan_r;
    A_FLAGS = 0x10;                      /* RING: wraps by mask, guarded */
    A_TRIG  = 1;
}
