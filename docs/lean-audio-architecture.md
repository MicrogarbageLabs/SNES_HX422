# Lean audio: stream rings on the second bus, a serial mixer

Status: **design, nothing built.** Branch `lean-audio`, started from `leancore-base` (b252b7f):
T0–T6, the data-movement layer, proven on the cart.

The frame model is unchanged from the plan. The 65816 runs FastROM from PSRAM, and a release is
the short, already-paid window where the FPGA owns PSRAM: copies, file loads, collider and sorter
calls. This rework changes only the audio, in three ways:

1. **The two music streams play from large rings on the cart's second memory bus.** This is a
   512 KB, 8-bit SRAM that the SD card writes into directly. It's never contended with the SNES,
   so streaming needs no release, no ARM ring, no SysTick drain and no stream BRAM. SD seek and
   read stalls disappear into the ring's depth.
2. **SFX and primed heads stay in PSRAM.** They reach the mixer through the release, as now.
3. **The mixer becomes a serial ALU:** 16 voices, **one** 18×18 multiplier, and per-voice state in
   one RAM.

The design target is a core small enough for the original sd2snes's Spartan-3 (XC3S400) later.

## Why

On `main` (T9 build: 8,733 LE, 44 of 56 M9K), audio is the biggest consumer of both resources:

| Cost | Cause |
|---|---|
| 18 M9K of per-channel queues + filler | the mixer may never read PSRAM directly (T6) |
| stream BRAM, two lanes, 12 KB ARM rings, SysTick drain, SPI guard | the ARM's bounce path into PSRAM measured 150 KB/s against 176 KB/s needed |
| yield window, `hx_audio_us`, lag-frame starvation | queues could only refill when the CPU was off PSRAM |
| 22–26 multipliers, ~4,500 LE | parallel cubic datapath, 16 channels of queue bookkeeping |

The streams cause most of this. They are the high-rate, never-ending voices, and today they cross
PSRAM, so they pay the release tax every frame. Move them to a bus the SNES never uses and
the remaining PSRAM audio is the SFX and heads, which are low-rate and bursty. Those pay a small
tax, and the release already exists to collect it.

## The second bus

Both carts have it. The shared port list in `third_party/sd2snes/verilog/sd2snes_base/main.v`:

    /* Bus 2: SRAM, 4Mbit, 8bit, 45ns */
    inout [7:0] RAM_DATA,  output [18:0] RAM_ADDR,  output RAM_OE,  output RAM_WE

- **Unused today.** The base and lean cores declare these pins and never drive them.
- **Populated and reachable.** The GSU core drives the bus (`sd2snes_gsu/main.v:~970`) on both MK2
  and MK3, and the ARM reaches it through the existing MCU path at `MCU_ADDR $E00000–$E7FFFF`.
- **Independent of the SNES.** An SD DMA aimed at it doesn't seize PSRAM: the lean core's seizure
  is `SD_DMA_TO_ROM = SD_DMA_STATUS && (SD_DMA_TGT == 2'b00)` (`main.v:270`). Target `2'b11` is
  free, and the plan is to wire it to this bus.

| | |
|---|---|
| Access | 8-bit, rated 45 ns. **Measured at G0: clean down to 4 clocks, fails at 3.** Run at 5 (one clock of margin), so a 16-bit sample is 10 clocks |
| Capacity | ~19 M accesses/s |
| SD DMA burst | 1 byte per 8 clocks (`sd_dma.v:78`) = 63% of the bus at most, while a block runs |
| Mixer reads, 2 stereo streams at 44.1 kHz | 176 KB/s each, ~2% of the bus together |

**Layout** (runtime data, power-of-two rings):

| Region | Size | At 44.1 kHz stereo 16-bit |
|---|---|---|
| Stream ring A | 128 KB | **743 ms** |
| Stream ring B | 128 KB | 743 ms |
| SFX rings | 96 KB | 12 × 8 KB, filled from PSRAM in releases |
| Spare | 160 KB | resident hot SFX, a third ring, or larger stream rings |

743 ms is 7× the SD spec's 100 ms worst-case read. The rings can be resized to 2 × 256 KB
(1.49 s) when a scene doesn't want the spare.

## How a stream plays

    PSRAM head ──copy (in releases)──┐
                                     ├──► SRAM2 ring ──► mixer (any time, inline)
    SD card ──SD DMA, TGT 3 (any time)┘

1. **Start.** The game calls `hx_stream_play`. The release's copy engine starts moving the primed
   head (~250 ms, in PSRAM) into the ring at offset 0. The voice starts as soon as the first few
   hundred samples have landed.

   The copy runs at about **60× real time**: one PSRAM word read (7 clocks) overlapped with two
   SRAM2 byte writes on the other bus (10). A frame's worth of playback (~2.9 KB) costs ~0.3 ms
   of release. Any spare window time pulls further ahead.
2. **Meanwhile** the ARM opens the file and seeks past the head. That latency is what the head
   exists to cover. It then SD-DMAs straight into the ring, from the head's end onwards. This runs
   whenever it likes, release or not, because it never touches PSRAM.
3. **The guard.** The mixer never reads past a per-voice write limit:
   `limit = head_done ? arm_wr : copy_wr`. Two writers in sequence give one guard and one
   comparison. As T9 settled, the comparison is a **distance** (`limit − rd`, unsigned, against
   the ring size) and never a `<`. A stall plays silence and counts an underrun, rather than
   replaying stale ring contents.
4. **Intro + loop is the ARM's job.** At the intro's end it simply keeps reading from the file's
   loop offset into the same ring, so the mixer sees one endless ring. That removes T9's segment
   chains, the `f_pos`/`f_off` split and the head→ring handoff inside the RTL.

**The ARM's whole job per stream:**
- when free space (`ring − (wr − rd)`, `rd` from an FPGA register) reaches half the ring, read
  the next sector run with offload target 3;
- split the read at the ring's wrap;
- publish the new `wr` over SPI.

It can live in the main loop, since 743 ms dwarfs any loop latency. The firmware change is one
new offload target. The RTL change is the SD DMA write port muxed onto SRAM2, using
`MCU_ADDR[18:0]`.

One cost to note: a stream refill blocks the ARM's loop for the length of the read, so a file
command posted at that moment waits a few ms. That's harmless for loads, and the reason to keep
refill reads to tens of KB rather than the whole half-ring when commands are pending.

## How SFX play: queues in SRAM2, not BRAM

SFX and heads stay in PSRAM, so each SFX voice still needs a buffer that the release fills and the
mixer drains. That buffer is a small ring in SRAM2, not a BRAM queue. With 12 SFX voices, BRAM
queues would be T8's mechanism at 12 M9K. SRAM2 rings cost no BRAM.

- **Ring size: 8 KB per SFX voice** = 186 ms at 22.05 kHz mono, 11 frames. 12 voices take 96 KB of
  the spare 256 KB. The release's filler is the same PSRAM→SRAM2 copy that moves stream heads.
- **Every voice is the same thing:** an SRAM2 ring, read inline, with a write limit. The mixer
  has one fetch path, and audio holds **no BRAM except its state RAM**.
- **Lag frames stop mattering.** 11 frames of buffer means only a sustained stall starves an SFX.
  The vblank yield window and `hx_audio_us` become optional rather than load-bearing.
- **The release tax.** On average the filler moves what plays: ~367 samples per frame per 22 kHz
  voice. At ~10 clocks each (pipelined across the two buses) that's ~38 µs a voice, so **all 12
  SFX voices sounding at once cost ~0.46 ms of release per frame**. At T8's measured 15.2 clocks
  it would be ~0.7 ms. Only sounding voices cost anything.
  If a release is shorter than the fill it owes, the ring makes up the difference for a while but
  not for ever. Example: a 300 µs release with all 12 voices sounding drains each ring by ~128
  samples a frame, so the voices last ~32 frames. Sustained 12-voice SFX needs the release to
  cover the fill, or some of those voices resident in SRAM2.
- **SD DMA holds off during a release.** A stream refill burst takes up to 63% of SRAM2, which
  would slow the filler to ~27 clocks a sample just when it has the window. The FPGA already
  sees the ARM kick each 512-byte block, so it defers the next stream block until the release
  ends. Streams have ~740 ms of slack; a few hundred µs costs them nothing.
- **Start latency:** a PSRAM-sourced SFX can't sound before its first fill, which is at most one
  frame (the next release, or the vblank window if it's kept). Anything that must start
  instantly is resident in SRAM2.
- **New hardware:** the filler writes SRAM2 instead of BRAM, sharing the copy engine's datapath.

**Resident hot SFX, also possible.** Anything loaded into the remaining ~160 KB of SRAM2 plays
with no filler and no release at all. That suits footsteps, UI blips and the gunshot that must
never be late.

## Voices: 16, all one kind

| Voices | Default use | Source |
|---|---|---|
| 0–1 | stream A, stereo pair | SRAM2 ring A |
| 2–3 | stream B, stereo pair | SRAM2 ring B |
| 4–15 | **12 SFX one-shots**, mono | SRAM2 per-voice rings filled from PSRAM in releases, or resident in SRAM2 |

Roles are runtime data, as before. A mono stream frees a voice. The stereo-pair flag on an even
voice makes it and its neighbour share one phase over interleaved L/R frames.

**16 costs no more BRAM than 8.** The state RAM is 16 × 16 words × 32 bits = 8 Kbit. That fits one
Spartan RAMB16 (16 Kbit) or one Cyclone M9K (256 × 36). In a serial mixer the extra voices cost
**mix time** (below) and **SRAM2 space** for their rings, not LUTs and not BRAM.

## The serial mixer

- **Mix rate 46.875 kHz** (DAC LRCK/4), with T7's `hx_dac` interpolating ×4 by shifts. That stage
  is cherry-picked unchanged.
- **One 18×18 multiplier, one adder, one saturator,** under a small sequencer.
- **State and config in one dual-port RAM:** 16 voices × 16 words × 32 bit (8 Kbit). The SNES config
  port writes config words; the sequencer reads config and reads/writes state. That's 1 BRAM
  either part. Flags stay in reset registers, as T8 found best.
- **Inline fetch.** When the phase crosses an integer, the sequencer fetches the new sample(s)
  from SRAM2 and shifts the 4-tap window held in state. **There is no queue position separate from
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

## What the release carries now

| Release work | Per frame |
|---|---|
| SFX ring fill, 12 voices at 22 kHz, all sounding | ~0.46 ms (0.7 ms at T8's 15.2 clk) |
| Stream head copy, only while a stream is starting | ~0.3 ms per stream |
| Collider (measured) | 0.23 ms |
| Sorter, metatile, staging copy | as planned |

Streams cost the release **nothing** once their heads are copied. That's the change that
matters: the old budget had 2 × 44.1 kHz lanes at ~230 µs every frame for the life of the track.

## Budget

These are estimates. Spartan-3 XC3S400-4 has 7,168 LUT4, 16 RAMB16 (2 KB each) and 16
MULT18X18; a LUT4+FF is roughly one Cyclone LE.

| Block | LE | BRAM: Spartan / Cyclone | Mult |
|---|---:|---:|---:|
| `leancore-base` (bus, SPI, mcu_cmd, SD DMA, snescmd, ISR/vectors, copy engine, timer, 8 KB staging, 2 KB scratch) | ~1,600 | 7 / 12 | 0 |
| SRAM2 controller + SD DMA target 3 + filler-to-SRAM2 | 150–250 | 0 | 0 |
| Serial mixer + config path | 500–800 | 1 / 1–2 | 1 |
| `hx_dac` (from `main`) | ~150 | 0 | 0 |
| **Audio-capable core** | **~2,400–2,800** | **8 / 13–14** | **1** |
| + collider (measured 1,484 LE, 3 M9K) | ~1,500 | 2 / 3 | 0 |
| **With collider** | **~3,900–4,300 (54–60% of XC3S400)** | **10 / 16–17** | **1** |

Against `main`'s 8,733 LE, 44 M9K and 26 multipliers.

**On the Spartan the tight resource is BRAM, and the lever is staging.** At 8 KB it's 4 of 16
RAMB16; T8's planned 16 KB would be 8. Options there:
- smaller staging;
- DMA straight from PSRAM in vblank with no engines running alongside (losing the DMA/engine
  overlap the plan relies on);
- putting staging in SRAM2 — not readable by SNES DMA unless mapped, and an 8-bit bus would
  have to serve 2.68 MB/s, which it can.

That's a decision for G5, not now. Timing at 96 MHz on -4 is the other risk: register every
RAM output, and never put one in a one-cycle decision (T8's lessons, which matter twice as much
there).

## Gates

Each gate closes with a test ROM, or with co-sim plus mutants, as T0–T9 did.

| Gate | What | Proves |
|---|---|---|
| **G0** | SRAM2 on the FXPak Pro: the 65816 through a paged window (`$3F:6000`, page reg `$3C73`), cross-checked against an in-fabric self-test that sweeps the access length 7→3 clocks (`hx_sram2.v`, core rev 0.20, ROM `hx422_g0.sfc`). How to run: `bringup.md` | The bus exists, holds data, and how fast it really is (the budget assumed 5 clocks). **Everything rests on this, so it comes first** |
| G1 | SD offload target 3 into SRAM2 while a test ROM runs FastROM from PSRAM, compared byte-exact on the PC | Streaming needs no release, and the SNES never notices |
| G2 | Serial mixer: `mix_serial.c`, co-sim, mutants; then the DAC tone path through it | The ALU and sequencer |
| G3 | One stream end to end: head copy in releases → ARM handoff → loop seam, with underrun counter and `rd`/`wr`/limit readouts **built before the first cart run** | The guard and the handoff |
| G4 | SFX via SRAM2 rings: 2 streams + 12 SFX, deliberate lag frames, collider running in the same releases | The whole audio core under load |
| G5 | Spartan port: DCM for the PLL, RAMB16 for M9K, ucf for qsf, ISE 14.7 (**not installed here**); plus the LPC175x side of the firmware patch (MK2's MCU is not the STM32) | The later goal |

**Cherry-picked from `main`:**
- `fpga/hx422_lean/hx_dac.v` (T7, 8a6c1c5, plus the boot fade from 451298f);
- `snes/hxrt/apu.asm`, the APU wake, without which the console mutes cart audio;
- the vblank handler's yield window, optional (insurance for sustained lag);
- the copy engine's FIFO and arbiter fixes as needed.

**Left behind:**
- the 16-channel `hx_mixer_bram` and its parallel datapath;
- `hx_audio.v`'s 16 queues and segment chains;
- `hx_stream_buf` / `hx_stream_cmd` and the lanes;
- the voice cap;
- the ARM's SRAM rings, SysTick drain and SPI guard.
