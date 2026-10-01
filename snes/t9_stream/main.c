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

#define REG_INIDISP (*(volatile u8 *)0x002100)
#define REG_JOY1    (*(volatile u16 *)0x004218)

/*  PSRAM layout. The ROM image lives low, so everything here sits well
 *  above it. The ring must be a power of two in SAMPLES: 32,768 samples is
 *  64 KB, about 1.5 s at 22,050 Hz, which is far more slack than the
 *  arbiter needs and leaves the measurement unaffected by ring size.  */
#define ARENA_BASE  0x200000UL
#define ARENA_SIZE  0x100000UL
#define RING_LOG2   15
#define RING_SAMPLES (1UL << RING_LOG2)
#define HEAD_SAMPLES 5512UL            /* a quarter second at 22,050 Hz */
#define SND_RATE     22050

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

static u16 verify_psram(u32 at, u8 want) {
    u16 i, bad = 0;
    for (i = 0; i < JOB_LEN; i++) HX_SCRATCH_MEM[i] = 0xEE;
    hx_copy(HX_SCRATCH, 0UL, HX_PSRAM, at, JOB_LEN);
    for (i = 0; i < JOB_LEN; i++) if (HX_SCRATCH_MEM[i] != want) bad++;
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

int main(void) {
    u16 pressed, raw, raw_prev = 0;
    u16 a_bad = 0, j_bad = 0, s_bad = 0;
    u16 streaming = 0;
    u32 head_addr, ring_addr, music_bytes = 0;
    u32 t_start = 0, pos_prev = 0;
    u16 kbs = 0, secs = 0;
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
    tm_print(1, 8,  "THROUGHPUT");
    tm_print(1, 9,  "  KB/S");
    tm_print(1, 10, "  SECONDS");
    tm_print(1, 11, "  RING POS");
    tm_print(1, 12, "  UNDERRUNS");
    tm_print(1, 13, "  ARM STATUS");
    tm_print(1, 15, "A START  B STOP  X RECHECK");

    /* ---- the stream's memory, from the arena the checks just validated ---- */
    hx_arena_init(&arena, ARENA_BASE, ARENA_SIZE);
    ring_addr = hx_arena_alloc(&arena, RING_SAMPLES * 2);
    head_addr = hx_arena_alloc(&arena, HEAD_SAMPLES * 2);

    tm_screen_on();

    for (;;) {
        hx_wait_vblank();
        raw      = REG_JOY1;
        pressed  = raw & ~raw_prev;
        raw_prev = raw;

        if (pressed & PAD_X) {
            a_bad = check_arena();
            j_bad = check_jobs();
            s_bad = check_staging();
        }

        if ((pressed & PAD_A) && !streaming) {
            /*  The head first, as an ordinary file read, so the voice has
             *  something to play while the ARM opens the file.  */
            if (hx_load(MUSIC_PATH, head_addr, HEAD_SAMPLES * 2) <= 0x20) {
                music_bytes = hx_file_done;
                hx_stream_setup(0, head_addr, HEAD_SAMPLES,
                                ring_addr, RING_SAMPLES, SND_RATE,
                                0xFF, 0xFF, 0xFF);
                hx_music(0, 0, MUSIC_PATH,
                         HEAD_SAMPLES * 2, 0x400000UL, 0,
                         ring_addr, RING_LOG2, 0, 0, 1, 0);
                streaming = 1;
                t_start   = hx_ticks();
                pos_prev  = 0;
                secs = 0; kbs = 0;
            }
        }
        if ((pressed & PAD_B) && streaming) {
            hx_music_stop(0);
            hx_stream_stop(0);
            streaming = 0;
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

        frame_count++;
        if ((frame_count & 31) == 0) {
            blanked_hex16(10, 4, a_bad);
            blanked_print(16, 4, a_bad ? "FAIL" : "OK  ");
            blanked_hex16(10, 5, j_bad);
            blanked_print(16, 5, j_bad ? "FAIL" : "OK  ");
            blanked_hex16(10, 6, s_bad);
            blanked_print(16, 6, s_bad ? "FAIL" : "OK  ");

            if (streaming) {
                /*  KB/s from the ring position, which counts samples the
                 *  core has actually consumed -- so this measures what the
                 *  bounce path really delivered, not what was asked for.  */
                u32 now = hx_ticks();
                u32 el  = now - t_start;
                if (el >= 1000000UL) {
                    u32 pos = (u32)HX_MIX_RDPOS_L
                            | ((u32)HX_MIX_RDPOS_M << 8)
                            | ((u32)HX_MIX_RDPOS_H << 16);
                    u32 d   = (pos - pos_prev) * 2UL;      /* bytes */
                    kbs      = (u16)(d >> 10);
                    pos_prev = pos;
                    t_start  = now;
                    secs++;
                }
            }
            blanked_dec5(12, 9,  kbs);
            blanked_dec5(12, 10, secs);
            blanked_hex16(12, 11, (u16)pos_prev);
            blanked_hex16(12, 12, HX_MIX_UNDERRUNS);
            blanked_hex16(12, 13, hx_music_done() ? hx_music_status : 0xFFFF);
        }
    }
    return 0;
}
