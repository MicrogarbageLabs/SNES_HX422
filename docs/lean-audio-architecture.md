# Lean audio: everything audio on the second bus, a serial mixer

Status: **G0 passed on the cart; G1 next.** Branch `lean-audio`, started from `leancore-base`
(b252b7f): T0–T6, the data-movement layer, proven on the cart.

## The rule

**PSRAM is the 65816's. The second bus and block RAM are the FPGA's.**

The lean audio core is for a traditional SNES game that also has SD card access:

- **The 65816 runs FastROM from PSRAM**, an 8 MB window, as an ordinary cart does, and the SNES
  APU stays available for traditional sound effects.
- **Cart audio comes in on top.** The cart's DAC is summed with the APU in the console's analog
  path, the way MSU-1 audio is.
- **There are no per-frame releases.** Every audio byte lives on the cart's second memory bus,
  and the SD card writes there directly, so nothing in the audio path ever needs PSRAM.

The design target is a core small enough for the original sd2snes's Spartan-3 (XC3S400) later.
Extra accelerators can be added on top when there's room, and stay release-free if their data
lives on the second bus or in block RAM (below).

1. **Streams, heads and SFX all live on the second bus.** This is a 512 KB, 8-bit SRAM that the SD
   card writes into directly. Streaming and asset loading need no release, no ARM ring, no SysTick
   drain and no stream BRAM.
2. **The mixer is a serial ALU:** 16 voices, **one** 18×18 multiplier, and per-voice state in one
   RAM. It reads its samples straight from the second bus, with no queues and no filler.

## Why

On `main` (T9 build: 8,733 LE, 44 of 56 M9K), audio is the biggest consumer of both resources:

| Cost | Cause |
|---|---|
| 18 M9K of per-channel queues + filler | the mixer may never read PSRAM directly (T6) |
| stream BRAM, two lanes, 12 KB ARM rings, SysTick drain, SPI guard | the ARM's bounce path into PSRAM measured 150 KB/s against 176 KB/s needed |
| yield window, `hx_audio_us`, lag-frame starvation | queues could only refill when the CPU was off PSRAM |
| 22–26 multipliers, ~4,500 LE | parallel cubic datapath, 16 channels of queue bookkeeping |

Every row comes from audio sharing PSRAM with a running 65816. Move all of it to a bus the SNES
never uses and the rows have no reason to exist.

## The second bus

Both carts have it. The shared port list in `third_party/sd2snes/verilog/sd2snes_base/main.v`:

    /* Bus 2: SRAM, 4Mbit, 8bit, 45ns */
    inout [7:0] RAM_DATA,  output [18:0] RAM_ADDR,  output RAM_OE,  output RAM_WE

- **Unused by stock's base core.** The GSU core uses it for save RAM (`sd2snes_gsu/main.v:~970`) on
  both MK2 and MK3.
- **Independent of the SNES.** An SD DMA aimed at it doesn't seize PSRAM: the lean core's seizure
  is `SD_DMA_TO_ROM = SD_DMA_STATUS && (SD_DMA_TGT == 2'b00)` (`main.v:270`), and target `2'b11`
  is free for it (G1).
- **Proven at G0** (core rev 0.20, `hx_sram2.v`): the chip holds data across all 512 KB, through a
  paged SNES window and through an in-fabric self-test that agree on every address.
- **The 65816 does not see it** (rev 0.27). The G0 window was removed; see "No SNES window" below.

| | |
|---|---|
| Access | 8-bit, rated 45 ns. **Measured at G0: clean down to 4 clocks, fails at 3.** Run at 5 (one clock of margin), so a 16-bit sample is 10 clocks |
| Capacity | ~19 M accesses/s at 5 clocks |
| SD DMA burst | 1 byte per 8 clocks (`sd_dma.v:78`) = 63% of the bus at most, while a block runs |
| Mixer reads, 2 stereo streams at 44.1 kHz | 176 KB/s each, ~2% of the bus together |

### Layout

Runtime data, written by the game through the API, not fixed in RTL:

| Region | Size | Holds |
|---|---|---|
| Stream ring A | 64 KB | 371 ms at 44.1 kHz stereo 16-bit |
| Stream ring B | 64 KB, or 32 KB | 32 KB = 371 ms at 22.05 kHz stereo |
| Primed heads | ~176 KB | e.g. 4 × 250 ms at 44.1 kHz stereo (44 KB each); half that at 22 kHz |
| SFX bank | ~200 KB | e.g. 18 s of 11 kHz 8-bit mono, or 4.5 s of 22 kHz 16-bit mono |

- **Rings are powers of two.** The wrap is then a mask, and the read index can count absolute
  samples, which keeps the guard a single unsigned subtraction (T9's lesson). A 250 ms target
  rounds up to the next power of two: 64 KB at 44.1 kHz stereo, 32 KB at 22 kHz stereo.
- **371 ms vs the SD card.** The SD spec's worst-case read is 100 ms. The ARM keeps each ring
  topped up (below), so ~220 ms of cover is normal.

## Decided 2026-10-09: formats and the 512 KB layout

**Everything the audio plays is a WAV file on the card.** Nothing is packed or converted by a
tool.

- **SFX:** any rate from 8 kHz to 44.1 kHz (the step is rate ÷ 44,100, and pitch bend scales it),
  as **IMA ADPCM** (WAV format `0x11`, stored as the file has it, block headers included), **8-bit**
  (unsigned, as WAV stores it) or **16-bit**. Mono or stereo.
- **Music stream (lane 0):** 44.1 kHz stereo 16-bit, enforced.
- **Voice stream (lane 1):** 22.05 kHz mono 16-bit, enforced. 44.1 kHz mono would need twice the
  ring for the same cover, and 22 kHz is plenty for speech.
- **Heads:** only the first music track has one (its intro + loop start). Voice acting has none: a
  line is prepared (opened and pre-filled) when its dialogue box appears, and the game can queue an
  action to start with it.
- **Asset loads and saves** (SD ↔ PSRAM) need no second-bus space. The ARM round-robins them in
  chunks of about 32 KB between ring refills, so the music keeps playing through load screens.
- **A later cart stall mechanism** may buffer SFX from PSRAM into the second bus. The SFX region
  is then a cache, and nothing above changes.

**Rings can be any size (core rev 0.29).** A stream voice keeps its own ring position (W12): 0
where the ring takes over from the head, +1 per frame read, back to 0 at the ring's size (W6, in
frames). The ARM writes frame `i` at slot `(i − start) mod size`. The guard compares against the
size. Each lane refills in fifths of its ring, at most 16 KB.

**The default layout** (a runtime convention: every base and size is a command or voice-word
field, not wired into the core):

| Region | Size | Covers |
|---|---:|---|
| Music head (first track only), `$00000` | 80 KB | 464 ms, as long as the ring |
| Music ring, lane 0, `$14000` | 80 KB | 464 ms |
| Voice ring, lane 1, `$28000` | 20 KB | 464 ms of 22 kHz mono |
| SFX bank, `$2D000` | 324 KB | about 81 s of 8 kHz mono IMA ADPCM, 29 s at 22 kHz, or 7.5 s of 22 kHz 16-bit |
| Sound records, `$7E000` | 8 KB | 256 handles x 32 bytes, the mixer's (core rev 0.59) |

The sound records are the one fixed region: the core reads and writes them at `$7E000`, above
the FMV rings (they end by `$7C600`) and the bank (`HX_BANK_END`). The 65816 writes them through
`$3C68-$3C6D` as before. They are not cleared at power-up: a handle the game hasn't set holds
whatever the SRAM held (it held a zero record when the records were block RAM).

The head is as long as the ring (John, 2026-10-09). A cold start needs the head to last through
the open, the seek and the ring's pre-fill, a few tens of ms plus ~55 ms to read 80 KB on a
healthy card, so ~200 ms would do. A full ring's length also covers a card's occasional slow
read at the one moment a dropout would be most noticeable. Many SFX can be 8 kHz.

**Built at rev 0.30:**
- **8-bit samples are unsigned**, as WAV stores them (`{byte ^ $80, $00}`).
- **IMA ADPCM voices** (W0 bit 29, mono), stored exactly as the WAV's data chunk, block headers
  included. W5 is the block align. The decoder state is W13 (step index, predictor) and W14
  (place in the block, block address); W12/W15 hold that state as it was at the loop start,
  saved each time the voice is about to decode its loop-start sample and restored by the loop
  jump, so a loop can start at any sample. A header's index is clamped to 88.
  - Decode is three pipelined clocks (step-table M9K, its output register, the difference, then
    the sum and clamp): the first fit with them in one clock missed 96 MHz by 3.5 ns.
  - Scene 4 in the bench co-simulates it bit-exact: two block sizes, a loop from mid-block,
    several blocks crossed in one pass, the index clamps at 0 and 88, a corrupt header. 12
    controls; 61 of 61 caught.
  - Pass time: 16 voices of mixed formats, 1,142 of 2,048 clocks at most.
- **Firmware WAVINFO** reads IMA WAVs: `+23` the format (1 PCM, `$11` IMA), `+11` the block
  align, `+28` the sample count (the fact chunk, or what the blocks hold). SOPEN refuses
  anything but PCM.
- 4,828 LE, setup slack +1.168 ns.

**End of a line (firmware `20261010103122`):** a stream with no loop drains into silence the ARM
keeps writing, never into an empty ring, so the lane underrun counter counts only real starves (it
saturates at FF and never clears, and an empty ring counts every fetch). The game sees the end by
the read position passing the line's length, then keys the voice off.

**Round-robin (firmware `20261010075335`):** LOAD, LOAD2 and file READ/WRITE stop every 32 KB
to top up the open stream lanes (`hx_rr_yield`), a refill chance every ~25 ms against a 464 ms
music ring. Safe mid-transfer: the lanes read through FatFs's plain path on their own FILs and
write through the SPI burst's own address, never the MCU address the SD DMA streams through, and
every load loop re-arms its offload before each read.

**Still to build:** stereo IMA (channels interleave in 4-byte groups) if it is ever wanted.

## How a stream plays

    SD card --f_read--> ARM buffer --SPI $CC burst--> ring ---\
    head (LOAD2, resident) -----------------------------------+--> mixer

**A voice reads sample `i` of its file from one of two places:**

    i <  head_len :  head_base + i
    i >= head_len :  ring_base + ring position   (0 at head_len, wraps at the ring's size)

The ARM writes file sample `i` into the ring at slot `(i − head_len) mod size`, so the ring and
the file stay in step through the head and past it. (Before rev 0.29 the slot was `i & mask`,
which forced power-of-2 rings.) The head covers the open+seek latency at a cold start.
After that the ring takes over, with no handoff state: it's one compare and a mux in the shared
datapath. This replaces T9's segment chains and its `f_pos`/`f_off` split.

1. **Load time.** The game loads the heads of the cues it may need instantly (music intros,
   stingers) into the head region. This uses the ARM over SD, the same as any other asset.
2. **Start.** `hx_stream_play` points a voice at its head and tells the ARM to start the file at
   `head_len`. The voice sounds at once from the head while the ARM opens and seeks.
3. **Prepare instead of head.** A stream that can be anticipated needs no head.
   `hx_stream_prepare` asks the ARM to fill the ring with the voice stopped, and play is then
   instant. Voice acting works this way: open the line when the dialogue box appears.
4. **The guard.** The mixer never reads a ring sample at or past the ARM-published write index.
   This is a **distance** test (`wr − i`, unsigned, against the ring size), never a `<`. Heads need
   no guard: they're resident.
   - On a stall the voice plays silence and counts an underrun, rather than replaying stale ring
     contents.
   - **The voice holds its position** until the data arrives, so a late card shows up as a gap,
     not as lost sync.
5. **Intro + loop is the ARM's job.** At the intro's end it keeps reading from the file's loop
   offset into the same ring, so the mixer sees one endless sample index. The loop needs no head
   of its own: the ARM crosses the seam while the ring still holds ~220 ms.

**The ARM's whole job per open stream:**
- read the voice's index from an FPGA register (`$C8|lane`);
- when at least 16 KB of ring is free, `f_read` the next span of the file into its 4 KB buffer
  (any offset, any length: FatFs's normal path) and send it as one SPI burst (`$CC` + 3-byte
  address + bytes) into the second bus's write FIFO, split at the ring's wrap and at the end of
  the audio, where it seeks back to the loop point;
- publish the new `wr` over SPI (`$C4|lane`).

**Streams read plain WAV files.** WAVINFO (op 13) finds the data chunk; nothing about the file is
aligned or packed. The first G3 build refilled with SD DMA target 3, whose partial-sector path
corrupted the ring at unaligned offsets; the SPI burst path replaced it (core rev 0.24). LOAD2 has
the same buffered mode (`+20` bit 0).

Small, frequent refills keep the ring near full, which is where the cover comes from. They also
keep any one read short, so a file command arriving mid-refill waits only a few ms. This all runs
in the firmware's main loop: no ISR, no ARM ring.

## How SFX play

SFX are **resident** in the SFX bank, loaded from SD by the ARM at scene start through the same
target-3 path. A voice plays a span: `{start, length, loop_start, flags}`. Nothing refills it,
and nothing can starve it.

- **Any sample rate.** Rate is just the voice's step (16.16, source rate over 46,875 Hz), so 8,
  11.025, 22.05 and 32 kHz are all the same feature.
- **8- or 16-bit.** One flag: fetch one byte, sign-extend and shift, or fetch two.
- **Mono or stereo.** The stereo-pair flag, shared with the streams.
- **Pitch bend and speed, together.** The game can write the step at any time, which changes pitch
  and speed together, like the APU's pitch. An optional per-voice **step slew** (a signed delta
  added once per output sample, using the shared adder) gives smooth bends for ~30 LE and one
  config word. Speed without a pitch change is time-stretching, a different and much heavier
  algorithm, and is not in the lean core.
- **Capacity lever, if the bank ever runs out:** IMA ADPCM at 4 bits per sample, for ~150–250 LE.
  Deferred until it's needed.
- **Later, if wanted:** a higher-quality SFX space pumped from PSRAM through releases (the earlier
  draft's rings + filler). It isn't needed for this core and bolts on cleanly, because a pumped
  SFX ring is just another ring with a guard.

## Lip sync and other timing

Each voice exposes:
- **its sample index**, latched on read like the µs counter;
- **a playing flag**;
- **the µs timestamp of its first audible sample.**

A game drives mouths (or anything else timed to audio) by comparing the index against a cue table
authored from the dialogue. The index is exactly what's being heard, apart from a fixed output
delay well under a millisecond. Buffer fill is the wrong signal: it moves with the SD card.
Cost: ~20–40 LE.

## Voices: 16, all one kind

| Voices | Default use | Source |
|---|---|---|
| 0–1 | stream A, stereo pair | head, then ring A |
| 2–3 | stream B, stereo pair, or voice acting | head, then ring B |
| 4–15 | **12 SFX**, mono or paired | SFX bank, resident |

Roles are runtime data. A mono stream frees a voice.

**16 costs no more BRAM than 8.** The state RAM is 16 × 16 words × 32 bits = 8 Kbit. That fits one
Spartan RAMB16 (16 Kbit) or one Cyclone M9K (256 × 36). In a serial mixer the extra voices cost
**mix time** (below), not LUTs and not BRAM.

## No SNES window (rev 0.27)

**The 65816 never sees the second bus.** Games refer to it only by number: addresses in LOAD2 and
SOPEN commands and in mixer voice words. The game manages its arena from the sizes the ARM reports
(LOAD2's byte count, WAVINFO's data size), so it never needs to read the memory itself.

G0 had an 8 KB paged window at `$3F:6000`, wired straight to the pins. It was the only client that
touched them outside the access machine, and both attempts to keep it once the mixer ran failed
on the cart:
- **Rev 0.22** let a window write through only when no other client was using or waiting for the
  bus. On the cart every write was dropped, even with the bus idle.
- **Rev 0.25** queued window writes in the write FIFO, latched at `SNES_WR_end`. By then the CPU
  had stopped driving the data, so every byte landed wrong.

Rev 0.27 removed it. Now only the access machine drives the pins: the address always comes from
it, OE is on only for its reads, and nothing is enabled while it is idle. Clients, highest
priority first:

1. **The write FIFO** (SD DMA target 3 bytes and the ARM's SPI bursts), because the SD engine has
   no backpressure.
2. **The mixer**, which has ~770 clocks of slack per output sample.
3. **The self-test** (G0; optional in a shipping core).
4. **The checksum engine**, the test view: it sums any range (Fletcher-16x2 from 0: `s1 += byte`,
   `s2 += s1`, both mod 65,536; registers `$3CB0`-`$3CBB`, wrapped by `snes/hxrt/b2sum.h`). A
   one-byte sum is the byte itself, so a test ROM can still read single bytes, slowly. G3's ring
   check and G3B use it.

Small in-game loads that must reach VRAM or WRAM go to PSRAM instead (the T2/T3 release at a load
screen), or, if one is ever needed, through a latched read client added to this list.

## Accelerators and FMV, on the same rule

- **Accelerators** (collider, sorter, math) can be added when there's room. Keep their inputs in
  block RAM or on the second bus and they need no release. For example, collision masks would
  load from SD onto the second bus, and the actor table would go into block RAM scratch. Only an
  accelerator that reads PSRAM brings releases back.
- **FMV could also go release-free**, worth its own look later:
  - Video would stream SD → second bus, but with no window (rev 0.27) the SNES can't DMA from it.
    This needs a latched read client on the second bus, or a different path.
  - The second bus is split differently for this mode: a large video ring plus one audio ring.
  - The 65816 keeps running C from PSRAM, which is the interactive-FMV case that used to need
    in-game streaming.

## The serial mixer

- **Mix rate 46.875 kHz** (DAC LRCK/4), with T7's `hx_dac` interpolating ×4 by shifts. That stage
  is cherry-picked unchanged.
- **One 18×18 multiplier, one adder, one saturator,** under a small sequencer.
- **State and config in one dual-port RAM:** 16 voices × 16 words × 32 bit (8 Kbit). The SNES config
  port writes config words; the sequencer reads config and reads/writes state. That's 1 BRAM
  either part. Flags stay in reset registers, as T8 found best.
- **Inline fetch.** When the phase crosses an integer, the sequencer fetches the new sample(s),
  from the head or the ring by the index rule above, and shifts the 4-tap window held in state. **There is no queue position separate from
  the mixer position.** That separation is the shape behind all five T8 bugs and the T9 lane
  deadlock.

Per voice, per output frame, worst case:

| Step | Mults | Clocks |
|---|---:|---:|
| load state | | 4 |
| phase += step (16.16) | | 2 |
| fetch 0–3 samples from SRAM2, SD contention included | | ≤ 45 |
| Catmull-Rom a, b, c (adds, shifts) | | 6 |
| Horner `((a·t + b)·t + c)·t + d` | 3 | 9 |
| gain L, gain R | 2 | 6 |
| accumulate, store state | | 6 |
| **total** | **5** | **~80** |

16 voices take ~1,280 of the 2,048 clocks in a frame (62%) in the worst case: every voice pitched
up to fetch 3 samples per frame during an SD burst. A typical frame (22 kHz SFX fetch at most one
sample per frame) is about half that. That leaves ~770 clocks of margin. If the sequencer's
first fit comes in slower than estimated, the lever is the `hx_dac` ratio, not the voice count.

**Golden model.** HX-421's `interp_cubic_q15` uses 5 wide multiplies with int32 wraps, which a
single 18×18 can't reproduce in one pass. A new golden, **`ref/mix_serial.c`**, is written for this
datapath: Horner form, taps interpolated at q14 so every product fits 18×18, and the bit restored
at the gain stage. The noise floor sits near −90 dBFS. Co-sim is bit-exact against `mix_serial.c`.
HX-421's model becomes a *quality* reference, checked by SNR on the same scenes. Mutants carry
over as before.

### One multiplier for the whole core

The mixer needs 16 voices × 5 = **80 multiplies per output frame**. With a pipelined multiplier
taking one issue per clock, that's 80 of 2,048 clocks, so the multiplier sits idle ~96% of the
time. Only one other planned block multiplies at all, so the core can own exactly **one**:

| Block | Multiplies? |
|---|---|
| Mixer | 5 per voice per frame |
| Math unit (T13) | `mul`, and one constant multiply to remove CORDIC gain; divide is iterative, CORDIC is shift-add |
| Collider | no; row offsets accumulate (0 DSP, measured) |
| Sorter, metatile, copy, scaler per pixel | no (the scaler's setup goes through the math unit) |
| `hx_dac` ×4 interpolation | no, shifts |

**Sharing rule: the sporadic client wins, and the real-time one absorbs the stall.**
- The math unit fires once per CPU operand write and has ~100 clocks before the 65816 can read
  the result (`math-unit.md`, "No busy flag"). So it takes priority, and its few-clock use costs
  the mixer a few clocks.
- The mixer has ~770 clocks of margin per frame, so it doesn't notice.
- The mixer keeps no state in the multiplier between issues. Each product is
  issue→register→result, so a stolen slot just delays that one issue.

**On Spartan-3 the multiplier must be the registered `MULT18X18S`** (or have its inputs and output
registered). At 96 MHz the combinational path through a -4 multiplier and its routing won't close.
That's 2 clocks of latency, already in the per-voice clock table. The operand mux for two
clients is ~36 LUT4; each further client is about the same again.

**Going below one hard multiplier isn't worth it.** A radix-4 shift-add multiplier saves the
DSP block for ~60 LUTs, but takes 9 clocks a product. That's 720 clocks for the mixer's 80, which
pushes the worst case past the 2,048-clock frame. And the hard multipliers are dedicated silicon:
an unused one saves nothing. **On the Spartan the scarce resources are BRAM and timing, not
multipliers.** Using 1 of 16 leaves the other 15 for anything that needs throughput later
(a 3D transform, say).

### Where the mixer's LEs go now

Every arithmetic step already shares one adder and one multiplier: phase advance, Catmull-Rom
coefficients, Horner, gains and accumulate. What's left is mostly control and storage:

| Part | Est. LE | Further serialization? |
|---|---:|---|
| 32-bit adder + saturator + operand muxes | ~150 | already shared by every step |
| Working registers (taps, phase, accumulators) | ~150 FF | could live in the state RAM and be read per step, saving ~100 FF for ~2× the clocks; not worth it while LEs aren't the limit |
| Sequencer | ~100–200 | could be a microcode ROM, but that costs a BRAM, and BRAM is the scarce part |
| Config port, flags, SRAM2 fetch | ~150 | — |
| **Total** | **~500–800** | |

T8's ~4,500 audio LEs went mostly to per-channel bookkeeping held in registers behind 16-way
muxes. That bookkeeping is gone, not serialized, so the remaining saving available from more
serialization is small. LEs follow the *number of distinct operations*, and that's already at
its floor of one adder and one multiplier.

## Budget

These are estimates. Spartan-3 XC3S400-4 has 7,168 LUT4, 16 RAMB16 (2 KB each) and 16
MULT18X18; a LUT4+FF is roughly one Cyclone LE.

| Block | LE | BRAM: Spartan / Cyclone | Mult |
|---|---:|---:|---:|
| Base: bus, SPI, mcu_cmd, SD DMA, snescmd, ISR/vectors, µs timer (`leancore-base` without T5) | ~1,150 | 1–2 / 2 | 0 |
| Second-bus arbiter + controller + write FIFO + checksum engine | 250–400 | 0 | 0 |
| G0 self-test (bring-up; optional in a shipping core) | ~250 | 0 | 0 |
| Serial mixer: config path, heads, guard, positions, 8/16-bit, step slew | 600–900 | 1 / 1 | 1 |
| `hx_dac` (from `main`) | ~150 | 0 | 0 |
| **Lean audio core** | **~2,150–2,850 (30–40% of XC3S400)** | **2–3 / 3** | **1** |

Against `main`'s 8,733 LE, 44 M9K and 26 multipliers.

**Measured at G2 (core rev 0.22, Cyclone IV):** 3,703 LE whole core, still carrying the T5 copy
engine/staging (371 LE, 10 M9K) and the G0 self-test.
- The mixer is **1,210 LE**, above the 600-900 estimate, the usual ~1.5x on a first fit.
- The DAC is 270 and the second-bus controller 564.
- One 18x18 multiplier for everything.

**At G3 (core rev 0.27):** 4,612 LE whole core, 1 multiplier, setup slack +1.83 ns. The mixer is
~1,700 LE (stream lanes and guard added since G2).

Trim candidates if a Spartan fit needs them:
- the pass-length/overrun instruments (~50 LE);
- the keyon latch `on_l` (~20);
- the self-test (~250).

**Removed at rev 0.28: the T5 copy engine, its 2 KB scratch and 8 KB staging.** A traditional game
DMAs from PSRAM in vblank like any other cart, so this core never needed them. The core went from
4,612 to **4,194 LE** and from 114,688 to **32,768 memory bits** (10 M9K freed), setup slack
+1.62 ns. Regression on the cart, 2026-10-09: G3 plays and its ring check reads BAD 0000; G3B
passes. `hx_engine.v` and `hx_eng_psram.v` are in git history (tag `leancore-base`) if an
accelerator tier wants them back. The runtime's `hx_copy`/`hx_fill`/`hx_engine_*` calls stay in
`hxrt` but do nothing useful on 0.28; the T5 and T6 test ROMs refuse to run on it.
- **On the Spartan, that leaves ~13 RAMB16 and ~4,500 LUTs** for accelerators. Timing at 96 MHz on
  -4 is the real risk: register every RAM output, and never put one in a one-cycle decision
  (T8's lessons, which matter twice as much there).

**Added at rev 0.31: the F1 staging copier** (`hx_stage.v`), for the 20 fps FMV (John,
2026-10-12). It is the T5 engine cut to the one job the FMV needs: copy a fixed 8,704-byte block
from PSRAM (the FMV ring, banks `$40-$7D`) into a DMA window at `$30:6000-7FFF` + `$31:6000-61FF`.
No scratch, fill, destination, length or PSRAM writes. Core 5,127 LE (the copier ~300, ~190 of it
the window's read mux), 15 M9K (the window 9; left alone Quartus sliced it into 16), setup slack
+1.23 ns. On the Spartan the window is 5 RAMB16 (1K x 16). The FMV packer lays each vblank's part
out to match: tiles at 0-7,999, the map bytes and palette at 8,192, so record = 3 x 8,704 = 51
sectors. Runtime: `hx_stage_fetch`, `hx_stage_setup`; the old `hx_copy`/`hx_fill`/`hx_engine_*`
calls and the T5/T6 ROMs are gone (history, tag `leancore-base`). Cart test: F1 in `bringup.md`.

**Removed at rev 0.37** (2026-10-22): both FMV modes read the ring through the stream port
(`hx_fstream.v`, rev 0.36), so the copier and its 18 M9K went: 33 of 56 M9K in use after.
[fmv-2layer.md](fmv-2layer.md) has the details.

**Added at rev 0.38** (2026-10-23): **the mover** (`hx_mover.v`, registers `$3C10-$3C1F`),
PSRAM -> second bus straight through, a write client of `hx_sram2` in the copier's old slot. No
M9K: core 10,376 LE, 33 M9K, slack +0.14 ns. Step 1 of
[sram-collision-sfx.md](sram-collision-sfx.md); cart test MV1 in `bringup.md`: 13.17 MB/s under
the mixer's heaviest load, ~3.9 KB in 300 us.

**Rev 0.39** (2026-10-23): the actor engine's options bit 2, no collision (every collide byte read
as 0, so GO only draws): `hx_collide`. With it, step 2 of
[sram-collision-sfx.md](sram-collision-sfx.md): `hx_frame_begin` / `hx_frame_end`, the data
region (`hx_data_*`, the bank's stack now from `$39000`). Core 10,391 LE, slack +0.137 ns. Cart
test: A3 in `bringup.md`.

**Rev 0.40** (2026-10-23): the mixer's own-guard voices (W0 bit 30, W7 the voice's write index,
`$3CA7` the underruns, a write clears it): PSRAM sound effects, fed by the 65816
(`hxrt/feeder.asm`) in `hx_frame_begin`. **Rev 0.41:** sound handles, 256 records in the mixer
(4 M9K, `$3C60`), a play in one store. Core 11,220 LE, slack +0.138 ns. **Rev 0.42:** the feeder
in the core (8-word records, 8 M9K; the feed state, 64 words; a pass from `$3C64` through the
mover's job port), so the 65816 only starts it and waits. Core 11,986 LE, slack +0.137 ns. Step
3a of [sram-collision-sfx.md](sram-collision-sfx.md). **Rev 0.43** (2026-10-24): play-from-PSRAM
dropped (the feeder, the own guard, the mover's job port, the rings at `$2D000`); the handles stay,
for resident sounds; the bank can be kept in PSRAM and restored after an FMV (`hx_bank_restore`).
**Rev 0.46:** envelopes: a record's H6 (volume ADSR) and H7 (pitch sweep), by time or over the
whole effect, repeats included; 32 words a voice, an engine after each pass updating four voices
(each every 85 us). **Rev 0.45:** the pitch override (`$3C65`/`$3C66`, a 2.14 ratio on the record's step, clamped
under 4.0; `HX_SFX_PITCH`). **Rev 0.44:** a plain voice's loop end and repeat count (W6; the repeats left in W8), loops in the
handle records, and stop by handle (`$3C64`). Cart test SF1 in `bringup.md`.

**Rev 0.49** (2026-10-25): **the echo and the reverb** (`hx_fx.v`, page `$3CE0`; spec and
golden in `ref/mix_ref.c`, P0-P9). One of each for the whole mix, after the voices; each voice
sends 0-15 to each (W7, or a handle's H2, or the one-play override `$3CE5`).
- **Echo:** the SNES DSP's: a stereo delay line on the second bus (4 bytes a frame, up to 65,535
  frames, 1.4 s), an 8-tap FIR on what comes back, Q15 feedback, ping-pong and freeze.
- **Reverb:** Freeverb, 8 damped combs and 4 allpasses a side, the two sides alternating passes,
  in 32 KB of the second bus.
- Both read as silence until the engine has written the line once, so old SRAM is never heard
  (`HX_FX_CLEAR` skips the wait for a region the game zeroed).
- **The engine** is microcode (`fxasm.py` -> `hx_fx_ucode.hex`, 219 of 256 words) on its own
  18x18 MAC, 4-stage pipeline, a 256x18 data RAM and a 16x36 coefficient RAM. The mixer's
  multiplier only gains the send products. Its bus request, address and data leave from
  registers: the combinational path from the microcode ROM to the arbiter missed 96 MHz by 0.6 ns.
- **Cost:** core 14,226 LE (+731 over rev 0.48 with the mode 7 unit off), 300,784 memory bits, 18
  multiplier elements, slack +0.113 ns. The longest pass in scene 8 is 1,015 of 2,048 clocks, 653
  of them the effects (21 with both off); 56 bytes of second-bus traffic a pass with both on.
- **Tests:** scene 8 (every parameter, restarts, freeze, the fills, over random SRAM) and scene 10
  (19,000 passes: the reverb's fill without known clear, and its comb feedback), with the effects'
  mutants. Cart test FX1 in `bringup.md`.

**Rev 0.51** (2026-11-01): **the PSRAM window** (`$3CD0`, `hx_win.v`). The register picks which 2 MB
shows at `$E0-$FF`: 1 its own, 4-7 the upper 8 MB, anything else 1. 14,429 LE (94%), +0.104 ns. Bench
`hx_win_tb.v` with eight mutants; cart test WIN1 in `bringup.md`; plan in `areas.md`.

**Rev 0.50** (2026-10-25): **steering playing sounds** (`$3CE8-$3CEF`, `HX_STEER`). A game
changes a playing handle's volume, pan and pitch while it plays, every frame if need be: five
stores (handle, pan, volume, ratio, then the voice), and the play machine reads the record again
and writes only W3 (the ratio on the record's step, the pitch override's rule) and W4 (the gains);
no key-on, and envelopes, loops and repeats carry on. A voice whose last start wasn't a play of that
handle is left alone and the steer reads back `$FF`, so a stale voice number can't move another
sound. A steer written while a play is under way waits for it. Why in the FPGA: the 65816 had
taken 0.3-0.4 ms a voice in C, ~80 us in asm on the multiplier, and 0.93 ms for twelve with one asm
batch call (cart, VC1), most of it 816-tcc moving values about. Tests: scene 11 (1,000 passes,
steers every frame, the ends, steers racing plays, the ignored cases) bit-exact, 10 mutants. Cart
test VC1. Cost: core 14,342 LE (93%, +116 over rev 0.49, the mode 7 unit off), memory and
multipliers unchanged (300,784 bits, 18), slack +0.101 ns.

## Gates

Each gate closes with a test ROM, or with co-sim plus mutants, as T0–T9 did.

| Gate | What | Proves |
|---|---|---|
| **G0 — PASSED 2026-10-08** | Second bus: paged SNES window + in-fabric self-test, cross-checked, sweep 7→3 clocks (`hx_sram2.v`, rev 0.20, `hx422_g0.sfc`). Fastest clean = 4 clocks | The bus exists, holds data, and runs at 5 clocks with margin |
| **G1 — PASSED 2026-10-08** | SD offload target 3 into the second bus while the test ROM runs FastROM from PSRAM and checks a PSRAM pattern throughout; firmware op 9 `LOAD2` (no release, exact length); core rev 0.21; `hx422_g1.sfc` + `g1data.bin`. How to run: `bringup.md` | Assets and streams reach the second bus with no release, the SNES never notices, and the card's real rate |
| **G2 — PASSED 2026-10-08** | Serial mixer `hx_mix.v` (16 voices, 1 multiplier, Catmull-Rom table MACs), bit-exact to `ref/mix_ref.c` through the real bus controller; lean `hx_dac.v` (0 multipliers); `hx_sram2` becomes one access machine for SD (FIFO), mixer and self-test. Core rev 0.22: 3,703 LE, 1 multiplier (mixer 1,210 LE, DAC 270). ROM `hx422_g2.sfc` + `g2sfx.bin` sound board. On the cart: peak pass 993 clocks against the sim's 992; the bend works | The ALU, sequencer, arbitration and DAC path |
| **G3 — PASSED 2026-10-09** | One stream end to end from a plain WAV (`g3song.wav`, 44-byte header, nothing aligned): resident head (LOAD2) → guarded ring on lane 0, ARM refills by `f_read` + SPI `$CC` burst (firmware ops 10-13, SPI `$C4/$C8/$CC`), intro→loop seam crossed by the ARM, forced 300 ms / 1 s stalls, SD traffic test, and the R ring check: all 64 KB of the ring against a fresh copy of the file, **BAD 0000**. Core rev 0.27 (4,612 LE), `hx422_g3.sfc` build `1009 1111`. G3B (`hx422_g3b.sfc`) checks the burst path alone: T0-T5 clean. How to run: `bringup.md` | The guard, the hold-in-place, the seam, the ARM's refill loop, and that the ring holds exactly the file |
| **G4 — PASSED 2026-10-10** (firmware `20261010103122`; no underruns, LOAD/BANK BAD 0, OVR 0, MOUTH in step) | Full load (`hx422_g4.sfc`, `snes/g4_full`), the default layout, all from plain files: music (`g3song.wav`, 80 KB head + 80 KB ring, lane 0), a prepared voice line (`g4voice.wav`, 22 kHz mono, lane 1) whose MOUTH readout is driven only by its stream position, 12 SFX voices from the G2B WAVs (single shots or a storm), the APU's own 220 Hz tone (`hx_apu_tone`), a 256 KB asset LOAD into PSRAM through a release while it all plays (spot-checked; music underruns during it must be 0: firmware `20261010075335` round-robins every 32 KB), and the SFX bank re-summed every second by the checksum engine. Text via the shadow tilemap | The whole core |
| G5 | Spartan port: DCM for the PLL, RAMB16 for M9K, ucf for qsf, ISE 14.7 (**not installed here**); plus the LPC175x side of the firmware patch (MK2's MCU is not the STM32) | The later goal |

**Cherry-picked from `main`:**
- `fpga/hx422_lean/hx_dac.v` (T7, 8a6c1c5, plus the boot fade from 451298f);
- `snes/hxrt/apu.asm`, the APU wake. A normal game initialises the APU anyway, but the test ROMs
  need it, or the console keeps cart audio muted.

**Left behind:**
- the 16-channel `hx_mixer_bram` and its parallel datapath;
- `hx_audio.v`'s queues, filler and segment chains;
- `hx_stream_buf` / `hx_stream_cmd` and the lanes;
- the voice cap and the yield window;
- the ARM's SRAM rings, SysTick drain and SPI guard.
