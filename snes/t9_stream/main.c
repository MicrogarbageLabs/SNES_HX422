/* ============================================================
 *  hx422_t9_stream — T9 gate ROM.
 *
 *  Four things have been built for T9 and none of them has run on
 *  hardware. This ROM runs all four and puts a number or a verdict on the
 *  screen for each, because every one of them fails quietly otherwise.
 *
 *  1. THROUGHPUT, and it is the one that matters. Streaming refills PSRAM
 *     through the SRAM bounce path, because the bus-seizing SD DMA kills
 *     the 65816 while it executes from PSRAM (T6). Nobody has ever
 *     measured what that path delivers. In-game stereo music needs about
 *     265 KB/s. If the answer is lower, the streaming design does not
 *     work as drawn and the fallback is the reworked FPGA SD engine, which
 *     is a much bigger piece of work -- so this number decides whether
 *     anything else about T9 is worth building on.
 *
 *  2. THE ARENA. Pure u32 arithmetic, which 816-tcc implements as long
 *     long, on a compiler that has already silently miscompiled once in
 *     this project (a static pointer losing its bank). It compiles; that
 *     is not evidence. A wrong subtraction here corrupts an asset three
 *     scenes later with nothing to point at.
 *
 *  3. THE JOB QUEUE. The walker runs copies out of scratch with the 65816
 *     out of the loop. Verified by checksum, because a walker that runs
 *     one entry and stops looks exactly like one that works until the
 *     second entry matters.
 *
 *  4. THE UPPER STAGING BANK. 16 KB of staging across two banks; a DMA
 *     cannot cross a bank boundary, so the upper half is a separate path
 *     that has never been exercised.
 *
 *    A       start the stream and measure it
 *    B       stop the stream
 *    X       re-run the three offline checks
 *    Start   zero the counters
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "build_id.h"

#define PAD_B      0x8000
#define PAD_Y      0x4000
#define PAD_START  0x1000
#define PAD_A      0x0080
#define PAD_X      0x0040
#define PAD_L      0x0020
#define PAD_SELECT 0x2000

#define REG_INIDISP (*(volatile u8 *)0x002100)
#define REG_JOY1    (*(volatile u16 *)0x004218)

/*  The two stream lanes are budgeted at 44,100 Hz EACH, whatever is
 *  actually played on them. Guaranteeing the worst case is the point: a
 *  game that can rely on two full-rate lanes can put anything on them, and
 *  the queue depth on channels 0 and 1 -- 1024 samples against 512
 *  elsewhere -- was sized for exactly this.
 *
 *      2 lanes x 44,100 samples/s x 2 bytes = 176.4 KB/s
 *
 *  So that is the number to beat, and this measures the real worst case
 *  rather than a convenient one: two lanes at full rate out of a
 *  block-interleaved file, which is what shipping stereo music will be.
 *
 *  Rings are a power of two in SAMPLES. 65,536 is 1.49 s at 44,100 Hz and
 *  128 KB each, so two of them plus heads fit the arena with room over,
 *  and the ring is deep enough that its size does not colour the result.
 */
#define ARENA_BASE  0x200000UL
#define ARENA_SIZE  0x100000UL
/*  No PSRAM rings any more. The stream ring is 12 KB of ARM SRAM, owned by
 *  the firmware, and the lane it feeds is 1,024 samples of FPGA block RAM.
 *  The 65816 sees neither -- it points a voice at a LANE and the two stages
 *  behind that are the ARM's business (docs/t9-rework.md).
 *
 *  Kept only as the burst target below: a round number of bytes to wait for
 *  before calling the burst measurement done.  */
#define BURST_TARGET_KB  128u
#define HEAD_SAMPLES 11025UL           /* a quarter second at 44,100 Hz */
#define SND_RATE     44100
#define TARGET_KBS   176               /* two 44.1 kHz mono lanes, in KB/s */

/*  Two different things get measured, because one number cannot be both.
 *
 *  SUSTAINED is taken from the GUARD, which counts samples the ARM has
 *  WRITTEN -- so its rate is what the SD path actually delivers. In steady
 *  state it settles at the playback rate, because the arbiter stops once
 *  the ring is full; that is the number that says "the stream keeps up".
 *
 *  BURST is the initial fill: both rings from empty, timed. That is the
 *  only moment the SD path runs flat out, so it is the only way to see the
 *  real ceiling and therefore the headroom.
 *
 *  The first version of this ROM measured neither. It took the rate from
 *  the FILLER's position, and the filler only reads as fast as the mixer
 *  consumes -- so it reported the playback rate by construction, and the
 *  280 KB/s I claimed as 60% headroom was a startup transient while the
 *  queues filled. Worth stating plainly: that measurement could not have
 *  shown a throughput problem even if there were one.  */


/*  Block-interleaved: a block of left, a block of right, repeating. Each
 *  lane reads only its own blocks, so the two sides are one span and one
 *  stride apart and there is no stereo case anywhere in the arbiter.  */
#define BLOCK_BYTES  4096UL

/*  Bytes of audio belonging to ONE lane. mkaudio reported 2,646,000 per
 *  lane for the 30 s test file. Passing a round 4 MB instead, as the first
 *  version did, walks the interleave arithmetic past the end of the file:
 *  src_of maps a lane offset through the stride, so 4 MB of lane becomes
 *  8 MB of file against a 5.29 MB file, and the reads come back empty.  */
#define LANE_BYTES   2646000UL

/*  A single mono lane, for bisecting. Two tones block-interleaved across
 *  two lanes has four things that can be wrong at once; one contiguous
 *  mono file at half the bandwidth has almost none.  */
/*  250 ms of primed head: the window the ARM has to open the file and get
 *  the first bytes into the lane, with the margin a card we have not
 *  measured might need. See hx_stream_lane_head in hx422.h.  */
#define HEAD_SAMPLES 11025UL
#define HEAD_BYTES   (HEAD_SAMPLES * 2UL)

#define MONO_PATH    "t9mono.raw"

/*  A resident loop, for deciding whether the ARM is involved at all.
 *
 *  This uses only parts already proven on hardware: hx_load puts the tone
 *  in PSRAM the way T8 loads its sample, and hx_music_loop plays it as a
 *  body that repeats. No ARM, no guard, no relay, no refill -- the core
 *  reads a span of PSRAM it already holds whole.
 *
 *      clean here  -> the fault is in the streaming path
 *      noisy here  -> the fault is the core playing a 44.1 kHz loop, and
 *                     note T8 only ever proved 22 kHz one-shots
 *
 *  It also exercises hx_music_loop's intro-to-body seam, which has never
 *  run on hardware -- see LOOP_PATH below for what each failure sounds
 *  like.  */
/*  441 Hz for one second, then 630 Hz for two, from t9loop.raw.
 *
 *  Two frequencies on purpose. hx_music_loop's intro-to-body handover has
 *  only ever been simulated: the cart test used to pass intro_len 0, so
 *  only the no-intro path has ever played on hardware. With a single tone
 *  it could not have done better, because a skipped intro would sound
 *  exactly like a played one -- which is the bug the test exists to catch.
 *
 *  What each failure sounds like:
 *      low 1 s, then high repeating every 2 s   correct
 *      high straight away, no low               the intro was skipped
 *      low, high, low, high                     looping back into the intro
 *      silence after 3 s                        the body is not looping
 *      a click at either join                   the seam is wrong
 *
 *  Both halves are whole numbers of cycles (441 and 630 both divide
 *  44,100, at 100 and 70 samples each), so the FILE is seam-clean and any
 *  click heard belongs to the core rather than the asset.
 *
 *  The body is 88,200 samples, deliberately not a power of two: a resident
 *  loop wraps by comparison and may be any length, unlike a streamed ring,
 *  which wraps by mask.  */
#define LOOP_PATH         "t9loop.raw"
#define INTRO_SAMPLES     44100UL
#define BODY_SAMPLES      88200UL
#define RESIDENT_SAMPLES  (INTRO_SAMPLES + BODY_SAMPLES)

/*  Where the bounce path spends its time, published by the ARM. Ticks are
 *  10 ms. The write half is timed directly; the read half is TOTAL minus
 *  WRITE. Whichever dominates decides which rework is worth doing -- SDIO
 *  or the FPGA SD engine for the read, SPI TX DMA for the write -- and
 *  guessing would mean possibly doing the larger job for no gain.  */
#define HX_PERF   ((volatile u8 *)0x002BC0)

#define MUSIC_PATH  "t9music.raw"

/*  This has to exist, and not only because the display cadence wants it:
 *  crt0 clears .bss by referencing SECTIONSTART_.bss, and 816-tcc only
 *  emits that section if something lands in it. A ROM whose main.c has no
 *  uninitialised file-scope variable fails to LINK, with
 *  "Unresolved reference to SECTIONEND_.bss" and no hint that the cause is
 *  an absence. Worth knowing before writing the next test ROM.  */
u16 frame_count;

static void blanked_print(u16 x, u16 y, const char *t) {
    REG_INIDISP = 0x8F; tm_print(x, y, t); REG_INIDISP = 0x0F;
}
static void blanked_hex16(u16 x, u16 y, u16 v) {
    REG_INIDISP = 0x8F; tm_hex16(x, y, v); REG_INIDISP = 0x0F;
}
/*  There is no tm_dec5 in the runtime, and a throughput figure in hex is
 *  needlessly hostile to read off a CRT.  */
static void blanked_dec5(u16 x, u16 y, u16 v) {
    char b[6];
    u16 i;
    for (i = 5; i > 0; i--) { b[i - 1] = (char)('0' + (v % 10)); v /= 10; }
    b[5] = 0;
    REG_INIDISP = 0x8F; tm_print(x, y, b); REG_INIDISP = 0x0F;
}

/*  Microseconds want six digits: 999,999 is a whole second, and anything
 *  longer than that is a different kind of broken. Split once so the digit
 *  loop runs on u16, which on 816-tcc is a register pair rather than the
 *  long-long helper every u32 divide goes through.  */
static void blanked_dec6(u16 x, u16 y, u32 v) {
    char b[7];
    u16 hi, lo, i;
    if (v > 999999UL) v = 999999UL;
    hi = (u16)(v / 1000UL);
    lo = (u16)(v % 1000UL);
    for (i = 3; i > 0; i--) { b[i - 1]     = (char)('0' + (hi % 10)); hi /= 10; }
    for (i = 3; i > 0; i--) { b[3 + i - 1] = (char)('0' + (lo % 10)); lo /= 10; }
    b[6] = 0;
    REG_INIDISP = 0x8F; tm_print(x, y, b); REG_INIDISP = 0x0F;
}

/*  The loop meter publishes 24-bit microseconds and 24-bit counts.  */
static u32 perf24(u16 off) {
    return (u32)HX_PERF[off]
         | ((u32)HX_PERF[off + 1] << 8)
         | ((u32)HX_PERF[off + 2] << 16);
}

/* ---- check 2: the arena ----------------------------------------------
 *  Every line here is a property that must hold whatever the compiler
 *  does with u32. The values are chosen so a lost high byte or a wrong
 *  long-long subtraction gives a different answer rather than the same
 *  one by luck.
 */
static u16 check_arena(void) {
    hx_arena a;
    u32 p0, p1, m;
    u16 bad = 0;

    hx_arena_init(&a, 0x340000UL, 0x10000UL);
    if (hx_arena_used(&a) != 0)        bad |= 0x01;
    if (hx_arena_left(&a) != 0x10000UL) bad |= 0x02;

    p0 = hx_arena_alloc(&a, 0x1000);
    if (p0 != 0x340000UL)              bad |= 0x04;
    if (hx_arena_used(&a) != 0x1000UL) bad |= 0x08;

    /*  Odd sizes round up to even, or the mixer gets samples split across
     *  two PSRAM words.  */
    p1 = hx_arena_alloc(&a, 3);
    if (p1 != 0x341000UL)              bad |= 0x10;
    if (hx_arena_used(&a) != 0x1004UL) bad |= 0x20;

    /*  A mark and release has to put the pointer back exactly.  */
    m = hx_arena_mark(&a);
    if (hx_arena_alloc(&a, 0x2000) != m) bad |= 0x40;
    hx_arena_release(&a, m);
    if (hx_arena_mark(&a) != m)        bad |= 0x80;

    /*  Exhaustion must refuse rather than wrap. This is the case a wrong
     *  32-bit compare gets wrong, and it hands out memory that is not
     *  there.  */
    if (hx_arena_alloc(&a, 0x20000UL) != 0) bad |= 0x100;
    if (hx_arena_mark(&a) != m)        bad |= 0x200;   /* and changes nothing */

    return bad;
}

/* ---- check 3: the job queue ------------------------------------------
 *  PSRAM is read back by copying it into the scratch block, which the
 *  65816 can address directly -- the same route T5 used, rather than
 *  working out which SNES bank a PSRAM offset lands in.
 */
#define JOB_LEN 256

/*  Read back through scratch at offset 1024, NOT offset 0. The job queue
 *  lives at the bottom of scratch -- a count byte at 0 and 16-byte entries
 *  from 16 -- so verifying into offset 0 overwrites the count with the test
 *  pattern. That is what made the first cart run report 0040: the copies
 *  were fine and the count had been clobbered by the check that was
 *  reading them.  */
#define VERIFY_AT 1024

static u16 verify_psram(u32 at, u8 want) {
    u16 i, bad = 0;
    for (i = 0; i < JOB_LEN; i++) HX_SCRATCH_MEM[VERIFY_AT + i] = 0xEE;
    hx_copy(HX_SCRATCH, (u32)VERIFY_AT, HX_PSRAM, at, JOB_LEN);
    for (i = 0; i < JOB_LEN; i++)
        if (HX_SCRATCH_MEM[VERIFY_AT + i] != want) bad++;
    return bad;
}

static u16 check_jobs(void) {
    u32 src = 0x300000UL, dst = 0x310000UL, dst2 = 0x320000UL;
    u16 bad = 0;

    hx_fill(HX_PSRAM, src,  0x5A, JOB_LEN);
    hx_fill(HX_PSRAM, dst,  0x00, JOB_LEN);
    hx_fill(HX_PSRAM, dst2, 0x00, JOB_LEN);

    hx_jobs_clear();
    if (!hx_job_copy(HX_PSRAM, dst,  HX_PSRAM, src, JOB_LEN)) bad |= 0x01;
    if (!hx_job_copy(HX_PSRAM, dst2, HX_PSRAM, src, JOB_LEN)) bad |= 0x02;
    if (hx_jobs_posted() != 2) bad |= 0x04;

    hx_jobs_at_vblank();
    hx_wait_vblank();
    hx_wait_vblank();                  /* the walk runs inside the handler */

    if (hx_jobs_stuck) bad |= 0x08;

    /*  BOTH destinations. A walker that runs the first entry and stops is
     *  indistinguishable from a working one until the second entry is the
     *  one that mattered.  */
    if (verify_psram(dst,  0x5A)) bad |= 0x10;
    if (verify_psram(dst2, 0x5A)) bad |= 0x20;

    /*  And the queue must be empty afterwards, or the next frame runs the
     *  same copies again.  */
    if (hx_jobs_posted() != 0) bad |= 0x40;

    return bad;
}

/* ---- check 4: the upper staging bank --------------------------------- */
static u16 check_staging(void) {
    u16 bad = 0, i;

    /*  A DMA cannot cross a bank boundary, so staging is two 8 KB banks and
     *  the upper one is a separate path. Write a pattern that differs
     *  between the banks: aliasing the upper onto the lower is the failure
     *  mode, and identical patterns would hide it.  */
    for (i = 0; i < 64; i++) {
        HX_STAGE_MEM[i]        = (u8)(i ^ 0x5A);
        HX_STAGE_MEM1[i]       = (u8)(i ^ 0xA5);
    }
    for (i = 0; i < 64; i++) {
        if (HX_STAGE_MEM[i]  != (u8)(i ^ 0x5A)) bad |= 0x01;
        if (HX_STAGE_MEM1[i] != (u8)(i ^ 0xA5)) bad |= 0x02;
    }
    /*  And the far end of each bank, where an address that drops the bank
     *  bit lands back in the lower half.  */
    HX_STAGE_MEM[8191]  = 0x11;
    HX_STAGE_MEM1[8191] = 0x22;
    if (HX_STAGE_MEM[8191]  != 0x11) bad |= 0x04;
    if (HX_STAGE_MEM1[8191] != 0x22) bad |= 0x08;

    return bad;
}

/*  What the ARM has published for a channel: samples WRITTEN. Its rate is
 *  the SD path's rate, which is the thing worth measuring.  */
/*  Bytes the ARM has actually moved off the card, in KB, as it publishes
 *  them at $2BC4.
 *
 *  This replaces reading the $2BA0 relay mailbox, which the rework deleted:
 *  the lane's write pointer lives in the FPGA now and nothing is relayed
 *  through snescmd BRAM at all. Reading the old mailbox would have reported
 *  a flat zero and made every throughput figure on this screen read zero
 *  with no indication why -- which is exactly the kind of silently-dead
 *  instrument that cost three cart runs on the lag-frame bug.
 *
 *  It is also the more honest number: it counts what came off the card,
 *  rather than what the ARM claimed it had written.  */
static u32 kb_moved(void) {
    return (u32)HX_PERF[4] | ((u32)HX_PERF[5] << 8);
}

/*  A channel's filler position. Selecting a channel invalidates the
 *  readout, so the validity bit must be polled: the filler needs a round
 *  to come past, which is microseconds.  */
static u32 read_pos(u16 ch) {
    HX_MIX_CHSEL = (u8)ch;
    while (!(HX_MIX_RDVALID & 1)) { }
    return (u32)HX_MIX_RDPOS_L
         | ((u32)HX_MIX_RDPOS_M << 8)
         | ((u32)HX_MIX_RDPOS_H << 16);
}

int main(void) {
    u16 pressed, raw, raw_prev = 0;
    u16 a_bad = 0, j_bad = 0, s_bad = 0;
    u16 streaming = 0;
    u32 t_start = 0;
    u16 kbs = 0, secs = 0, worst = 0xFFFF;
    u16 burst_kbs = 0, lanes = 2, resident_on = 0, load_st = 0xFF;
    /*  SELECT freezes the readouts. Every blanked_* call force-blanks the
     *  screen to write VRAM outside vblank, and the whole block fires every
     *  32 frames -- 533 ms, which is close enough to "every second" to be
     *  worth ruling in or out as the source of a periodic noise. Freeze it
     *  and listen: if the noise stops, it is the readout; if it carries on,
     *  the readout is innocent and the period points elsewhere.
     *
     *  Force blank is a PPU register and cannot reach the audio path by any
     *  logical route, so a noise that does track it is analogue -- the
     *  PPU's current draw changing abruptly on a shared rail. That is a
     *  property of the console, not a fault in the core, which is exactly
     *  what this button is for establishing.  */
    u16 quiet = 0;
    /*  Underruns DO occur during the noise, so it is real starvation and not
     *  the analogue coupling I argued for. But the mechanism is not obvious:
     *  isr.asm holds the yield window open across its whole body (line 107
     *  to 375) once a frame, which is where the filler gets its PSRAM, and
     *  that is independent of what the main loop is doing. text.asm uses
     *  php/plp and so cannot mask the ISR either.
     *
     *  So measure the window rather than argue about it. hx_yield_us is what
     *  the ISR publishes: microseconds of yield that frame, which is exactly
     *  the filler's PSRAM budget. A 44.1 kHz voice needs about 116 us of it
     *  (734 samples a frame at 15.2 clocks each), so:
     *
     *    WINMIN stays >150     the window is fine and the fault is elsewhere
     *    WINMIN collapses      the readout IS shortening the window, and
     *                          then the question is how
     *
     *  Both reset on every SELECT press, so each epoch measures itself and
     *  the quiet period can be compared against the noisy one.  */
    u16 win_min = 0xFFFF;
    u16 ur_base = 0;
    /*  WINMIN has a flaw worth naming: it samples hx_yield_us from the main
     *  loop, once per iteration. If the readout block makes an iteration
     *  span three frames, it sees one frame in three and can miss the short
     *  ones entirely -- so WINMIN = 355 means "every frame I looked at had
     *  at least 355 us", not "every frame had".
     *
     *  YDUTY cannot miss frames. The core's yield_us at $3C58 is cumulative
     *  microseconds of yield as the CORE saw it, so its delta over a known
     *  elapsed time is the true fraction of PSRAM the filler was offered,
     *  whatever the main loop was doing. Shown in tenths of a percent: a
     *  355 us window every 16,639 us frame is 2.1%, so ~21. If YDUTY holds
     *  at ~21 while underruns climb, the windows are genuinely there and
     *  the filler is failing to use them; if YDUTY sags, frames are losing
     *  their window and WINMIN was simply not looking when it happened.  */
    /*  y_base is u16 ON PURPOSE. HX_MIX_YIELD_US is a 16-bit counter, so
     *  the delta has to be taken in 16 bits and allowed to wrap: widening
     *  to u32 first makes the subtraction underflow at every wrap, which
     *  read out as YDUTY 7964 -- 796% duty -- every ~3.1 s. That is the
     *  same trap the underrun guard documents: when both values wrap, a
     *  difference is a distance, not a comparison.  */
    u16 y_base = 0;
    u32 y_t0 = 0;
    u16 yduty = 0;

    /*  YDUTY sits at 20-21 (the healthy 355 us a frame) WHILE the stutter
     *  happens, so the refill windows are being offered and the filler is
     *  not using them. These two say why, and hx422.h is explicit that this
     *  is what they are for: REQS "counts the times it actually asked PSRAM
     *  for a sample, which separates 'never asked' from 'asked and got
     *  nothing'".
     *
     *    REQD climbing, ACCD flat   it asked and was refused -- the arbiter,
     *                               or an abort it never re-issued
     *    both flat                  it never asked: f_hungry false, so it
     *                               believes the queue is full or the span
     *                               is finished
     *    both at ~23,500            it is keeping up on average, and the
     *                               starvation is bursty rather than a
     *                               shortfall
     *
     *  One epoch is 32 frames, so a 44.1 kHz voice should ask about
     *  734 x 32 = 23,488 times. Both counters are 16-bit and wrap every
     *  2.8 epochs, so these deltas are 16-bit too.  */
    u16 req_base = 0, acc_base = 0;
    u16 reqd = 0, accd = 0;
    u32 resident, head0;
    /*  kb_prev is the KB-off-card figure at the last one-second mark. One
     *  counter now, not two: the ARM publishes what it moved in total, so
     *  there is nothing to add up per lane.  */
    u32 kb_prev = 0, burst_t0 = 0, rp_prev = 0, hk_prev = 0;
    u16 drain_sps = 0, hook_sps = 0;
    u16 burst_done = 0;
    hx_arena arena;

    tm_setup();
    tm_print(1, 1, "T9 BUILD");
    tm_print(10, 1, HX_BUILD);
    if (!hx_sig_ok) {
        tm_print(1, 3, "NO CORE SIGNATURE  STOPPED");
        tm_screen_on();
        for (;;) ;
    }
    tm_print(1, 2, "CORE REV");
    tm_dec2(10, 2, hx_core_rev);

    /*  The console mutes cartridge audio until the APU's DSP is running,
     *  so without this everything else works perfectly and silently --
     *  which is what the first cart run showed: 280 KB/s flowing into no
     *  sound at all. The HX-421 learned this once already.
     *
     *  Printed with tm_print, NOT blanked_print. blanked_print ends by
     *  setting INIDISP to 0x0F, which turns the screen ON -- so using it
     *  before tm_screen_on() means every plain tm_print after it writes
     *  VRAM while the screen is live, and those writes are simply dropped.
     *  That cost most of this ROM's labels on the second cart run.  */
    tm_print(1, 3, "WAKING THE APU");
    hx_apu_init();
    tm_print(1, 3, "APU AWAKE     ");

    hx_audio_reset();
    hx_mix_headroom(2);
    hx_mix_enable(1);

    /* ---- the three offline checks, before anything touches the card ---- */
    a_bad = check_arena();
    j_bad = check_jobs();
    s_bad = check_staging();

    tm_print(1, 4,  "ARENA");
    tm_print(1, 5,  "JOBS");
    tm_print(1, 6,  "STAGING");
    tm_print(1, 8,  "2 LANES AT 44 1 KHZ");
    tm_print(1, 9,  "  SUSTAIN KB/S");
    tm_print(1, 10, "  WORST KB/S");
    tm_print(1, 11, "  BURST KB/S");
    tm_print(1, 12, "  NEED 176");
    tm_print(1, 13, "  SECONDS");
    tm_print(1, 14, "  UNDERRUNS");
    tm_print(1, 15, "  ARM STATUS");
    /*  WINMIN: the smallest refill window seen since the last SELECT, in
     *  microseconds. URDELT: underruns since the last SELECT. Both are the
     *  epoch's own, so pressing SELECT starts a clean comparison.  */
    tm_print(20, 13, "WINMIN");
    tm_print(20, 14, "URDELT");
    tm_print(20, 15, "YDUTY%");
    tm_print(20, 10, "LAGF");
    tm_print(20, 11, "REQD");
    tm_print(20, 12, "ACCD");
    /*  Where "no sound" actually breaks. Each of these fails differently:
     *    PLAYING 0      the voices never started -- look at the guard
     *    RENDERS 0      the DAC never ticked the mixer, so nothing is mixed
     *    MIX OUT 0      mixing, but silence in: queues empty or volume lost
     *    GUARD   0      the ARM published nothing, so the filler is blocked
     *  Without them, silence is one symptom with four causes.  */
    tm_print(1, 18, "PLAYING");
    tm_print(1, 19, "RENDERS");
    tm_print(1, 20, "MIX OUT L");
    tm_print(1, 21, "KB OFF CARD");
    tm_print(1, 22, "RDPOS CH0");
    tm_print(1, 16, "A 2 LANES Y 1 MONO SEL=HUSH");
    tm_print(1, 17, "L INTRO+LOOP  B STOP FIRST");
    tm_print(1, 23, "LOAD ST");
    /*  These two used to be the PSRAM bounce path's tick split. That path
     *  is gone, so TICK WR would read a flat zero; the space is better
     *  spent on whether stage 2 is alive.  */
    /*  FSTATE = {fch[3:0], pend_start, hungry, done, yield}. Bit 3 was a
     *  spare and now carries pend_start, which is the bit that says whether
     *  f_room is the queue difference at all: while it is set, f_room is the
     *  raw fill position and climbs past f_depth, so the filler reads a full
     *  queue for ever. 0x09 would be it stuck set; 0x01 clear.  */
    /*  Bytes of the stack gap still untouched since boot. The rings took
     *  11,424 bytes of what used to be slack, so this is the number that
     *  says whether that was safe. Falling towards zero means shrink them.  */
    tm_print(18, 19, "STKFREE");
    tm_print(18, 20, "DRAIN");
    /*  Either side of the subtraction that decides whether stage 2 has
     *  anywhere to put a burst: room is 1024 - (LANEWR - LANERD). This row
     *  used to repeat KB MOVED, which is the same HX_PERF[4]/[5] that KB OFF
     *  CARD shows at column 1 of this very row.
     *
     *  LANERD at 16777215 means MISO was never driven -- spi_rx_byte clocks
     *  0xFF out as its dummy, so that is what an undriven line reads back,
     *  and it underflows the subtraction to stall the lane for ever.  */
    /*  Why the filler is not fetching, which is the one thing LANERD and
     *  LANEWR cannot say. Both already existed in the core and the header;
     *  nothing new had to be synthesised to read them.
     *
     *    QUEUE   d_pos - d_drain, the samples the filler has queued ahead
     *            of the mixer. Full means the filler is right not to fetch
     *            and the MIXER is what stopped; empty means it is starved.
     *    FSTATE  the filler's state machine. Parked in IDLE is a yield
     *            window that never opens; parked in REQ is a fetch whose
     *            ack never arrives.  */
    /*  POS and DRAIN RAW, not their difference.
     *
     *  The difference climbing without bound is impossible for a real queue
     *  -- f_room is capped by f_depth or the filler stops -- so the
     *  subtraction was hiding which pointer is misbehaving. These are
     *  16-bit windows onto 24-bit counters, and f_pos - f_drain underflows
     *  to a huge number the moment the drain pointer is AHEAD, which
     *  hx_audio.v:910 says happens whenever a channel's drain is still
     *  reading the previous sound's position. Reading them apart is the
     *  only way to see that rather than guess at the sign.
     *
     *  FSTATE is {fch, 0, hungry, done, yield}, so its top nibble names the
     *  channel these two belong to -- they snapshot the last PLAYING
     *  channel the filler visited, not the selected one. 0x11 last run was
     *  channel 1, yield open, not hungry.  */
    /*  RING is the fill of the 12 KB SRAM ring BETWEEN the two stages, and
     *  it is what says which of them is the 128-vs-176 limit: near 8192
     *  (the arbiter's target) means stage 1 has nowhere to put bytes and
     *  the SPI burst is the bottleneck; near zero means stage 2 is starved
     *  and the card is. HOOK is SysTick_Hook calls that got past the chip
     *  select, so a figure well under 1,000 per second means the main loop
     *  is holding the bus and the drain is being skipped.  */
    tm_print(18, 18, "RING");
    /*  The comparison this whole hunt turns on, finally side by side:
     *  LANEWR is what the ARM believes it sent, FPGAWR is what the FPGA
     *  actually committed to the lane. A gap means writes are not landing;
     *  no gap means the filler's own f_wahead comparison is at fault, and
     *  those two need completely different fixes.
     *
     *  DRN gave up this row because POS == DRN is settled -- the queue is
     *  empty and the filler is starved, which is why f_hungry reads clear
     *  in FSTATE with a yield window that is plainly opening.  */
    tm_print(18, 22, "HOOK/S");
    tm_print(18, 21, "LANERD");
    tm_print(18, 23, "LANEWR");

    /*  How long the ARM goes between servicing the stream path, which is
     *  what sizes the stream BRAM in the rework (docs/t9-rework.md).
     *
     *    LMAX US   worst gap between two passes of the ARM game loop
     *    LAVG US   mean gap
     *    RMAX US   longest single f_read -- a blocking read delays the
     *              drain just as much as a slow one, so it is separate
     *    OV12      gaps that would have starved 512 samples (11.6 ms)
     *    OV23      gaps that would have starved 1024 samples (23.2 ms)
     *    PASS      passes counted, so a zero average is distinguishable
     *              from no data at all
     *
     *  Both OV counters zero means the 1024-sample buffer is safe; OV12
     *  zero as well means it can be halved to 2 M9K. They reset when a
     *  stream starts, so a run measures itself.  */
    tm_print(1, 24, "LMAX US");
    tm_print(1, 25, "LAVG US");
    tm_print(1, 26, "RMAX US");
    tm_print(18, 24, "OV12");
    tm_print(18, 25, "OV23");
    tm_print(18, 26, "PASS");

    /*  Cold start, which sizes the PRIMED HEAD rather than the stream
     *  BRAM -- a different buffer answering a different number.
     *
     *    OPEN US  resolve + f_open + arbiter start
     *    COLD US  START command through to the first bytes in the ring
     *
     *  The head has to play for COLD US unaided, so its length in samples
     *  is COLD US * rate / 1e6, and at 44.1 kHz every 10 ms of cold start
     *  is 441 samples (882 bytes) of head. If OPEN dominates COLD then
     *  priming more heads is not the fix and holding the file handles open
     *  is.  */
    tm_print(1, 27, "OPEN US");
    tm_print(18, 27, "COLD");

    /* ---- the stream's memory, from the arena the checks just validated ---- */
    /*  Floor the refill window. THIS is what the periodic stutter was.
     *
     *  The yield window's length is the ISR's own duration: it opens at
     *  isr.asm:107 and closes at 375, and what fills the gap on a normal
     *  frame is the 544-byte OAM DMA plus the auto-joypad wait. That is
     *  where the measured 355 us comes from. But on a LAG frame -- one
     *  where the game was not parked in hx_wait_vblank when NMI fired --
     *  the branch at isr.asm:172 jumps past both of those, so the window
     *  collapses to bare bookkeeping, under the ~116 us a single 44.1 kHz
     *  voice needs. The queue drains and the mixer underruns.
     *
     *  This ROM prints ~28 force-blanked diagnostics every 32 frames, which
     *  overruns the frame and so manufactures lag frames on a schedule --
     *  hence a stutter with a period, which is what made it look like the
     *  blanking itself.
     *
     *  hx_audio_us is the floor, and leaving it 0 means "take whatever the
     *  handler's own work gives". 300 us covers two 44.1 kHz lanes (232 us)
     *  with margin and is below the natural 355, so it costs nothing on a
     *  normal frame and rescues the window on a lag frame. A real game
     *  wants this set too: any frame it lags through starves audio without
     *  it, which is precisely what the window was built to prevent
     *  (isr.asm:97).  */
    hx_audio_us = 300;

    hx_arena_init(&arena, ARENA_BASE, ARENA_SIZE);
    resident = hx_arena_alloc(&arena, RESIDENT_SAMPLES * 2);
    head0    = hx_arena_alloc(&arena, HEAD_BYTES);

    tm_screen_on();

    for (;;) {
        hx_wait_vblank();
        raw      = REG_JOY1;
        pressed  = raw & ~raw_prev;
        raw_prev = raw;

        /*  One lane, one mono file, contiguous. If this is clean and two
         *  interleaved lanes are not, the fault is in the interleave or in
         *  running two at once; if this flutters too, it is the ring, the
         *  guard or the refill path. Either answer halves the search.  */
        /*  Guarded on resident_on as well as streaming, because every mode
         *  here plays on channel 0: Y and A would otherwise commit new
         *  segments over the resident loop's chain while it was running,
         *  and the underruns that followed were the collision rather than
         *  anything about bandwidth. B stops whichever is live first.
         *
         *  The budget underneath is worth knowing even so. Resident (734
         *  samples a frame) plus two 44.1 kHz lanes (1,468) is 2,202
         *  samples, which at 15.2 clocks each is 349 us -- more than the
         *  ~310 us window, so three full-rate voices would starve even on
         *  separate channels. Each mode alone fits: L and Y are 116 us, A
         *  is 232. The T9 rework removes the question by serving stream
         *  lanes from BRAM, which needs no window at all.  */
        if ((pressed & PAD_Y) && !streaming && !resident_on) {
            /*  Prime the head first, then stream the body from where the
             *  head ENDS -- passing 0 here would play the first 250 ms
             *  twice, once from PSRAM and again off the card.  */
            u16 hst = hx_load(MONO_PATH, head0, HEAD_BYTES);
            if (hst != 0 && hst != 0x20) { load_st = hst; goto y_done; }
            hx_music(0, 0, MONO_PATH, HEAD_BYTES, LANE_BYTES - HEAD_BYTES, 0,
                     0UL, 0, 0, 0, 1, 0);
            /*  Head then lane, as a chain: segment 0 is the 250 ms in
             *  PSRAM and segment 1 is the lane, so the voice is audible on
             *  the trigger and the ARM has the head's whole duration to
             *  open the file and fill. Mode A still starts headless, which
             *  is the comparison -- the two differ only in this.  */
            hx_stream_lane_head(0, head0, HEAD_SAMPLES, 0,
                                SND_RATE, 0xFF, 0xFF, 0xFF);
            streaming  = 1;
            lanes      = 1;
            t_start    = hx_ticks();
            burst_t0   = t_start;
            burst_done = 0; burst_kbs = 0;
            kb_prev = 0;
            secs = 0; kbs = 0; worst = 0xFFFF;
        y_done: ;
        }

        /*  L: resident loop, no ARM anywhere in the path.  */
        if ((pressed & PAD_L) && !streaming && !resident_on) {
            u16 st = hx_load(LOOP_PATH, resident, RESIDENT_SAMPLES * 2);
            if (st == 0 || st == 0x20) {
                hx_music_loop(0, resident,                      INTRO_SAMPLES,
                                 resident + INTRO_SAMPLES * 2UL, BODY_SAMPLES,
                              SND_RATE, 0xFF, 0xFF, 0xFF);
                resident_on = 1;
            }
            load_st = st;
        }

        if (pressed & PAD_X) {
            a_bad = check_arena();
            j_bad = check_jobs();
            s_bad = check_staging();
        }

        if ((pressed & PAD_A) && !streaming && !resident_on) {
            /*  No heads. A head has to hold THIS lane's samples contiguously,
             *  and in a block-interleaved file the first 22 KB is alternating
             *  left and right -- so loading it raw gives each voice the other
             *  lane's audio every other block. De-interleaving a head on the
             *  65816 would be real work for no benefit here, because a head
             *  exists only to cover the ARM's file-open latency.
             *
             *  So: let the ARM fill the rings first, then start the voices
             *  straight on the rings. The cost is a fraction of a second of
             *  silence at the start, which at 280 KB/s into a 1.49 s ring is
             *  nothing. A shipping game that wants instant music bakes a
             *  separate mono head per lane, which mkaudio can emit.  */
            hx_music(0, 0, MUSIC_PATH, 0UL, LANE_BYTES, 0,
                     0UL, 0, BLOCK_BYTES, BLOCK_BYTES * 2, 1, 0);
            hx_music(1, 1, MUSIC_PATH, BLOCK_BYTES, LANE_BYTES, 0,
                     0UL, 0, BLOCK_BYTES, BLOCK_BYTES * 2, 1, 0);
            hx_stream_lane(0, 0, SND_RATE, 0xFF, 0xFF, 0x00);
            hx_stream_lane(1, 1, SND_RATE, 0xFF, 0x00, 0xFF);
            lanes = 2;
            streaming  = 1;
            t_start    = hx_ticks();
            burst_t0   = t_start;
            burst_done = 0; burst_kbs = 0;
            kb_prev = 0;
            secs = 0; kbs = 0; worst = 0xFFFF;
        }
        if ((pressed & PAD_B) && resident_on) {
            hx_stream_stop(0);
            resident_on = 0;
        }
        if ((pressed & PAD_B) && streaming) {
            hx_music_stop(0);
            hx_music_stop(1);
            hx_stream_stop(0);
            hx_stream_stop(1);
            streaming = 0;
        }
        if (pressed & PAD_SELECT) {
            quiet ^= 1;
            win_min = 0xFFFF;
            ur_base = HX_MIX_UNDERRUNS;
            y_base   = HX_MIX_YIELD_US;
            y_t0     = hx_ticks();
            req_base = HX_MIX_REQS;
            acc_base = HX_MIX_ACCESSES;
        }

        if (pressed & PAD_START) {
            hx_audio_reset();
            hx_mix_headroom(2);
            hx_mix_enable(1);
            streaming = 0; kbs = 0; secs = 0;
        }

        /*  The relay has to run every frame or the ARM never learns how far
         *  the core has read and stops refilling.  */
        if (streaming) hx_stream_pump();

        /*  Once the rings hold something, start both voices on them. Doing
         *  it the other way round deadlocks: a voice started on an empty
         *  ring waits for four queued samples, and the guard -- still zero
         *  until the ARM publishes -- will not let the filler fetch any.  */
        /*  The deferred start is gone. It existed because a voice begun on
         *  an empty PSRAM ring deadlocked -- the guard held the filler off
         *  and the filler could not reach the four queued samples the start
         *  waits for. A lane has no guard, reads as empty until written,
         *  and the voice starts itself.  */

        {   /*  Every frame, and cheap: two loads and a compare. Sampling
             *  this inside the 32-frame readout would miss the frames that
             *  matter, which are the ones the readout is running on.  */
            u16 w = hx_yield_us;
            if (w < win_min) win_min = w;
        }

        if ((frame_count & 31) == 0) {
            /*  One subtraction and one divide, every 32 frames. The core's
             *  counter is 16-bit and wraps every 65.5 ms of accumulated
             *  yield, which at a 2% duty is every ~3.3 s -- so this is
             *  recomputed often enough to never see a wrap.  */
            u32 now   = hx_ticks();
            u16 y_now  = HX_MIX_YIELD_US;
            u16 dy     = y_now - y_base;        /* 16-bit, wraps correctly */
            u32 dt     = now - y_t0;
            if (dt) yduty = (u16)(((u32)dy * 1000UL) / dt);
            reqd = HX_MIX_REQS     - req_base;  /* 16-bit, likewise */
            accd = HX_MIX_ACCESSES - acc_base;
            y_base   = y_now;
            y_t0     = now;
            req_base = HX_MIX_REQS;
            acc_base = HX_MIX_ACCESSES;
        }

        frame_count++;

        /*  Quiet mode must not blind the instrument: freezing the whole
             block left no way to see whether underruns were still climbing,
             which made the test unable to answer its own question. Two
             blanked_* calls instead of twenty-eight is ~7% of the work and
             still shows both numbers.  */
        if (quiet && (frame_count & 31) == 0) {
            blanked_dec5(27, 13, win_min == 0xFFFF ? 0 : win_min);
            blanked_dec5(27, 14, HX_MIX_UNDERRUNS - ur_base);
            blanked_dec5(27, 15, yduty);
            blanked_dec5(26, 11, reqd);
            blanked_dec5(26, 12, accd);
            blanked_dec5(26, 10, hx_lag_frames);
        }

        if (!quiet && (frame_count & 31) == 0) {
            blanked_hex16(10, 4, a_bad);
            blanked_print(16, 4, a_bad ? "FAIL" : "OK  ");
            blanked_hex16(10, 5, j_bad);
            blanked_print(16, 5, j_bad ? "FAIL" : "OK  ");
            blanked_hex16(10, 6, s_bad);
            blanked_print(16, 6, s_bad ? "FAIL" : "OK  ");

            if (streaming) {
                u32 kb  = kb_moved();
                u32 now = hx_ticks();

                /*  BURST: both rings from empty, flat out. The only window
                 *  in which the SD path is the limit rather than the
                 *  playback rate, so the only one that shows headroom.  */
                if (!burst_done && kb >= BURST_TARGET_KB) {
                    u32 us = now - burst_t0;
                    if (us == 0) us = 1;
                    burst_kbs  = (u16)(kb * 1000000UL / us);
                    burst_done = 1;
                }

                /*  SUSTAINED: from the GUARD, which counts what the ARM has
                 *  written -- the SD path's own rate, not the mixer's.  */
                if (now - t_start >= 1000000UL) {
                    kbs = (u16)(kb - kb_prev);
                    if (secs > 2 && kbs < worst) worst = kbs;
                    kb_prev = kb;
                    /*  Samples the FILLER consumed in the last second, as a
                     *  difference of the lane read position. This is the
                     *  mixer's demand, where SUSTAIN is the card's supply,
                     *  and the two have to be told apart: ~44,100 means the
                     *  step is right and the card is short, while ~64,000
                     *  means the voice is playing fast and 128 KB/s is the
                     *  card correctly keeping up with a demand that should
                     *  never have been that high.  */
                    {   u32 rp = perf24(36);
                        u32 hk = perf24(48);
                        drain_sps = (u16)(rp - rp_prev);
                        hook_sps  = (u16)(hk - hk_prev);
                        rp_prev   = rp;
                        hk_prev   = hk;
                    }
                    t_start = now;
                    secs++;
                }
                /*  read_pos() used to be called here and must not be. It
                 *  busy-waits on the validity bit, and the filler only
                 *  advances inside a yield window -- so it can hold the
                 *  main loop for a whole frame. That stalls
                 *  hx_stream_pump(), the guard stops advancing, the core
                 *  reaches it and goes briefly silent: an audible tick,
                 *  once a second, exactly in step with this measurement.
                 *  The guard alone gives the rate, so the poll bought
                 *  nothing but the fault.  */
            }
            blanked_dec5(15, 9,  kbs);
            blanked_dec5(15, 10, (worst == 0xFFFF) ? 0 : worst);
            blanked_dec5(15, 11, burst_kbs);
            blanked_print(15, 12, (worst != 0xFFFF && worst >= TARGET_KBS)
                                  ? "PASS " : "     ");
            blanked_dec5(15, 13, secs);
            blanked_hex16(15, 14, HX_MIX_UNDERRUNS);
            blanked_hex16(15, 15, hx_music_done() ? hx_music_status : 0xFFFF);

            blanked_hex16(13, 23, load_st);
            blanked_dec6(25, 21, perf24(36));
            blanked_dec6(25, 23, perf24(39));

            /*  Deliberately not inside the `streaming` gate: the idle
             *  figure is the floor the loop never beats, and comparing it
             *  against the streaming figure is what separates "the loop is
             *  slow" from "streaming makes it slow".  */
            /*  Staggered to every 256 frames, not 32. Each blanked_dec6 does
             *  two u32 divisions, which on 816-tcc is a long-long helper
             *  call -- sixteen of them, and they are much the most expensive
             *  thing in this block. The values behind them only change when
             *  the ARM republishes, every 16 of ITS passes, so 32 frames was
             *  always far more often than they could move.
             *
             *  It is also the experiment: if the noise follows this block to
             *  every 256 frames (4.3 s) instead of every 32 (533 ms), the
             *  cause is the readout's sheer cost and not anything structural.  */
            if ((frame_count & 255) == 0) {
                blanked_dec6(9,  24, perf24(6));
                blanked_dec6(9,  25, perf24(9));
                blanked_dec6(9,  26, perf24(12));
                blanked_dec6(23, 26, perf24(15));
                blanked_dec6(23, 24, perf24(18));
                blanked_dec6(23, 25, perf24(21));
                blanked_dec6(9,  27, perf24(24));
                blanked_dec6(23, 27, perf24(27));
            }
            blanked_dec5(27, 13, win_min == 0xFFFF ? 0 : win_min);
            blanked_dec5(27, 14, HX_MIX_UNDERRUNS - ur_base);
            blanked_dec5(27, 15, yduty);
            blanked_dec5(26, 11, reqd);
            blanked_dec5(26, 12, accd);
            blanked_dec5(26, 10, hx_lag_frames);
            blanked_hex16(13, 18, HX_MIX_PLAYING);
            blanked_hex16(13, 19, HX_MIX_RENDERS);
            blanked_hex16(13, 20, HX_MIX_OUT_L);
            /*  KB off the card, and the filler's own position in the lane.
             *  Both are live numbers from the two ends of the path: if KB
             *  climbs and RDPOS does not, the ARM is feeding a lane nothing
             *  is reading; if RDPOS climbs and KB does not, the filler is
             *  running on stale lane contents.  */
            blanked_dec5(13, 21, (u16)kb_moved());
            /*  Select the channel first. $3C60 reports whichever channel
             *  $3C41 last named, and in two-lane mode that is channel 1 --
             *  so this read was not showing channel 0 at all. Selecting
             *  also invalidates the readout until the filler next passes,
             *  which is why the valid bit is polled.  */
            HX_MIX_CHSEL = 0;
            {   u16 spin = 0;
                while (!(HX_MIX_RDVALID & 1) && ++spin < 2000) { }
                blanked_hex16(13, 22, HX_MIX_RDPOS_L | (HX_MIX_RDPOS_M << 8));
                /*  NOT per selected channel, despite sitting here: these
                 *  snapshot whichever playing channel the filler last
                 *  visited (hx_audio.v:934). FSTATE's top nibble says which,
                 *  so read all three together or none of them.  */
                blanked_dec6(23, 18, perf24(45));
                blanked_dec6(25, 22, (u32)hook_sps);
            }
            /*  Stage 2's own counters, which say which END is broken.  */
            blanked_dec6(26, 19, perf24(51));
            blanked_dec6(24, 20, (u32)drain_sps);
        }
    }
    return 0;
}
