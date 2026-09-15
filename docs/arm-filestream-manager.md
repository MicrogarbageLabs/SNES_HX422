# HX-422 ARM: file and stream manager

Status: **design. Nothing here is built.** This replaces the earlier ARM-mixer consideration, which
is in git history (commit `65aaa3a`); the mixer has since moved back into the FPGA
([mixer.md](mixer.md)).

## The job

The STM32 runs the stock sd2snes firmware plus two services. It holds no game logic, mixes no
audio, and never decides what's resident: the 65816 asks and the ARM carries it out.

| Service | What it does | Task |
|---|---|---|
| **File handles** | Two slots: OPEN, READ, WRITE, CLOSE between SD and PSRAM, plus LOAD and SPLIT_READ for loading audio ([file-api.md](file-api.md)) | T3, T8, T9 |
| **Stream slots** | Music A, music B and FMV: each keeps a PSRAM ring filled from an SD file | T9, T10 |
| **Clock** | Publishes the RTC's date and time into the `$2A00` window once a second, with a valid flag and a sequence byte, and sets the time on request ([api.md](api.md)) | T1 |
| **Stock duties** | The `load_rom` handshake, the snescmd hooks, the `fpga_test` ping, `sram_reliable` | already there |

The services get added to `firmware/sd2snes-hx422.patch` as their tasks land.

## Hardware

Measured facts carried over from the earlier analysis:

- **MCU:** STM32F401RCT6, 84 MHz, 64 KB SRAM.
- **Free SRAM:** HX-421's media firmware used 22.3 KB statically, which leaves about 38 KB after a
  4 KB stack. The file and stream services need a few KB of buffers, so **the 96 KB reflow isn't
  needed.**
- **SPI1 to the FPGA** runs at 42 MHz (5.25 MB/s raw). RX has DMA; TX is polled.
- **SD is bit-banged** on pins that happen to be the F401's SDIO pins. [sd-dma.md](sd-dma.md) has
  the SDIO rework.

## Getting SD data into PSRAM

There are two paths. Which one is safe depends on whether the SNES is reading PSRAM at the time.

| Path | How | Speed | Safe while the SNES runs from ROM? | Used for |
|---|---|---|---|---|
| **Stock SD DMA** | The FPGA clocks SD blocks straight into PSRAM (`ff_sd_offload`, as `load_rom` does), taking the whole PSRAM bus | Several MB/s | **No.** Only inside a bus release. | File loads, including sound effects and primed heads; the FMV stream, which runs as one long release |
| **Bounce through SRAM** | The ARM reads SD into an SRAM buffer, then writes it to PSRAM with `sram_writeblock` (SPI command `0x98`) | Limited by the SPI write path; measured at T9 | **Yes.** The writes go through the FPGA's slot arbiter, and the firmware waits for RDY after every byte. | Music ring refills during gameplay |

In-game music needs 176.4 KB/s for stream A plus 88.2 KB/s for stream B, about 265 KB/s in total.
That's about 5% of SPI1's raw rate, and less with mono streams.

**The reworked FPGA SD engine** in [sd-dma.md](sd-dma.md) writes PSRAM through the arbiter, which
would make the direct path safe during gameplay too. It's now optional: build it only if the bounce
path can't keep up.

## Nothing here is real-time any more

When the ARM mixed audio, any stall longer than its small output FIFO clicked every voice. That's
what drove the SD rework and the audit of blocking calls. Now:
- the FPGA mixer reads its own BRAM queues;
- the queue filler reads PSRAM;
- a stream starts from a primed head, and its ring then holds seconds of audio.

The SD spec's worst-case read latency (100 ms) is covered many times over. Bit-banged SD costs
some CPU time and blocks while it waits, and both are now tolerable. SDIO is an optimization, not
a requirement.

## Main loop

One cooperative loop: the stock in-game loop, plus:

1. **The file command block** (`$2B00`). If its sequence byte changed and the sentinel says BUSY
   (the SNES is parked), the ARM runs the file operation, writes the result and sets DONE.
2. **The stream command block,** a small block next to it (address fixed at T9). Stream commands
   don't need a release: start and stop are posted, and the 65816 carries on.
3. **One stream step.** It refills the emptiest ring by one bounded chunk, round-robin.
4. **The stock duties.** They can block briefly; the heads and rings cover it.

## Stream slots

| Slot | Voices | Rate per channel | Example ring (4 s) | Consumer position from |
|---|---|---|---|---|
| A | 0–1 stereo, or 0 mono | 44.1 kHz: 88.2 KB/s | 706 KB stereo | the mixer's queue filler |
| B | 2–3 stereo, or 2 mono | 22.05 kHz: 44.1 KB/s | 353 KB stereo | the mixer's queue filler |
| FMV | video ring; audio plays on A | about 580 KB/s in total | 48 × 38.8 KB ≈ 1.9 MB | the ISR, one quarter per field |

### The 65816 owns the memory, the ARM holds no stream state

The game loads the primed heads itself, as ordinary file loads (`hx_load_stream`, `hx_load_2ch`),
and places the rings (`hx_stream_ring`). Playback then works like this:

- **The head plays first.** The voice's segment chain in the queue filler plays the head, then moves
  to the ring ([api.md](api.md)). The ARM never touches the heads during playback; it has the
  head's duration (0.25 s by default) to open the file and deliver its first chunk.
- **One command carries everything.** `hx_music` posts:
  - the file path and data offset;
  - where to start reading: just past the head;
  - the length, loop start and block size;
  - the ring address and size (two rings for stereo);
  - for a linked intro, the loop file's path, data offset and head length.

  The ARM keeps state only while the stream plays.

### While a stream plays

- **Refills:** the ARM tops up the ring from SD, one bounded chunk per pass, round-robin with the
  other slots.
  - Stereo files are block-interleaved, so a chunk's left block goes to the left ring and its
    right block to the right ring.
- **Underrun guard:** the ARM publishes each ring's write position to the queue filler, as an FPGA
  register written over SPI. The filler never reads past it. If the ARM ever falls behind, the
  voice plays silence rather than stale audio.
- **Intro to loop:** the mixer makes the handoff, playing the loop head from PSRAM at the seam.
  Behind it, the ARM writes the rest of the intro into the ring, then carries straight on with the
  loop file from just past its head. The seam never waits on SD, and the intro can be any length.
- **Looping:** at the end of a loop, the ARM seeks back to the loop start. FatFs fast seek is
  already enabled, so there's no FAT walk, and the ring's slack covers the seek.
- **Stop:** when the 65816 posts stop, the ARM stops and acknowledges once no SD read is in flight.

## Reuse from HX-421

`firmware/audio/hx421_stream.c` in the HX-421 tree is the arbiter.
- **What it does:** bookkeeping only. It holds each ring's base and size, the write and file
  positions, a primed head and a priority (FMV above music), and issues at most one refill per
  call.
- **Testing:** it's host-tested against a mock SD and a simulated drain
  (`tools/hx421_stream_test.c`).
- **The seams:** everything hardware-specific goes through two platform seams, and those are the
  parts that change:

  | Seam | HX-421 | HX-422 |
  |---|---|---|
  | `offload()` | Stock SD DMA into PSRAM | The bounce path during gameplay; stock SD DMA inside a release (FMV) |
  | `read_ptr()` | The FPGA mixer's read position | The queue filler's ring position (T8 exposes it). The FMV consumer index comes from the ISR through the `$2A00` window. |

Besides the seams, it needs:
- a start offset past the heads;
- a loop point, instead of always looping to the data start;
- a linked next file, for intro → loop;
- splitting stereo blocks into two rings;
- publishing its write position.

Its own primed-head logic goes unused, because the heads now live in game-placed PSRAM.
`HX421_STREAM_MAX` is already 4, enough for A, B and FMV.

## File handles

The full design is in [file-api.md](file-api.md).
- **READ** and the two audio loaders use stock SD DMA, so they always run inside a release:
  - **LOAD** does open, read and close in one release (`hx_load_sfx`);
  - **SPLIT_READ** reads block-interleaved stereo into two destinations (`hx_load_2ch`).
- **WRITE** reads PSRAM through the slot arbiter and calls `f_write`.
- **Known risk:** the earlier analysis found that the MCU's PSRAM burst reads have no flow control,
  so a slot wait longer than one byte window could return a stale byte. T3's gate writes a file
  and compares it on a PC, which catches that.

## Where each part gets proven

| Task | Check |
|---|---|
| T3 | File READ/WRITE round trip, with the new file compared on a PC |
| T8 | A loaded sound effect plays from its segment chain, including a sustain loop |
| T9 | Music plays under a ROM game loop while the ROM checksums its own code every frame, which proves the bounce path doesn't disturb ROM fetches. Also: it starts instantly from its head; a linked intro hands off to its loop without a gap; forced lag frames cause no dropouts; and the bounce path's throughput is measured. |
| T10 | The FMV stream at about 580 KB/s inside one long release |
