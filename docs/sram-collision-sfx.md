# Cart SRAM for collision and audio; PSRAM sound effects; the frame routine

Status: **design, agreed with John 2026-10-22; the frame reshaped into three calls 2026-10-23.**
Step 1 (the mover) is built and cart-passed (core rev 0.38); step 2 (the frame calls and the data
region) is built and cart-passed (core rev 0.39). Step 3a (PSRAM sound effects) was built and
cart-passed (core rev 0.42), then **dropped by John on 2026-10-24** in favour of resident sounds
kept in PSRAM and restored after an FMV (rev 0.43; step 3 below). It comes before the metatile
fetcher.

**Read the rest with that in mind:** what follows about heads, rings and the feeder is the
design as it was built for revs 0.40-0.42, kept for the record (commit `f722149` has the code).

## The idea

Today the second bus's 512 KB SRAM holds everything the FPGA's engines read: the music and voice
stream rings, the SFX bank, and whatever the game loads for the actor engine (its collision masks)
into the same stack-allocated region (`hx_bank.h`). PSRAM, 8 MB, holds the game and nothing the
engines touch, because nothing in the FPGA may read PSRAM while the 65816 runs from it.

The change:

- **The SRAM becomes the engines' working memory, with a fixed layout:** the stream rings, small
  per-voice SFX rings, and one region for collision masks and other engine data. Everything in that
  region is loaded **by pointer**, from PSRAM or from a seeked position in an SD file, and the
  actor table already refers to masks by a 24-bit SRAM pointer, so masks can come and go per area.
- **Sound effects live in PSRAM,** loaded once, as many as the game wants, **each with a short
  head in the SRAM** (John, 2026-10-22), so a play starts at once: the mixer plays the head while
  the feeder brings the rest from PSRAM into the voice's SRAM ring a frame at a time.
- **A short release at the start of each frame, when something needs it.** PSRAM is only the
  FPGA's while the 65816 is off it, so everything that reads PSRAM goes there together: the
  mover's audio refills and copies, and later the metatile fetcher (it reads the PSRAM metatile
  map). Under 1 ms of the logic's time.

## The frame

Three calls, with options (John, 2026-10-23). The actors are moved to their new places at the end
of a frame; everything the next frame's logic reads (collision results, fetched metatiles)
describes those locked-in places.

```
 vblank            NMI: OAM from the actor engine (or hx_oam), the frame count, the pads
 hx_frame_begin()  the PSRAM work, in one short release (only if there is some):
                     - the mover: the SFX voices' refills (step 3), then queued copies,
                       up to the frame's budget (4 KB by default, ~310 us)
                     - the metatile fetcher, if on (later): the tiles under the actors
                   then the APU ports, and last frame's collision results latched
 logic             the game's frame: reads the results, moves the actors
 hx_frame_end()    GO, asynchronous: the engine copies the table, sorts, draws OAM,
                   then collides if collision is on (0.4-13 ms, through the vblank wait
                   and the NMI); the results are for the next frame's logic
 hx_wait_vblank()
```

- **Collision runs at the end, needs no release,** and is optional. The actor engine reads only
  the SRAM, so it runs alongside the vblank wait. `hx_collide(0)` sets `$3C21` bit 2 (core rev
  0.39): every collide byte is read as 0, GO only draws, and the results still come, with no
  contacts. Per actor it's already there: a collide byte (slot byte 9) of 0 pairs with nothing.
- **`hx_frame_begin` returns `HX_FB_RESULTS`** when the last GO's collision finished and its
  results are now latched in `HX_AE_RES`. A collide still running (many actors) leaves the last
  latched results in place and the bit clear, so the logic never reads half-written results.
- **`hx_frame_end` waits for the engine to be idle,** since GO is ignored while busy. It comes
  just before the vblank wait, so the wait costs nothing unless the collide overran a frame.
- **No PSRAM work: no release.** `hx_frame_begin` then only writes the APU ports and latches the
  results. A game that doesn't use PSRAM SFX or copies pays nothing.
- **A lag frame** (logic over budget) skips one release: the SFX rings hold several frames for that
  (below). Two in a row may underrun a voice, which the mixer counts and plays as silence.

## The SRAM map

| Address | Size | Holds |
|---|---|---|
| `$00000` | 80 KB | music head (as now) |
| `$14000` | 80 KB | music ring, lane 0 (as now) |
| `$28000` | 20 KB | voice ring, lane 1 (as now) |
| `$2D000` | 48 KB | **SFX rings:** 12 voices x 4 KB |
| `$39000-$7FFFF` | 284 KB | **the data region:** the SFX heads, collision masks and other engine data, loaded by pointer |

- 4 KB a voice holds 5+ frames of any format below; all-ADPCM games could shrink it to 1 KB
  (`$30000` up becomes data: 320 KB).
- **The SFX heads** come out of the data region as the sounds are loaded, so they are as dynamic as
  the masks. A head is ~2 frames of its sound (below): 100 sounds of mixed quality are under
  100 KB, leaving **~184 KB for masks** (~220 KB with 1 KB ADPCM rings).
- 184 KB is ~350 64x64 mask frames, ~1,350 32x32, ~4,600 16x16 (8-byte header each; the engine's
  2x2-cell mode stores a mask in a quarter). It's the current area's working set, not the game's.
- **FMV:** a clip's ring (326 KB for 200, 345 KB for 192hq, from `$28000`) still covers the voice
  ring, the SFX rings and the data region. The player already empties the bank; with this design it
  also stops the PSRAM voices, and the game reloads its masks after the clip. (Collision under a
  playing 200 clip would need a smaller FMV ring: not planned.)
- The data region keeps the stack allocator the SFX bank has now (`hx_bank_reset/mark/release`),
  renamed for what it holds.

## The mover (FPGA)

One small engine, **PSRAM -> SRAM**, straight through: it reads a PSRAM word and writes its two
bytes into the SRAM as one more `hx_sram2` client. No block-RAM window (unlike the staging copier
removed at rev 0.37), so no M9K beyond a small job table.

- **Rate, measured on the cart (rev 0.38, 2026-10-23, `hx422_mv1.sfc`):** 13.15-13.71 MB/s at
  access length 5, and **13.17 MB/s with all 16 mixer voices reading 16-bit stereo** (the mixer's
  heaviest load): **~3.9 KB in 300 us.** The estimate was ~11 MB/s (~3.3 KB). The bench, at the
  SRAM model's floor of 6 and with a lighter mixer, gives 10.2 MB/s. The SRAM sets the pace: PSRAM
  reads, 16 bits at a time, run faster.
- **It runs only in a release,** started by the 65816's WRAM routine with a register write and
  polled for done, no ARM round trip (the ARM's release handshake costs a pass of its main loop).
  The MCU keeps priority on PSRAM, as it did over the copier; an SD DMA into PSRAM only happens in
  the ARM's own releases, never in this one.
- **Registers at `$3C10-$3C1F`** (the copier's old page), as built at rev 0.38: one job at a time.
  `+0..2` PSRAM source (bit 0 ignored), `+3..5` SRAM destination (19 bits), `+6..7` length (bit 0
  ignored; 0 moves nothing), `+8` W bit 0 start (ignored while busy) / R bit 0 busy, `+9` retries
  (SD DMA cut-ins), `+A..B` bytes moved, `+C..F` 96 MHz clocks the last job took. A two-word
  read-ahead buffer, no M9K. On the bus it's the client after the mixer and the lone FIFO byte
  (the copier's old slot). Runtime: `hx_move(src, dst, len)` (`hxrt/mover.asm`), which parks the
  65816 in a 40-byte WRAM routine until done.
- **Jobs (step 3):** a small table (one M9K) of the SFX voices' refill entries, which it works out
  itself, then any queued loads `{PSRAM source, SRAM destination, length}`.

### The SFX feeder (part of the mover)

A PSRAM sound effect plays the way the music lane does now: **a head, then a ring.** The mixer's
stream voices already work like that (W1 the head length; the ring slot is
`(i - head_len) mod size`), so the sound's head in the SRAM plays from the moment it's keyed on,
and the ring takes over where the head ends.

For each PSRAM-fed voice the feeder keeps: the PSRAM source (the sound's byte just after its
head) and bytes left, the voice's ring, and a write index. At each release it copies
`min(ring space, bytes left)` into the ring and publishes the new write index, so the mixer never
reads past what has arrived.

- **The head covers the wait for the first refill:** up to a frame if the play lands just after a
  release, plus a lag frame, so **~2 frames of audio:** ~370 B for 4-bit ADPCM at 22 kHz, ~735 B
  for 8-bit, ~1.5 KB for 16-bit, ~2.9 KB for 16-bit at 44.1 kHz.
- **A sound no longer than its head is resident** and never touches PSRAM or the feeder: a plain
  one-shot from the SRAM, as today's effects are.
- **The mixer reads the rings with a per-voice guard** instead of a per-lane one: the write index
  lives in **voice word W7** (unused today), written by the feeder, compared like `lane_wr` in
  `mix_ref.c`. An underrun plays silence and counts. That's the mixer's only change, and
  `mix_ref.c` gets it first, as the specification.

### What a 300 us release feeds (mono, 22 kHz; halve the voices at 44.1 kHz)

| Format | Per voice per frame | Voices |
|---|---|---|
| 4-bit IMA ADPCM (the mixer decodes it, rev 0.30) | ~185 B | 12 (in ~170 us) |
| 8-bit PCM | ~370 B | ~10 |
| 16-bit PCM | ~735 B | ~5 |

(At the measured 13.17 MB/s.)

ADPCM is the recommendation for sound effects. The asset tool (`tools/audio-loudness.ps1`) already
keeps a WAV's codec; a `-Kind sfx` option to convert to IMA ADPCM would make it the default.

## The API (C)

```c
/* ---- the frame ---- */
u16  hx_frame_begin(void);        /* the PSRAM work, APU ports, results latch: HX_FB_RESULTS / PENDING / STUCK */
void hx_frame_end(void);          /* GO: sort, OAM, then collide (if on); asynchronous */
void hx_frame_budget(u16 bytes);  /* copy bytes per hx_frame_begin; 0 = 4 KB */
void hx_apu_cmd(u16 port, u16 val);   /* the latest value per port, written by hx_frame_begin */

/* ---- the data region: the 65816 places everything ---- */
#define HX_DATA_BASE  0x39000UL                             /* the region the game manages */
#define HX_DATA_END   0x80000UL                             /* (exclusive): the rings sit below */
u16  hx_data_load(const char *path, u32 offset, u32 len, u32 sram_dst);  /* SD file -> SRAM now (LOAD2) */
u16  hx_data_copy(u32 psram_src, u32 sram_dst, u16 len);    /* queued (8 deep) for hx_frame_begin; 0 = full */
u16  hx_data_pending(void);                                 /* copies not done yet */
void hx_data_flush(void);                                   /* all of them now: a level load */
u32  hx_data_alloc(u16 len);                                /* optional: the stack (hx_bank_*), 0 = full */
u32  hx_data_mark(void); void hx_data_release(u32 mark); void hx_data_reset(void);

/* ---- collision ---- */
#define hx_actor_mask(actor, frame) ...    /* an actor's frame descriptor (bytes 4-6 of its slot) */
void hx_collide(u16 on);                    /* off: GO draws OAM only ($3C21 bit 2, new) */

/* ---- sound effects from PSRAM ---- */
typedef struct { u32 at, len, head; u16 head_len, rate, fmt, align; } hx_psfx;
typedef struct { u32 len; u16 head_len, rate, fmt, align, resident; } hx_psfx_info_t;
u16  hx_psfx_info(const char *path, hx_psfx_info_t *i);    /* sizes from the WAV header (WAVINFO), no load */
u16  hx_psfx_head_bytes(u16 fmt, u16 rate, u16 align);     /* the same head size, without the card */
u16  hx_psfx_load(const char *path, u32 psram_dst, u32 head_dst, hx_psfx *s);   /* where the game says */
u16  hx_psfx_play(const hx_psfx *s, u16 gain, s16 pan);    /* a free PSRAM voice, or 0 */
void hx_psfx_stop(u16 voice);
```

- `hx_data_copy` queues: the copy happens in the next `hx_frame_begin()`'s release, after the SFX
  refills, up to the frame's budget; bigger copies take several frames, or one longer release when
  the game asks (`hx_data_flush()`, for a level load).
- **The 65816 manages the arenas** (John, 2026-10-22): every load takes the destination the game
  chose, and nothing in the runtime allocates on its own. The stack allocator stays as an optional
  helper. The only rule: the game's allocations stay inside `HX_DATA_BASE`-`HX_DATA_END`; the
  stream and SFX rings below are the runtime's.
- **Sizes come first, so the game can place things.** `hx_psfx_info` reads the WAV header only
  (WAVINFO, no release) and gives the PSRAM length and the head length; `resident` is set when the
  whole sound fits its head (it then needs no PSRAM space and no feeder). The head is ~2 frames of
  the sound rounded up to a whole ADPCM block, so the feeder always continues at a block start; that
  makes it a pure function of format, rate and block size, so `hx_psfx_head_bytes` gives it with no
  card access. The asset tool can also emit a manifest (a C header of every sound's PSRAM and head
  sizes, and every mask set's size) for arenas planned at build time.
- `hx_psfx_load` puts the whole sound in PSRAM at `psram_dst` (LOAD, one release) and its head at
  `head_dst` in the data region (LOAD2, no release). Loading 100 is part of an area load, like the
  masks.
- Masks are made by the asset tool as now (frame descriptors); the game loads a set and points its
  actors at them, frame by frame, with `hx_actor_mask`.
- Resident SFX in the SRAM (`hx_sfx_load` / the bank) stay, for games that don't want the release.

## What it changes

| Part | Change |
|---|---|
| FPGA | the mover (rev 0.38, with a job port at 0.42); the mixer's per-voice guard on W7 (0.40), sound handles (0.41) and the feed pass (0.42); the actor engine's no-collision option bit (rev 0.39) |
| `mix_ref.c` | the per-voice guard, first; the mixer stays bit-exact to it |
| Runtime | `hx_frame_begin` / `hx_frame_end`, the APU ports, `hx_data_*`, `hx_psfx_*`, `hx_actor_mask` / `hx_collide`; `hx_bank_*` becomes the data region's allocator |
| Firmware | none: SD -> SRAM is LOAD2 (op 9), SD -> PSRAM is LOAD (op 2) |
| FMV | the players also stop the PSRAM voices; games reload masks after a clip |

## Order of work

1. **The mover, by itself (DONE, rev 0.38, cart-passed 2026-10-23):** RTL, bench and mutants; a test ROM that copies known PSRAM blocks into
   the SRAM in a short release, checks them (the SRAM checksum engine, op 15) and **measures the
   rate** on the cart. That number sizes everything else.
2. **The frame calls and the data region (DONE, core rev 0.39, cart-passed 2026-10-23):** `hx_frame_begin` /
   `hx_frame_end` (`hxaudio/hx_frame.c`), the APU ports, `hx_data_*`, `hx_collide`,
   `hx_actor_mask`; the SFX bank's stack now starts at `$39000`, the data region. `a3_collide`
   is the example: one copy of its masks loaded from SD, one copied from PSRAM by the mover over
   several frames, both summed on the FPGA, START switches between them, Y turns collision off.
3. **The feeder and PSRAM SFX** (John, 2026-10-23: the feeder runs on the 65816, in
   `hx_frame_begin` (`hxrt/feeder.asm`), not as FPGA hardware: it reads each voice's place (W9)
   back from the mixer, moves what its ring has room for with the mover and publishes W7. No job
   table, no M9K. In two parts: **3a, PCM (built, core rev 0.40):** the own-guard voice (W0 bit
   30; W7 the write index, an underrun is "nothing new" or "the reader is ahead", counted at
   `$3CA7`; W2 the total length, after which it ends itself), `hx_psfx_*`, test ROM PS1.
   **Handles (core rev 0.41, John 2026-10-23):** a play from C took milliseconds in 816-tcc, so a
   storm stalled the loop; now 256 sound records live in the mixer (4 M9K, `$3C60-$3C6F`, layout
   in `mix_ref.c`), each with a default volume and pan, and a play is ONE store of the handle's
   number (`HX_PSFX_PLAY`): the FPGA takes the lowest free voice, works out the gains (the same
   balance law as `hx_gains`), writes the voice's words and keys it on in ~20 clocks; a play with
   no voice free is dropped and counted. `HX_PSFX_VOL` / `HX_PSFX_PAN` override the next play.
   The feeder takes new voices up from a "started" mask and the handle's feeding record in WRAM.
   **The feeder in the core (rev 0.42, John 2026-10-23):** on the 65816 it cost ~250 us a fed
   voice (4.3 ms a frame with twelve), so it moved into the mixer after all. A record is 8 words
   (H4 the PSRAM source after the head, H5 the bytes left, H6 the cap a pass); a play also sets up
   the voice's feed state (64 words, four a voice). `hx_frame_begin` writes `$3C64` bit 0 from a
   WRAM routine and polls it: for each fed voice the core reads W9, works out the ring's room
   (no more than the cap, the last piece rounded up to a word), has the mover copy it (two jobs
   at the ring's end, through the mover's job port) and then publishes W7. `$3C65`/`$3C66`: W the
   voices whose feeding stops, R the bytes the last pass moved. `feed_pass` in `mix_ref.c` is the
   definition (scene 6).
   **Dropped (rev 0.43, John 2026-10-24):** "This was done out of concern for the FMV engine
   taking up a lot of SRAM, however I can always just copy cached data to and back from SRAM to
   PSRAM before and after an FMV." The sounds are read-only, so nothing has to be copied out:
   `hx_sfx_load_kept` loads a file into PSRAM and copies its audio into the bank, remembering
   both; `hx_bank_keep` remembers any other copy; after a clip, `hx_bank_restore` puts them all
   back with the mover (~13 MB/s), and the FMV players leave the stack at the end of the highest
   kept copy. Removed: the feeder, the feed state, the own-guard voices, the mover's job port,
   `hx_psfx_*` and the rings at `$2D000` (the data region starts there again: 332 KB). Kept: the
   256 handles, now for resident sounds (voices 3-15; record words 4-7 reserved for loop, pitch
   and an envelope), `HX_SFX_PLAY` / `hx_sfx_play_at`, and `hx_vw` in assembly. Test ROM SF1.
   **Loops (rev 0.44, John 2026-10-24, "do loop and repeat count first"):** a plain voice's W6
   holds a loop end (0 = the length) and a repeat count (0 = until stopped, n = n more times,
   then on to the length: an intro, a loop and a tail); W8 [31:24] the repeats left. A record's
   H0 bit 26, H4 {repeats, loop start} and H5 the loop end carry them; `hx_sfx_set_loop`.
   `$3C64`, stop by handle: every voice a play of that handle started (and the 65816 hasn't keyed
   on since) is keyed off, `HX_SFX_STOP(h)`. Passed on the cart (commit `2218e4f`).
   **Pitch (rev 0.45, "do the pitch override"):** `$3C65`/`$3C66` (the high write arms it, used
   once like the volume and pan): a 2.14 ratio on the record's step, `step[17:0] * r >> 14`,
   clamped to `$3FFFF`, so a sound's own rate stays in its record and the game asks for "a
   semitone up" without knowing it; `HX_SFX_PITCH(r)`, `HX_PITCH_ONE`. One 18 x 16 multiply in
   the play machine. Passed on the cart (commit `11da83a`).
   **Envelopes (rev 0.46, 2026-10-24).** John: a volume and a pitch envelope, able to span the
   whole effect so the repeat count stretches them, kept in the handle records ("the 256 slots
   would have a good use to use the same loaded effect at a different handle"), compact, as long
   as a tool can load WAVs and tweak them. H6 = volume ADSR {mode, attack, decay, sustain level,
   release}, H7 = pitch sweep {mode, time, start, end in 1/64 octave}; mode off / time / whole
   effect. Times are 7-bit log codes (by time 0.09 ms to 5.6 s; whole, a share of the effect).
   Whole-effect progress is samples played (repeats included) over the effect's total length, so
   a pitch sweep can't squeeze its own envelope; a loop until stopped has no end, so there it runs
   over the loop. By time the release starts at a stop (which then fades instead of cutting); over
   the whole effect it is a ramp landing on the end. Voices grow to 32 words (W16-W22 the
   envelope's: params, state, the step and gains the pass takes); the engine, after each pass,
   updates four voices (each every 85 us) with one 20 x 20 multiplier, a 16-step divide and a
   2^(i/256) table. `hx_sfx_set_env`, `HX_ADSR`, `HX_SWEEP`. Test: SF1 LEFT. Next: the tool. So
   **3b (ADPCM through the ring) is not needed**: resident ADPCM always played.
   (**3b**, as planned:
   IMA ADPCM through the head and ring.) Originally: the per-voice guard in `mix_ref.c` and `hx_mix.v`, the feeder
   table, `hx_psfx_*`; an example with 12 ADPCM voices firing under load, and lag frames forced to
   show the slack.
4. **The FMV players** keep the kept copies' place (done in rev 0.43); docs; `game_skeleton`
   uses the frame calls.

## Open, with the defaults chosen

- **The release is per frame only when needed** (a PSRAM voice playing or a copy queued). Default:
  yes. A game could force it every frame for steady timing.
- **FMV overwrites the data region;** the game reloads after a clip. Default: yes.
- **SFX format:** ADPCM recommended; PCM allowed with fewer voices per release.
- **The real rate** came from step 1: 13.17 MB/s under full mixer load, above the ~11 MB/s the
  design assumed, so the 300 us release and 12 voices stand with margin.
