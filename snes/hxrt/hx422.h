/* ============================================================
 *  hx422.h — HX-422 runtime, the T1/T2 subset.
 *
 *  What exists so far: the signature check, the command window ping,
 *  the clock the ARM publishes, and the bus release with its first
 *  command (LOAD). Everything else in docs/api.md arrives with the task
 *  that builds the hardware under it.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#ifndef HX422_H
#define HX422_H

#include <snes/snestypes.h>

/* ---- windows in the I/O banks (bank $00, mirrored in $00-$3F) ---- */
#define HX_SIG_ADDR    0x002800   /* 'HX422', 0, rev, $A5 — FPGA fabric, always readable */
#define HX_CMD_ADDR    0x002B00   /* command block, in the firmware's snescmd BRAM */
#define HX_CLOCK_ADDR  0x002B40   /* the clock the ARM publishes once a second */

/* ---- command block ----
 *  +0 seq      the 65816 bumps this to submit
 *  +1 op       1 = PING, 2 = LOAD
 *  +2 ack      the ARM echoes seq when the command is done
 *  +3 status   the ARM: 0 = OK
 *  +4..7   PING: payload in +4..5, reply in +6..7.  LOAD: file offset
 *  +8..10  LOAD: PSRAM destination
 *  +11..13 LOAD: length
 *  +14 sentinel  BUSY while the 65816 is parked, DONE when the ARM is finished
 *  +15..17 bytes transferred (the ARM)
 *  +32..95 path, NUL terminated
 */
#define HX_OP_PING  1
#define HX_OP_LOAD  2
#define HX_BUSY     0xA5
#define HX_DONE     0x5A

/* ---- start-up ---- */
void hx_init(void);            /* run by crt0 before main */

extern u8 hx_sig_ok;           /* 1 when the signature matched */
extern u8 hx_sig[8];           /* the raw bytes, so a failure can be shown */
extern u8 hx_core_rev;         /* signature byte 6: core revision */

/* ---- command window ---- */
u16 hx_ping(u16 payload);      /* returns the ARM's reply */
extern u8 hx_cmd_status;       /* 0 = OK, 1 = timed out, 2 = the ARM reported an error */

/* ---- bus release (T2) ----
 *  hx_load parks the 65816 in WRAM while the ARM copies a file into
 *  PSRAM with the bus-seizing SD DMA, then returns once DONE is posted.
 *  Interrupts are off for the duration: the vectors live in ROM until T4.
 */
u16 hx_load(const char *path, u32 dst, u32 len);   /* 0 = OK */
/* LOAD's length is EXACT, not a maximum: ask for more than the file holds
 * and it returns 0x20 (short) having moved the whole file. To load a file
 * of unknown size, ask for more than it can be, accept 0x20, and take the
 * length from hx_file_done. One release, where open/read/close is three. */
u16 hx_release_test(void);     /* an empty release: park and return, 0 = OK */
extern u8 hx_rel_timeout;      /* 1 = the ARM never posted DONE */

/* ---- file handles (T3) ----
 *  Two slots, 0 and 1. Each call is one release, so it blocks. Paths
 *  resolve inside the folder the ROM was loaded from; a leading '/' means
 *  that folder, and "..", ".", "\" and ":" are refused (status 05).
 *  Status: 00 OK, 01 timed out, 02 unknown op, 03 bad slot, 04 slot not
 *  open, 05 bad path, 20 short (end of file or disk full), 4x FatFs error x
 *  (44 = no such file).
 */
#define HX_READ    1
#define HX_WRITE   2
#define HX_CREATE  4     /* create the file if it's missing */
#define HX_TRUNC   8     /* create it, or empty it if it exists */

u16 hx_open(u16 slot, const char *path, u16 mode);
u16 hx_read(u16 slot, u32 offset, u32 dst, u32 len);    /* file -> PSRAM, SD DMA */
u16 hx_write(u16 slot, u32 offset, u32 src, u32 len);   /* PSRAM -> file */
u16 hx_close(u16 slot);                                 /* flushes */
u32 hx_size(void);             /* file size after the last file op */
extern u32 hx_file_done;       /* bytes the last file op moved */

/* Bring-up: how far the ARM got in the last release (block +18), and
 * the bytes it reported done (+15..17, low 16 bits here). */
/* After OPEN or LOAD the ARM echoes the path it actually resolved here,
 * NUL terminated: the game's name with its own folder in front. */
#define HX_REL_PATH   ((const char *)0x002B20)
#define HX_REL_STAGE  (*(volatile u8 *)0x002B12)
#define HX_REL_DONE   (*(volatile u16 *)0x002B0F)

/* ---- vblank handler and tick counter (T4) ----
 *  On a rev 0.3+ core, hx_init copies the handler into the core's ISR
 *  block ($3000), arms the vector intercept and turns on NMI and
 *  auto-joypad. The handler then runs every vblank, releases included.
 */
void hx_wait_vblank(void);            /* waits until the next vblank has been handled */
void hx_nmi_set(void (*fn)(void));    /* the game's vblank callback, outside releases; 0 = none */
extern u16 hx_frames, hx_lag_frames;  /* waited frames, and vblanks the game missed */
extern u16 hx_pad_held[4], hx_pad_new[4];
extern s16 hx_mouse_dx[2], hx_mouse_dy[2];
extern u16 hx_mouse_buttons[2], hx_mouse_present[2];
extern u8  hx_oam[544];               /* uploaded at every waited vblank */
extern u8  hx_boot_armed;             /* 1 if the intercept was armed when the CPU last reset */

u32  hx_ticks(void);                  /* microseconds: the counter's low 32 bits */
void hx_ticks64(u32 *hi, u32 *lo);
extern u32 hx_vblank_ticks;           /* the count at the latest vblank */

/* How long the last vblank handler held the audio refill window open, in
 * microseconds (T8). On a frame the game never released, this is all the
 * PSRAM time the queue filler gets. A voice needs its sample rate divided
 * by 60 fills a frame, and a fill costs about 145 ns. */
extern u16 hx_yield_us;

/* Hold that window open for at least this many microseconds, spending the
 * game's own CPU time to do it (the spin runs from the ISR block, so PSRAM
 * stays free). 0 = take whatever the handler's own work gives. A voice at
 * 22,050 Hz needs 368 fills a frame and a fill costs about 145 ns, so
 * roughly 54 us per voice. */
extern u16 hx_audio_us;

#define HX_REG_ARMED  (*(volatile u8 *)0x003C00)
/* Sticky: something disarmed the vector intercept since it was last armed
 * -- a RESET vector fetch, or the core deciding the SNES clock had died.
 * If this is set while the game is running, the handler has stopped and
 * so has the audio refill window: the two share the condition. */
#define HX_REG_RSTARM (*(volatile u8 *)0x003C01)
/* bit 0 = the core thinks the SNES clock is dead, bit 1 = its reset
 * stretch is active. Either one makes the core ignore writes to ARMED
 * and YIELD, so a stuck one disables the handler and the audio window. */
#define HX_REG_BUSST  (*(volatile u8 *)0x003C03)
/* Bring-up: SNES CPU clock edges the core has counted, and how many times
 * it has decided the clock was gone. If EDGES does not move, the clock is
 * genuinely not reaching the FPGA; if it moves and DEADS climbs anyway,
 * the detector is wrong. */
#define HX_REG_CLKED  (*(volatile u16 *)0x003C04)
#define HX_REG_DEADS  (*(volatile u16 *)0x003C06)

u16 hx_release_hold(u16 ms);          /* bring-up: a release the ARM holds for ms */

/* ---- bump arenas in PSRAM (T9) ----
 *  The ARM holds no memory state: it copies where it is told. So the game
 *  owns the layout, and a bump arena is all that needs: a pointer that only
 *  goes up, and a mark to wind back to when a scene ends.
 *
 *      hx_arena scene;
 *      hx_arena_init(&scene, 0x200000, 0x100000);      // 1 MB at 2 MB
 *      u32 mark = hx_arena_mark(&scene);               // start of this scene
 *      hx_arena_load(&scene, "music.raw", &addr, &len);
 *      ...
 *      hx_arena_release(&scene, mark);                 // the whole scene, gone
 *
 *  Allocations are rounded up to even: PSRAM is 16 bits wide, the copy
 *  engine rounds lengths down to even, and an audio sample is two bytes, so
 *  an odd address would split every sample across two words.
 */
typedef struct { u32 base, next, end; } hx_arena;

#define HX_ARENA_FULL              0x81   /* nothing left to allocate */
#define HX_ARENA_MAYBE_TRUNCATED   0x82   /* the file filled every byte offered */

void hx_arena_init(hx_arena *a, u32 base, u32 size);
u32  hx_arena_alloc(hx_arena *a, u32 bytes);   /* 0 = no room */
u32  hx_arena_mark(hx_arena *a);
void hx_arena_release(hx_arena *a, u32 mark);
u32  hx_arena_used(hx_arena *a);
u32  hx_arena_left(hx_arena *a);

/*  Load a whole file to the top of the arena without knowing its size
 *  first, in ONE bus release rather than the three that open/size/read
 *  costs. It offers the file all the room that is left and then trims the
 *  pointer to what actually arrived, which a bump arena can do for free.
 *  Returns 0, a file status, or one of the two codes above.  */
u16  hx_arena_load(hx_arena *a, const char *path, u32 *addr_out, u32 *len_out);

/* ---- copy engine, scratch and staging (T5, core rev 0.5+) ----
 *  Spaces: PSRAM, the 2 KB scratch, and the 8 KB staging window. PSRAM
 *  addresses and lengths round down to even; the two blocks are byte
 *  addressed. Both calls block until the engine is done, and a job that
 *  touches PSRAM used to run with the 65816 parked; since rev 0.7 it
 *  shares the bus instead.
 */
#define HX_PSRAM    0
#define HX_SCRATCH  1
#define HX_STAGE    2

void hx_copy(u16 dst_space, u32 dst, u16 src_space, u32 src, u16 len);
void hx_fill(u16 dst_space, u32 dst, u16 value, u16 len);

/* Since core rev 0.7 (T6) the engine takes only PSRAM cycles the SNES is
 * not using, so these can be called at any time, with the 65816 running
 * from PSRAM: no release, no parking. It yields to the ARM's SD DMA and
 * retries whatever that interrupts.
 *
 * The _start forms return as soon as the job is running, so a frame can
 * set a copy going and do something else until hx_engine_busy() clears. */
/* hx_copy and hx_fill park the 65816 off PSRAM while the engine works,
 * since the engine takes the bus as the SD DMA does. Cycle stealing --
 * running the engine while the 65816 executes from PSRAM -- was tried at
 * core rev 0.7-0.9 and kills the CPU on this cart (docs/bringup.md).
 *
 * To overlap a copy with a card read: fill the registers with
 * hx_engine_setup, set hx_rel_copy, then call a file operation. The
 * release stub starts the copy once the CPU is parked and waits for both.
 */
void hx_engine_setup(u16 dst_space, u32 dst, u16 src_space, u32 src, u16 len);
extern u8 hx_rel_copy;
u16  hx_engine_busy(void);

/* ---- the engine's job queue (T9a) ----
 *  Post a list of copies and fills during the frame, then let the vblank
 *  handler run the whole list in one go. The point is the window: the
 *  engine may only touch PSRAM while the 65816 is provably off it, and the
 *  handler's vblank is that window. Starting jobs one at a time from the
 *  main loop spends the window on the 65816; the walker spends it on the
 *  engine.
 *
 *  Posting writes scratch, which is fabric, so it is safe at any time with
 *  the CPU running from PSRAM. Running is not, which is why there is no
 *  call here that runs a job immediately -- use hx_copy/hx_fill for that,
 *  which park the CPU properly.
 */
#define HX_JOBS_MAX 127

void hx_jobs_clear(void);                  /* drop anything posted but not run */
u16  hx_jobs_posted(void);                 /* entries waiting in the queue */
/*  The handler zeroes the count once the walk completes, so "posted" means
 *  waiting to run and a list is never run twice.  */
u16  hx_job_copy(u16 dst_space, u32 dst, u16 src_space, u32 src, u16 len);
u16  hx_job_fill(u16 dst_space, u32 dst, u16 value, u16 len);  /* 0 = queue full */
void hx_jobs_at_vblank(void);              /* run the posted list next vblank */

extern u8  hx_jobs_go;         /* 1 = a walk is pending at the next vblank */
extern u8  hx_jobs_stuck;      /* a walk never reported done */
extern u16 hx_jobs_us;         /* what the last walk cost the refill window */

/* Bring-up counters in the core: PSRAM accesses the engine has completed,
 * and accesses the SD DMA interrupted (both wrap at 16 bits). */
#define HX_ENG_ACCESSES (*(volatile u16 *)0x003C1C)
#define HX_ENG_ABORTS   (*(volatile u16 *)0x003C1E)
extern u8 hx_eng_stuck;        /* 1 = a job never reported finished */

/* The 65816 can read and write both blocks directly, at any time,
 * including during a release: they are fabric, not PSRAM. */
#define HX_SCRATCH_MEM  ((volatile u8 *)0x003400)   /* 2 KB */
/* Staging is 16 KB in two banks of 8 KB: $30:6000-7FFF is offsets 0-8191
 * and $31:6000-7FFF is 8192-16383. Two banks because a single DMA cannot
 * cross a bank boundary, so a bank is the natural unit for one armed
 * channel. The engine sees one flat space and may copy across the join;
 * a DMA may not, so hx_stage_upload clamps a transfer to its own bank and
 * counts it in hx_stage_over. Lay data out in VRAM order and a whole bank
 * goes up as one transfer with one $2116 write. */
#define HX_STAGE_MEM    ((volatile u8 *)0x306000)   /* offsets 0-8191   */
#define HX_STAGE_MEM1   ((volatile u8 *)0x316000)   /* offsets 8192-... */
#define HX_STAGE_SIZE   16384
#define HX_STAGE_BANK   8192
extern u16 hx_stage_over;      /* staged uploads clamped at a bank edge */

/* DMAs len bytes from the staging window into VRAM at the next vblank,
 * release or no release. Uses DMA channel 0 (the handler's OAM upload
 * uses channel 7); a game's own HDMA must leave both alone. */
void hx_stage_upload(u16 vram_word, u16 stage_off, u16 len);

/* ---- audio output (T7, core rev 0.11+) ----
 *  The console keeps its audio output muted, cartridge audio included,
 *  until the APU's DSP is brought up. hx_apu_init uploads a tiny SPC
 *  program that unmutes it and then idles; nothing else uses the APU.
 *  It blocks until the APU answers, so call it once at start-up.
 */
void hx_apu_init(void);

/*  The tone generator feeding the DAC. Frequency = inc * 187500 / 65536,
 *  so 154 is about 440 Hz. The two channels take separate increments, so
 *  a different note each side proves the stereo wiring. */
#define HX_DAC_CTRL   (*(volatile u8 *)0x003C20)   /* b0 on, b1 triangle */
#define HX_DAC_VOL    (*(volatile u8 *)0x003C21)
#define HX_DAC_INC_L  (*(volatile u16 *)0x003C22)
#define HX_DAC_INC_R  (*(volatile u16 *)0x003C24)  /* 0 = same as left */
#define HX_DAC_CHAN   (*(volatile u8 *)0x003C26)   /* b0 left, b1 right */

/* ---- the mixer: sixteen voices from PSRAM (T8, core rev 0.12+) ----
 *  A voice plays 16-bit signed mono samples from a PSRAM span. The core
 *  keeps a queue per channel in block RAM and refills it from PSRAM while
 *  the 65816 is parked -- during a release, and during the vblank handler,
 *  which runs from fabric. Nothing here blocks or needs a release of its
 *  own: these are fabric registers, writable at any time, a release
 *  included.
 *
 *  Channels 0 and 1 have queues twice as deep and are meant for the two
 *  stream lanes (T9). Channels 2-15 are the one-shot voices.
 *
 *  hx_voice_play takes a rate in Hz and works out the step. Volume and
 *  pan are 0-255, 255 being unity; a hard pan is 255/0. The voice stops
 *  by itself at the end of its span.
 */
#define HX_MIX_RATE   46875u                  /* the mixer's frame rate */

void hx_audio_reset(void);                    /* silence everything, first */
void hx_mix_enable(u16 on);                   /* the mixer feeds the DAC */
void hx_mix_headroom(u16 shift);              /* divides the sum; 2 by default */
void hx_voice_play(u16 ch, u32 addr, u32 samples, u16 rate_hz,
                   u16 vol, u16 pan_l, u16 pan_r);
void hx_voice_stop(u16 ch);

/*  How many voices may sound at once, 1 to 16.  The filler is shared, so
 *  asking for more than the refill window carries does not spoil the extra
 *  voice -- it spoils all of them at once.  Capping trades the voice you
 *  could not afford for the ones you can.  hx_mix_drops() counts the starts
 *  that were turned away, which is how the number gets tuned on real frames.  */
void hx_mix_max_voices(u16 n);
u16  hx_mix_drops(void);

/*  Set the cap from a measured refill window.  A 22,050 Hz voice costs about
 *  58 us of window; pass hx_yield_us (or a smaller number, to leave margin)
 *  and take back the cap that fits.  */
u16  hx_mix_autocap(u16 window_us);
void hx_voice_mix(u16 ch, u16 vol, u16 pan_l, u16 pan_r);  /* while playing */
u16  hx_voice_playing(u16 ch);

/* Bring-up counters in the core. Underruns are the number that matters:
 * a queue the filler failed to keep ahead of the mixer. Anything but 0
 * under a normal game loop means the refill windows are too small. */
#define HX_MIX_UNDERRUNS (*(volatile u16 *)0x003C44)
#define HX_MIX_ACCESSES  (*(volatile u16 *)0x003C46)
#define HX_MIX_PLAYING   (*(volatile u16 *)0x003C48)

/* Bring-up: what the queue filler is thinking. It stops fetching either
 * because the span is finished or because it believes the queue is full,
 * and those are the two pointers it subtracts. REQS counts the times it
 * actually asked PSRAM for a sample, which separates "never asked" from
 * "asked and got nothing". YIELD_US is microseconds of yield as the CORE
 * saw it, not as the handler measured its own instants. */
#define HX_MIX_REQS      (*(volatile u16 *)0x003C50)
#define HX_MIX_POS       (*(volatile u16 *)0x003C52)
#define HX_MIX_DRAIN     (*(volatile u16 *)0x003C54)
#define HX_MIX_FSTATE    (*(volatile u8  *)0x003C56)
#define HX_MIX_YIELD_US  (*(volatile u16 *)0x003C58)
#define HX_MIX_MAXCH     (*(volatile u8  *)0x003C57)
#define HX_MIX_DROPS     (*(volatile u16 *)0x003C5E)

/*  The underrun guard, channels 0-3 (the stream lanes). The ARM publishes
 *  how many samples it has written into the channel's ring, absolute and
 *  ever-increasing; the filler never reads past it. Select the channel
 *  with HX_MIX_CHSEL first, then write low, mid, high -- the high byte
 *  commits. A ring with no guard written is unguarded, which is what a
 *  game-resident loop wants.  */
/*  A streamed voice: segment 0 is a head the game loaded into PSRAM,
 *  segment 1 is a ring the ARM fills. The core hands over at the seam
 *  with no software in the loop, so it never waits on the card.
 *
 *  ring_len must be a POWER OF TWO in samples -- the wrap is a mask, and
 *  that is what lets the core count absolute samples through the ring so
 *  it can compare them with the guard. Any other size reads back at the
 *  wrong offsets without complaining.
 *
 *  hx_stream_guard is only honoured for channels 0-3, the stream lanes.  */
void hx_stream_setup(u16 ch, u32 head, u32 head_len,
                     u32 ring, u32 ring_len, u16 rate_hz,
                     u16 vol, u16 pan_l, u16 pan_r);
void hx_stream_guard(u16 ch, u32 written);

/*  A streamed voice with no head, for when the ring is already filling.
 *  Starting one on an EMPTY ring deadlocks -- the deferred start waits for
 *  four queued samples and the guard will not let the filler fetch any
 *  until the writer has published -- so let the ARM fill first.  */
void hx_stream_ring_only(u16 ch, u32 ring, u32 ring_samples, u16 rate_hz,
                         u16 vol, u16 pan_l, u16 pan_r);

/*  ---- a voice fed from an FPGA stream lane (T9 rework) ----
 *
 *  What replaces hx_stream_setup for anything streamed off the card. The
 *  ARM fills the lane over SPI from its own SRAM ring, and the filler is
 *  bounded by the lane's write pointer in hardware -- so there is no guard
 *  to arm, nothing to publish, and no hx_stream_pump to call once a frame.
 *
 *  `lane` is 0 or 1. Two lanes, because each needs a 12 KB ring in ARM
 *  SRAM behind it and only two of those fit; a lane with no ring cannot be
 *  fed, since the MCU write path is its only writer.
 *
 *  An empty lane plays silence, so starting before the ARM has filled
 *  anything is safe -- which it was not with the old ring.  */
void hx_stream_lane(u16 ch, u16 lane, u16 rate_hz,
                    u16 vol, u16 pan_l, u16 pan_r);

/*  The same, with a primed head in PSRAM played first. Use this for
 *  anything that has to be audible the instant it is triggered.
 *
 *  SIZE IT AT 250 ms -- 11,025 samples, 22,050 bytes at 44.1 kHz.
 *
 *  Not the 11.8 ms the cold start measured. That figure came off one
 *  nearly-new card, read-only and unfragmented, which is close to the BEST
 *  case rather than a bound: a card that pauses for internal housekeeping
 *  can take over 100 ms, and nothing in the design gets to find out which
 *  card it is running on. The head is the only buffer covering that window,
 *  because the ARM ring starts a stream EMPTY -- its 204 ms protects the
 *  sustained case and does nothing for the first note.
 *
 *  It is also the cheap buffer of the three. 22 KB per cue of 16 MB PSRAM,
 *  against 22 M9K per lane if the FPGA side were asked for the same 250 ms,
 *  which cannot be had at all: two lanes would want 44 of the 56 M9K and
 *  the core already uses 46. The FPGA lane only ever has to cover the
 *  SERVICE interval, now about 0.3 ms, so its 23 ms is already 75x over.
 *
 *  What scales is the number of cues, not the size of one: 22 KB each means
 *  100 voice lines is 2.2 MB. Music can take a shorter head -- a few ms of
 *  silence at a track change is inaudible -- so spend the 250 ms on the
 *  cues that have to be instant.
 *
 *  head_len is in SAMPLES. The streamed body must start where the head
 *  ends, or the head's audio plays twice.  */
void hx_stream_lane_head(u16 ch, u32 head, u32 head_len, u16 lane,
                         u16 rate_hz, u16 vol, u16 pan_l, u16 pan_r);

/* ---- the stream command block, $2B50 (T9) ----
 *  Posted, not called: the 65816 fills the block, bumps the sequence and
 *  carries on. Starting a stream needs no bus release, because nothing has
 *  to move before the game can continue -- the head is already in PSRAM and
 *  the ARM has the whole of the head's duration to open the file.
 *
 *  The ring size travels as a LOG2 in one byte rather than as a count in
 *  three, which it can because the core wraps a ring by mask and so demands
 *  a power of two anyway. That is what makes the whole request fit in the
 *  80 bytes left in the snescmd window.
 */
#define HX_STRM_SEQ    (*(volatile u8  *)0x002B50)
#define HX_STRM_OP     (*(volatile u8  *)0x002B51)
#define HX_STRM_ACK    (*(volatile u8  *)0x002B52)
#define HX_STRM_STATUS (*(volatile u8  *)0x002B53)
#define HX_STRM_SLOT   (*(volatile u8  *)0x002B54)
#define HX_STRM_CHAN   (*(volatile u8  *)0x002B55)
#define HX_STRM_FLAGS  (*(volatile u8  *)0x002B56)   /* bit0 = loop the file */
#define HX_STRM_PRIO   (*(volatile u8  *)0x002B57)   /* 0..3; FMV above music */
#define HX_STRM_RLOG2  (*(volatile u8  *)0x002B58)   /* ring samples = 1 << this */
#define HX_STRM_RBASE  ((volatile u8  *)0x002B59)    /* 24-bit, little endian */
#define HX_STRM_DOFF   ((volatile u8  *)0x002B5C)
#define HX_STRM_DLEN   ((volatile u8  *)0x002B5F)
#define HX_STRM_LOOP   ((volatile u8  *)0x002B62)
#define HX_STRM_SPAN   (*(volatile u16 *)0x002B65)
#define HX_STRM_STRIDE (*(volatile u16 *)0x002B67)
#define HX_STRM_PATH   ((volatile char *)0x002B70)   /* NUL terminated, 48 bytes */

#define HX_STRM_START  1
#define HX_STRM_STOP   2
#define HX_STRM_ALLOFF 3

/*  Start a stream filling the ring behind `chan`. The game has already put
 *  the head in PSRAM and set the voice up with hx_stream_setup; this tells
 *  the ARM to keep the ring behind it full.
 *
 *  ring_base and ring_log2 are IGNORED since the T9 rework: the ring is
 *  12 KB of ARM SRAM, owned by the firmware, and the 65816 has no business
 *  knowing where it is. They stay in the signature so an older ROM still
 *  links and starts a stream. Point the voice at a lane with
 *  hx_stream_lane instead of at a ring with hx_stream_setup.
 *
 *  span and stride describe interleave:
 *  pass span 0 for a contiguous mono file, or span = block and
 *  stride = 2*block for one side of a block-interleaved stereo pair, with
 *  data_off pointing at that side's first block.
 *
 *  loop_bytes is where to go back to at the end, which is what gives a track
 *  an intro: the ARM simply carries on writing into the same ring, so the
 *  core never sees a seam. Pass 0 to loop the whole thing.
 *
 *  Returns at once. hx_music_done() says whether the ARM has picked it up.  */
void hx_music(u16 slot, u16 chan, const char *path,
              u32 data_off, u32 data_bytes, u32 loop_bytes,
              u32 ring_base, u16 ring_log2,
              u16 span, u16 stride, u16 looping, u16 prio);

void hx_music_stop(u16 slot);
void hx_music_stop_all(void);

/*  0 while the ARM has not acknowledged, 1 once it has. The status byte is
 *  then the arbiter's own return: 0 is good, negative values are the
 *  constraint it refused on (a ring that is not a power of two, a ring too
 *  small for two chunks, a loop point past the data).  */
u16  hx_music_done(void);
extern u8 hx_music_status;

/* ---- the stream relay, $2BA0 (T9) ----
 *  The ARM cannot reach the audio registers. hx_audio is wired to the SNES
 *  bus only -- there is no MCU port into it -- so the ARM can neither write
 *  the underrun guard at $3C5A nor read the filler position at $3C60, which
 *  are the two things its arbiter needs.
 *
 *  Rather than add an MCU port to the audio block, which costs logic in a
 *  core already at 57%, the 65816 brokers it. That also fits the division
 *  of labour everywhere else here: the 65816 owns memory and policy, the
 *  ARM holds no state. Both sides can reach the snescmd BRAM, so it is the
 *  mailbox, and hx_stream_pump() moves values across once a frame.
 *
 *  The cost is a frame of latency each way. The guard reaches the core up
 *  to 16.7 ms late, so the core is held slightly further back than it needs
 *  to be; the position reaches the ARM up to 16.7 ms stale, so it refills
 *  slightly conservatively. Against a ring holding seconds of audio neither
 *  matters.
 *
 *  Per channel, at $2BA0 + chan*8:
 *      +0..2  guard: samples written, ARM -> 65816
 *      +3     sequence, bumped before and after the write: odd means a
 *             write is in flight and the value must not be trusted yet
 *      +4..6  filler position, 65816 -> ARM
 */
#define HX_RELAY_BASE  0x002BA0
#define HX_RELAY(ch)   ((volatile u8 *)(HX_RELAY_BASE + (ch) * 8))

/*  Move the guard and the position across, for every channel that has a
 *  stream running. Call once a frame from the main loop.
 *
 *  It touches ONLY channels with a live stream. Writing the guard for a
 *  channel that has none would arm its guard, and an armed guard with
 *  nothing publishing to it stops that channel's ring dead -- which would
 *  silence a resident loop sharing the channel.  */
void hx_stream_pump(void);

/*  Music resident in PSRAM: an intro played once, then a body repeating for
 *  ever, both joins seamless and neither the 65816 nor the ARM involved.
 *  body_len may be ANY length -- unlike a streamed ring, which wraps by mask
 *  and must be a power of two. Pass intro_len 0 for a body with no intro.
 *
 *  Use this for a short loop small enough to keep resident; use
 *  hx_stream_setup for anything streamed from the card, where the ARM makes
 *  the intro-to-loop handover by simply carrying on writing into the ring.  */
void hx_music_loop(u16 ch, u32 intro, u32 intro_len,
                   u32 body, u32 body_len, u16 rate_hz,
                   u16 vol, u16 pan_l, u16 pan_r);
void hx_stream_stop(u16 ch);

#define HX_MIX_CHSEL     (*(volatile u8  *)0x003C41)
#define HX_MIX_RDPOS_L   (*(volatile u8  *)0x003C60)
#define HX_MIX_RDPOS_M   (*(volatile u8  *)0x003C61)
#define HX_MIX_RDPOS_H   (*(volatile u8  *)0x003C62)
#define HX_MIX_RDVALID   (*(volatile u8  *)0x003C63)
#define HX_MIX_GUARD_L   (*(volatile u8  *)0x003C5A)
#define HX_MIX_GUARD_M   (*(volatile u8  *)0x003C5B)
#define HX_MIX_GUARD_H   (*(volatile u8  *)0x003C5C)
/* The step held for the selected channel, read back from the core: the
 * top half of the 32-bit fraction, so 22,050 Hz reads about 786B. */
#define HX_MIX_STEP      (*(volatile u16 *)0x003C38)

/* The last frame the mixer produced, and how many it has produced. They
 * tell silences apart: no fills means the filler never got a window, no
 * renders means the DAC's tick never arrived, and renders with a flat
 * output means the mixer has nothing to play. */
#define HX_MIX_OUT_L     (*(volatile u16 *)0x003C4A)
#define HX_MIX_OUT_R     (*(volatile u16 *)0x003C4C)
#define HX_MIX_RENDERS   (*(volatile u16 *)0x003C4E)

/* ---- clock, published once a second ---- */
void hx_time_poll(void);

extern u8  hx_time_valid;      /* 0 when the RTC has never been set */
extern u16 hx_time_year;
extern u8  hx_time_month, hx_time_day, hx_time_wday;
extern u8  hx_time_hour, hx_time_min, hx_time_sec;

/* ---- text output (hxrt/text.asm) ---- */
void tm_setup(void);                          /* call in forced blank */
void tm_screen_on(void);
void tm_print(u16 x, u16 y, const char *s);
void tm_hex8(u16 x, u16 y, u16 value);        /* two hex digits */
void tm_hex16(u16 x, u16 y, u16 value);       /* four hex digits */
void tm_dec2(u16 x, u16 y, u16 value);        /* two decimal digits, zero padded */

#endif /* HX422_H */
