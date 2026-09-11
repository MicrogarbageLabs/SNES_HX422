# HX-422: ARM-mixed audio + FMV cart release

Status: **design consideration**. Nothing here is built or measured on the HX-422 yet.
Numbers marked *measured* come from the HX-421 tree (`Source/SNES_HX_421`); everything else is
an estimate and says so.

## What changes from the HX-421

| | HX-421 | HX-422 (proposed) |
|---|---|---|
| Audio mixing | 8-ch mixer in FPGA RTL (`hx_mixer_seq`, cubic, 24 DSP) | STM32 M4 mixes in software |
| FPGA audio role | Mixer + PSRAM sample reader | Output FIFO to the DAC + PSRAM read prefetch |
| SNES execution | From WRAM only; SNES never reads PSRAM | **From ROM (PSRAM) like a normal cart**, except in FMV mode |
| FMV | FPGA stages PSRAM→BRAM, SNES DMAs from BRAM | Cart "releases" the CPU into WRAM; SNES DMAs the ring slot straight from PSRAM |
| ARM role | Nearly idle (core load + stream arbiter) | Hard real-time audio engine |

## Why

The HX-421 media bring-up core fits **14,149 / 15,408 LE (92%)**. That figure is the
**unstripped** sd2snes base (BS-X, cheat, CTX, MSU, RTC, SRTC still in) plus the mixer and mailbox.
The HX-421 measured the stripped base plus the mixer at 5,010 LE (33%). With all five RPG engines
it came to about 10,200 LE (66%). So stripping the base relieves the 92% on its own.

Moving the mixer off still pays for itself:

- **About −3,170 LE and all 24 DSP multipliers** (measured mixer instance in `hx_rpg_top`) come back.
  That's about 20% of the device, and the DSPs are the scarce resource for 3D and math features.
- **The SNES can run from ROM again.** Execute-from-WRAM was forced mainly by the mixer: it's a
  continuous, deadline-bound PSRAM reader, and a ROM-executing SNES starved it (`h6_drain`: drain
  froze at 19,19 under a ROM spin). Without it, the remaining PSRAM clients are bursty.
- The FFT meters get the post-mix samples locally, with no read-back.
- Audio becomes C you can iterate on. Effects such as echo, filters, and ducking cost firmware,
  not LEs. `engine/audio/audio_mixer.c` was the bit-exact golden model for the RTL, so it's already
  the M4 mixer.

## Hardware facts that shape this

All of these come from the vendored `third_party/sd2snes` in the HX-421 tree.

- **MCU is STM32F401RCT6** (LQFP64; `stm32f401.ld`). 84 MHz, 64 KB SRAM.
- **SRAM in use (measured, HX-421 media firmware ELF):** `.data` 1,032 + `.ahbram` 8,992 +
  `.bss` 12,708 = **22.3 KB static**. `__bss_end__` is 0x2000593C, so there are **41.7 KB between
  BSS and the top of RAM**. Allowing about 4 KB of stack leaves **~38 KB usable**. The 8 KB
  `ptrcache` is menu-browser state and could be overlaid while a game runs.
- **SPI1 (MCU↔FPGA) runs at 42 MHz** (`spi.c`: pclk/2, `BR=000`), which is 5.25 MB/s raw. The
  18 MHz in older notes was wrong. RX has DMA; TX is polled byte-by-byte (`FIXME` in
  `spi_rx_block`).
- **The SD card is bit-banged.** `stm32f4xx/sdnative.c` drives native 4-bit mode with GPIO
  wiggles, so the CPU is 100% busy during both the access-latency wait and the transfer. The pins,
  though, are **PC8–PC11 (D0–D3), PC12 (CLK), PD2 (CMD)**. On the F401 those are exactly the
  **SDIO peripheral's pins**, so hardware SDIO with DMA may be possible (see *SD access*).
- **FPGA SD-DMA still costs the MCU time.** The MCU bit-bangs the command and waits for the start
  bit, and only then hands the clock to the FPGA. After that it spins on `GETSTATUS` while the FPGA
  moves the block (`fpga_sddma`).
- **The DAC hangs off the FPGA** (`dac.v`, MSU-1 I2S path). The MCU has no audio pin, so ARM-mixed
  audio must cross SPI1.

## Mixer CPU budget

Worst case: 2 stereo music streams plus 6 mono SFX voices. That's 8 voices, or 10 interpolation
lanes, rendered at a 44.1 kHz output. The M4 has a single-cycle 32-bit MUL plus `SMLAD` (dual
16-bit MAC).

| Work | Lanes | Cycles per lane-sample | Mcycles/s | % of 84 MHz |
|---|---|---|---|---|
| Music, 44.1 kHz source, 1:1 path (no interpolation) | 4 | ~8 | 1.4 | 1.7% |
| SFX, 22.05 kHz mono, cubic upsample | 6 | ~30 (optimized) to ~45 (plain C) | 7.9–11.9 | 9.5–14% |
| Sum, clamp, pack | per frame | ~6 | 0.3 | 0.3% |
| **Total** | | | **9.6–13.6** | **~11–16%** |

**The ~10% estimate holds as long as music plays at its native rate.** Resampling music (a
non-44.1 source, or pitch/tempo effects) adds about 6% for the 4 extra cubic lanes. For the
optimized figure, use a 256-entry Catmull-Rom coefficient table (2 KB) so each tap set is two
`SMLAD`s.

## Output path: M4 → SPI → FPGA FIFO → DAC

- New FPGA opcode: "append N bytes to the audio FIFO". The FIFO is 1–2 M9K (about 6–12 ms of
  44.1 kHz stereo). `dac_mix` pops one frame per 44.1 kHz `sample_req`. On underrun it repeats
  zero and sets a sticky flag.
- **The DAC is the clock master.** The M4 never paces itself from a timer. It reads the FIFO
  level through the existing `F9` config-read path and renders whenever the level falls below a
  watermark. That gives two clocks without drift.
- The link cost is 176.4 KB/s, about 3.4% of 42 MHz raw. Use SPI TX DMA (a firmware fix for the
  `FIXME`) so pushing a block costs no CPU.
- FPGA cost: about 150–300 LE (estimate) against the mixer's 3,170.
- **The new failure mode is shared.** An FPGA mixer underrun silenced one voice. Here, a late M4
  clicks every voice at once. Every design decision below exists to bound the M4's worst-case
  stall below the FIFO depth.

## Where the latency buffer lives

Two latencies need covering. The **service gap** is how long a stream can wait for its next SD
refill; the SD spec allows up to 100 ms for a read, and typical cards take 1–10 ms. The **start
latency** is the time from a trigger to the first data arriving. Primed heads exist to cover start
latency.

### A. Your first sketch: SD → SRAM directly, heads in SRAM

With a 50 ms cover budget:

| Buffer | Size |
|---|---|
| Music rings, 2 × 176.4 KB/s × 50 ms | 17.6 KB |
| Music start heads, 2 candidate tracks (e.g. field + battle) × 8.8 KB | 17.6 KB |
| SFX voice rings, 6 × 44.1 KB/s × 50 ms | 13.2 KB |
| SFX heads, 16 loaded samples × 2.2 KB | 35.3 KB |
| Output, mix accumulator, state | ~6 KB |
| **Total** | **~90 KB** |

That doesn't fit the 64 KB part (~38 KB free) or the 96 KB part (~70 KB free). Halving the budget
to 25 ms (about 48 KB) fits only the 96 KB part, and 25 ms isn't safe with bit-banged SD.

CPU cost is also high. Bit-banging at an estimated 2–4 MB/s (unmeasured), 617 KB/s of streams
costs **15–30% of the CPU just clocking SD bits**, plus the spin during every seek. SFX triggers
also arrive in bursts (an explosion, a hit, and a voice line on one frame), so the seeks queue up
exactly when the heads need them.

### B. Recommended: PSRAM is the stream buffer, SRAM is the working set

- Music streams SD → **PSRAM rings of seconds** by FPGA SD-DMA in large multi-block bursts. The
  access latency gets amortized, and card worst cases disappear inside the slack.
- **SFX live fully resident in PSRAM**, loaded per scene by FPGA SD-DMA. **SFX need no heads.**
  Most SFX are shorter than a sensible head anyway: a 0.3 s sound at 22.05 kHz mono is 13 KB.
- **Music heads are resident in PSRAM too**, one per track that must start instantly, so a battle
  sting starts in one quantum.
- The M4 pulls a few quanta ahead from PSRAM over SPI RX DMA into small SRAM working buffers,
  mixes, and pushes to the FIFO.

SRAM budget:

| Buffer | Size |
|---|---|
| Music working buffers, 2 stereo × 4 quanta × 128 frames × 4 B | 4 KB |
| SFX working buffers, 6 mono × 4 quanta × 64 samples × 2 B | 3 KB |
| Output staging, 4 × 512 B | 2 KB |
| Mix accumulator, 128 × 2 × int32 | 1 KB |
| Cubic coefficient table | 2 KB |
| Voice, stream, and arbiter state, plus FFT | ~3 KB |
| **Total** | **~15 KB** |

That **fits the 64 KB part with about 20 KB to spare. No reflow is needed.**

SPI cost: 176 KB/s out + 353 KB/s music in + 265 KB/s SFX in = **~794 KB/s, about 15% of the raw
link**. There's room for FMV and control traffic.

**The gate for B is a reliable M4 burst read of PSRAM while the SNES runs from ROM.** The HX-421
flagged this as missing. Auto-increment reads exist (`mcu_cmd.v` 0x88–0x8F), but there's no flow
control: at 42 MHz a byte window is 190 ns, and a free-slot wait longer than that returns a stale
byte *silently*. The fix is a small FPGA prefetch FIFO (about 100–200 LE, estimate) that fetches
ahead in free slots. The SPI side then reads from the FIFO. **This is the first bench test.**

**Path B also requires the SD rework in [sd-dma.md](sd-dma.md).** The stock FPGA SD-DMA *seizes
the PSRAM bus* while it writes (`SD_DMA_TO_ROM` overrides `ROM_ADDR` and zeroes `free_slot`), so
refilling a PSRAM ring while the SNES executes from ROM corrupts the SNES's fetches. The reworked
engine writes through the arbiter in free slots and stops the SD clock for backpressure.

### SD access: bound the stall

The bit-bang start-bit wait is unbounded and blocking. The spec allows 100 ms, and that exceeds
any FIFO. **Chosen fix: [sd-dma.md](sd-dma.md).** The MCU uses the STM32 SDIO peripheral plus DMA
(the pins already match), and the FPGA gets an autonomous multi-block engine that waits for the
start bit itself. No SD operation blocks the CPU for more than a few µs. The earlier stopgap was a
resumable bit-bang wait that yields after N clocks; it's only worth doing if the rework slips.

### Scheduler shape (path B)

One cooperative main loop with no ISR touching SPI (SPI is CS-framed and shared):

1. If the FIFO level is below the watermark: read inputs for the next quantum (SPI RX DMA), render
   it, and push it (SPI TX DMA).
2. Poll the command mailbox, where the SNES posts play, stop, trigger, and gain commands.
3. Take one bounded SD step (resumable wait or one burst) toward the emptiest PSRAM ring.

Audit and disable anything else in the in-game loop that can block, such as `usbint_handler`,
`sram_reliable`, and periodic SRAM save checks. HX-422 has no cart SRAM; saves go through the
mailbox at save points.

## The 96 KB reflow

- **Not needed for path B.** It *is* needed for path A, and even then only at a 25 ms budget.
- Direct sibling: **STM32F401RET6** (same LQFP64 pinout, 96 KB SRAM, 512 KB flash), for +32 KB.
- If you're reflowing anyway, consider **STM32F411RET6**: 128 KB SRAM, 100 MHz, and ST markets it
  as pin-to-pin compatible with the F401. Check VCAP, BOOT0, and power pins against both
  datasheets before ordering. The firmware doesn't check `DBGMCU->IDCODE`; I grepped for it.
- **Reflow gotcha:** the vendored tree has **no STM32 bootloader**. `bootldr/` is LPC-only, and
  the mk3 loader sits at 0x08000000–0x0800BFFF. Before pulling the original chip, try dumping that
  range over SWD (it only works if readout protection isn't set). Otherwise you'll have to write
  your own loader.

## FMV cart release

The idea: during FMV the cart parks the SNES CPU in a WRAM routine. The routine spins on a cart
status read and DMAs "the current ring slot" during blanking. Outside FMV the SNES runs the game
from ROM normally.

**Why it's good:** FMV collapses to **SD → PSRAM ring (existing FPGA SD-DMA) → SNES DMA (existing
ROM read path)**. The only new logic is a window-base register. The FMV prep engine (624 LE) and
its BRAM staging go away, because the encoder bakes each frame in exactly the byte order the DMA
wants. PSRAM keeps up easily: GP-DMA reads one byte per 372 ns and PSRAM takes about 70 ns. Stock
sd2snes serves every game's DMA from PSRAM.

### Protocol

**Rule:** the CPU leaves ROM before the map changes, and the map is restored before the CPU
returns.

1. **Enter (CPU first).** The game `jml`s into a WRAM FMV loop and sets `NMITIMEN=0`. Only then
   does it write `ENTER_FMV` to the command mailbox. The cart may now remap the window.
2. **Per frame.** Poll `$4212` (HVBJOY) for vblank; that's a CPU register, so there's no cart
   traffic. Read the status register once, then GP-DMA from the **fixed** window address to VRAM
   and CGRAM. The FPGA points the window's base at the current ring slot, so the SNES source
   address never changes. The SNES then writes an ack to the mailbox so the FPGA and M4 can
   advance the ring. The ack is more robust than inferring completion from read counts.
3. **Exit (FPGA first).** Restore the ROM mapping, **then** present `RELEASE`. The WRAM loop sees
   it, restores NMI, and `jml`s back into ROM.

### Details to get right

- **Status must be an FPGA register**, served at fixed latency and never from PSRAM.
- **Use two explicit sentinels**, e.g. `HALT=$A5` (stay) and `RELEASE=$5A` (leave), and treat any
  other value as "keep waiting". "Anything not HALT" would read open bus, a glitch, or a loader
  default as a release.
- **Remap only a window bank the game never executes from.** Bank `$00` and the vectors then stay
  valid throughout, and a stray interrupt can't fetch a remapped vector. This also means the
  release is about *bandwidth and determinism*, not correctness of the map.
- **Add a watchdog exit** (a frame count or a button) so a hung M4 or FPGA can't lock the console
  in the loop forever.
- **FMV audio:** the M4 needs the audio bytes, and FPGA SD-DMA sends a block to the FPGA only.
  Lay out the container **sector-aligned**, with each frame as N video sectors (offloaded to the
  PSRAM ring) followed by M audio sectors (read by the M4, or also offloaded to a PSRAM audio ring
  for path B). At 15 fps, 22.05 kHz mono is about 2.9 KB/frame (6 sectors); 44.1 kHz stereo is
  23 sectors.
- **This doesn't change VRAM bandwidth.** The measured 6,064 B/vblank still applies, as do
  forced-blank letterboxing and the HBLANK siphon. The change is where the DMA source lives.

## Risks

1. **ROM execution plus FPGA PSRAM readers.** The 6b hazard was that a continuous reader corrupts
   SNES reads on `SNES_cycle_end` slots. The mixer is gone, but the strip, actor, and scene engines
   and the new M4 prefetch still read PSRAM while the SNES executes from it. They're bursty, like
   the base's MCU and DMA requestors, but re-verify with a `h2_probe`-style display test running
   *ROM-resident* code under load.
2. **SD→PSRAM DMA during ROM execution.** The stock engine seizes the bus; see
   [sd-dma.md](sd-dma.md). This blocks path B until the new engine exists.
3. **Stale bytes on M4 PSRAM reads.** See path B. The prefetch FIFO fixes it; this has to be
   proven before anything else is built.
4. **M4 stall above the FIFO depth.** Any blocking call clicks every voice. The SD rework and the
   main-loop audit handle this.
5. **SPI contention during FMV.** FMV refill handoffs, audio in, and audio out share one
   CS-framed link. The budget has room, but measure the worst frame.

## Suggested bench ladder

1. **FIFO sink core.** The M4 renders a sine and pushes it over SPI (TX DMA) into the audio FIFO,
   and it plays. This proves the output path and DAC-mastered pacing.
2. **PSRAM burst read.** The M4 reads a known pattern from PSRAM at 42 MHz while a ROM-resident
   SNES program runs a tight loop. Count mismatches. Add the prefetch FIFO if there are any.
3. **Bit-bang SD numbers.** Measure MB/s and the access-latency distribution with `sdn_gettacc` and
   a transfer timer, on the cards you'll ship.
4. **Port `audio_mixer.c` to the M4** and measure cycles per lane-sample with DWT `CYCCNT`.
5. **Resumable SD wait**, then 2 music + 6 SFX, path B.
6. **FMV release loop** with the window register and the two sentinels.
