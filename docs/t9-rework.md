# T9 rework: streams through BRAM, not PSRAM

Status: **scoped, nothing built.** This replaces the streaming half of T9. The core's segment
chains, rings, resident loops and the mixer are verified on the cart and are not touched.

Every figure below is either measured on the cart or read out of the current build
(`build/fpga/lean`, 1 Oct, 8,733 LE, 44/56 M9K) or the firmware sources. Where an earlier estimate
of mine was wrong, the correction is noted — two were wrong in the plan's favour.

## Why

Measured on the cart, 2 Oct:

| figure | value |
|---|---|
| PSRAM bounce path, two lanes (BURST) | **150 KB/s** |
| one lane (BURST) | 87 KB/s |
| needed, two lanes at 44.1 kHz | **176.4 KB/s** |
| share of ARM time in the SPI write half | **62%** (129 of 208 ticks) |

The path is ~17% short and the write half dominates. The cause is not SPI speed. Each PSRAM byte
costs a full slot round trip — `MCU_WRQ` raises a pending flag, drops `RDY`, waits for a slot
against the SNES's ROM fetches and the queue filler, writes, raises `RDY` — and PSRAM is 16 bits
wide, so a byte at a time wastes half of every access as well. ARM-side TX DMA cannot fix that: the
per-byte handshake *is* the arbitration backpressure.

The BRAM path has no handshake. `fpga_write_snescmd` is select, command, data, dummy, deselect —
no slot wait, no polling.

### How fast the BRAM path actually is

SPI runs at **42 MHz** — `stm32f4xx/spi.c:46` sets `SPI_CR1_BR = 0b000`, pclk/2, with pclk at
84 MHz. That is **5.25 MB/s** raw. (I had assumed 18 MHz from the mk3 LPC; the mk3-stm32 is more
than twice that.)

And `mcu_cmd.v:283` shows the snescmd MCU port **already auto-increments** its address after each
write. The firmware throws that away: `snescmd_writebyte` (`snes.c:510`) re-sends `set_addr` before
every byte, so each payload byte costs two CS transactions and six SPI bytes.

| form | SPI bytes per payload byte | rate | vs the 176.4 KB/s needed |
|---|---|---|---|
| as the firmware uses it today | 6 | ~875 KB/s | **5.0x** |
| `set_addr` once, then 3-byte writes | 3 | ~1.75 MB/s | 9.9x |
| a streaming command (data every byte) | ~1 | ~5 MB/s | 28x |

**The headroom is there before any new RTL.** Even the laziest possible use of a mechanism that
already exists and is already proven on this hardware clears the requirement five times over. So
the bulk streaming command is an optimisation, not a prerequisite — the risky part of this plan can
be deferred until after it works. And `spi_tx_block` already exists if we later want the burst
handed to DMA with no CPU cost per byte at all.

## Shape

    SD  --->  ARM SRAM ring  --SPI-->  stream BRAM  --->  filler  --->  queues  --->  mixer
              (~139 ms)                 (~23 ms)

The two buffers do different jobs, and separating them is the point:

- **The ARM SRAM ring absorbs SD latency.** That is the job the PSRAM ring was doing, and the only
  reason it had to hold seconds. `stm32f401.ld:16` gives 64 KB; the map file puts the end of `.bss`
  at `0x20005F18` against a stack top of `0x20010000`, so **~40 KB is free** below the stack. 12 KB
  per lane is 139 ms at full rate, comfortably past the SD spec's 100 ms worst-case read, and leaves
  ~16 KB for stack and growth.
- **The stream BRAM absorbs the ARM's service jitter only** — the interval between passes of the
  in-game loop, which is milliseconds. So it can be small, which is what makes this fit.

PSRAM leaves the audio path entirely for the streamed *body*. Resident spans and loops keep using it
unchanged — and so do the primed heads, which matter more here than they first appear.

### The primed head is the big buffer, and it stays in PSRAM

There are three buffers in this design, not two, and the third is the largest:

| buffer | lives in | covers | scale |
|---|---|---|---|
| stream BRAM | FPGA | ARM service jitter | ~23 ms |
| ARM SRAM ring | ARM | SD read latency | ~139 ms |
| **primed head** | **PSRAM** | **cold start: open + seek + first read** | **to be measured** |

A voice line triggered mid-scene has nothing to hide its cold start behind. The core starts playing
the instant it is triggered, so the head must play unaided for the whole of a file open, a seek and
a first read on a cold cache. Nothing about moving the ring into block RAM shortens that, because
none of it is the ring's fault — so **the head does not shrink in this rework, and it is sized by a
number an order of magnitude larger than the BRAM's.**

The arithmetic is simple enough to do once the latency is known: at 44.1 kHz mono, every 10 ms of
cold start is **441 samples, or 882 bytes, of head.** A 200 ms cold start is a 17.6 KB head. For N
pre-primed voice positions in one concatenated file that is N x 17.6 KB, which is why heads belong
in PSRAM — 16 MB absorbs dozens of them without noticing, while 4 M9K of block RAM would not hold
one.

Two consequences worth stating:

- **The segment chain already expresses this.** Segment 0 is the head: PSRAM, `more` set. Segment 1
  is the body: the stream BRAM, `ring` set. Because the BRAM source flag is **per segment** rather
  than per channel, a single voice reads its head out of PSRAM and then crosses into block RAM with
  no special case in the filler. The seam is the one the chain logic already handles, and the body
  simply has to start at the file offset where the head ended.
- **A head long enough is a head that may be the whole asset.** Any line shorter than the head
  length needs no streaming at all — it is an ordinary resident one-shot on the path the cart has
  already verified. That gives a natural threshold rather than two code paths fighting over short
  lines.

The cold-start latency has since been measured at 11.8 ms, so a head is about **1 KB**, or 601
bytes with the handle held open. See [Measured, 3 Oct](#measured-3-oct) below -- the 17.6 KB figure
above was a 200 ms guess and the real number is an order of magnitude smaller.

## What this deletes

Worth listing, because it is most of the value and all of it is code that has already bitten:

- the underrun guard registers (`$3C5A-5C`) and `guard_en`
- the per-channel read-position readback (`$3C60-63`) and its validity bit
- the `$2BA0` relay mailbox
- `hx_stream_pump()` and its once-per-frame latency in both directions
- the torn-read sequence protocol, the uninitialised-mailbox hazard and the stale-channel-readout
  hazard — three separate cart bugs, all artefacts of shuttling a write pointer through the 65816
  because the ARM cannot reach the audio registers

The FPGA tracks the write pointer itself, because the write auto-increments and the hardware
therefore *is* the pointer. Nothing has to be published, so nothing can tear, lag, or come up
uninitialised. The ARM reads the filler's read position back over SPI and needs no broker either.

## FPGA

### The buffer

One BRAM, **2048 samples x 16 bits = 4 M9K**, as two 1024-sample lanes selected by the top address
bit. 1024 samples is 23.2 ms at 44.1 kHz.

Two ports and no more: **ARM writes, filler reads.** That is a true dual-port M9K. A third port
would push all four blocks into logic, which is exactly how the scratch RAM cost the core its fit
earlier in bring-up — one address per port, always.

That rule is also why the ARM does **not** write the mixer queues directly, tempting as that is:
`q_ram` already has the filler writing and the mixer reading, and a third port there turns 18 M9K
into logic.

The snescmd BRAM cannot be reused either: it is 1,536 bytes (768 samples, a third of what is
needed) and its SNES port already carries the command blocks, so the filler would be a third port
there too. Only the *write mechanism* is borrowed.

### Registers (MCU/SPI side, new)

| command | does |
|---|---|
| `STREAM_ADDR` | set the write pointer: lane + sample offset |
| `STREAM_DATA` | write a byte, auto-incrementing — modelled directly on `mcu_cmd.v`'s `0xd2` |
| `STREAM_RDPOS` | read a lane's filler read position |

These sit on the MCU path by design, so the ARM reaches them directly; the relay exists only
because `hx_audio` is wired to the SNES bus alone. The later bulk form is the same command with the
byte-count case removed, so every byte from count 2 onward writes and increments.

### The filler

A fourth segment flag, **bit 3 = source is the stream BRAM** (joining ring, more, loop). `fs_flg` is
3 bits today and becomes 4. For such a segment:

- the read address is `f_off & 1023` within the lane's half, not `f_cur_src + f_off*2` in PSRAM;
- the read completes in a cycle or two with no arbitration, so `psram_req` is never raised;
- the filler must not read past the hardware write pointer — the same rule the guard enforced, but
  compared against a register in its own clock domain rather than a value relayed through two CPUs;
- **and it needs no yield window.** A BRAM read touches no PSRAM, so the 65816 need not be parked.
  That is the second large win: streams stop competing for the refill window, which is what
  currently holds the voice count to six against the handler's ~350 us.

This is a change to the filler's fetch path, the most delicate code in the project — it carries
three guards that each cost a cart session to find. All 55 existing negative controls must still
pass, and the new path needs its own.

## ARM firmware

`hx422_stream.c` keeps its structure; the seams change:

| seam | now | becomes |
|---|---|---|
| `offload` | `f_read` then `sram_writeblock` to PSRAM | `f_read` into the SRAM ring; a separate burst drains ring to stream BRAM |
| `read_samples` | the `$2BA0` mailbox, via the 65816 | `STREAM_RDPOS` over SPI, directly |
| `publish_guard` | writes the mailbox | **gone** — the hardware is the pointer |

Splitting `offload` in two is what lets SD latency hide: a long read fills the SRAM ring while the
BRAM keeps draining from what is already there. With the write half at 62% and the read at 38%,
decoupling them alone would lift capability from 150 to ~240 KB/s even before the BRAM path's own
~6x speedup.

**But the ring hides SD latency from the card, not from the loop.** The drain into BRAM runs once
per game-loop pass, so if one pass blocks 80 ms inside `f_read` the drain does not run for 80 ms
either, and a 23 ms buffer starves regardless of how much the SRAM ring is holding. Buffering alone
does not fix that; the reads also have to be **chunked**, so that no single pass blocks longer than
the BRAM covers. Concretely: cap each `offload` call at a read size whose worst-case duration fits
the buffer, and let the arbiter come back for more on the next pass rather than filling the ring in
one go. `RMAX US` on the T9 readout is the number that says how small that cap has to be.

## 65816 API

Smaller than it is now. `hx_music()` is unchanged — path, offsets, loop point, span and stride.
`hx_stream_pump()` goes away entirely, and `hx_stream_setup()` no longer takes a PSRAM ring address:
a streamed voice is a lane number.

## Budget

Per-RAM, from the current fit report — the part worth reading closely, because it changes the
conclusion I reached before checking:

| RAM | M9K | bits used | packing |
|---|---|---|---|
| `q_ram` (mixer queues) | **18** | 147,456 | full |
| `hx_engine` `stage` | **16** | 131,072 | full |
| `hx_engine` `scratch` | 2 | 16,384 | full |
| `snescmd_buf` | 1 | 8,192 | full |
| `hx_sys` `ram` | 1 | 8,192 | full |
| mixer `cfg_ram` | 1 | 4,096 | half |
| mixer `st_ram` | 1 | 2,048 | a quarter |
| `fs_len` | 1 | 1,536 | a sixth |
| `fs_src` | 1 | 1,472 | a sixth |
| mixer `pos_ram` | 1 | 384 | a twenty-fourth |
| `fs_flg` | 1 | **192** | a forty-eighth |
| | **44** | | |

Two things fall out:

1. **The three `fs_*` RAMs occupy 3 whole M9K to hold 3,200 bits.** A RAM that does not fill a block
   still takes one, and `fs_flg` is the worst offender in the design at 192 bits in a 9,216-bit
   block. Merged into one 64 x 51-bit RAM they fit in one block. **Recovers 2 M9K**, no functional
   change.
2. **`q_ram`'s 18 blocks are 18 because of the streams.** It holds 2x1024 + 14x512 = 9,216 samples
   (147,456 bits exactly) — channels 0 and 1 carry double-depth queues *for the stream lanes*. Once
   a stream is buffered in its own BRAM that depth is redundant; back at 512 the array is 8,192
   samples = 131,072 bits = 16 M9K. **Recovers another 2.**

So the honest budget is:

    44  current
    -2  merge the three fs_* RAMs
    -2  ch0/ch1 queues back to 512, now that streams buffer elsewhere
    +4  stream BRAM
    ---
    44  net zero

The feature costs no block RAM. I had written "48 and watch it" before reading the report; that was
wrong, and wrong in the direction that matters.

If T12/T14/T15 later need room, the lever is not the audio block at all: **`hx_engine`'s `stage` RAM
is 16 M9K, 29% of the device in one object.** Worth a look before anything else is cut. Dropping to
10 channels would free 6 M9K but cost six voices, and is a worse trade than either item above.

## Measured, 3 Oct

From the T9 loop meter on the cart, during a two-lane streaming run:

| figure | value | means |
|---|---|---|
| `COLD US` | 11,805 | cold start: START to first bytes in the ring |
| `OPEN US` | 4,988 | of which the open path (resolve + `f_open` + arbiter start) |
| `RMAX US` | 1,144 | longest single `f_read` of 512 bytes = **447 KB/s** read rate |
| `OV23` | **0** | no service gap reached 23.2 ms |
| `OV12` | climbing | gaps pass 11.6 ms repeatedly |

Three things settle:

1. **The primed head is ~1 KB, not the 17.6 KB sketched above.** 11,805 us at 44.1 kHz mono is 521
   samples, 1,041 bytes. With the file handle held open across a concatenated voice file the
   per-trigger figure is `COLD - OPEN` = 6,817 us, 301 samples, **601 bytes**. Since `OPEN` is 42% of
   the cold start, holding handles open is worth doing and nearly halves the head.
2. **Per-read chunking is not needed.** The worst single read is 1.14 ms, so the
   "an 80 ms read starves the buffer" hazard above does not occur on this card. The concern was
   real in principle and the measurement retires it. 447 KB/s also cross-checks the earlier split:
   2.24 us/byte of read against a 6.6 us/byte total is 34% read, against the 62% write measured
   independently.
3. **The stream BRAM must be 1024 samples a lane, 4 M9K.** `OV12` climbing rules out 512.

### Why that third number deserves less weight than it looks

The service gap is not an independent property of the loop — it is set by the bounce path being
slow, and the bounce path is what this rework deletes.

`hx422_stream.c:144` is `run = umin(a->chunk_bytes, room)`, and in steady state `room` is just what
playback consumed since the last service. So the gap feeds itself: the service moves what was
consumed, and moving it costs time in proportion. Stability needs
`consume_rate x bounce_cost < 1`, and today that product is `176,400 x 6.6e-6 = 1.16` — just over,
which is the starvation being measured. Remove the PSRAM write (62% of the time, ~6x faster into
BRAM) and the per-byte cost falls to about 2.4 us, the product to **0.42**, and the gap collapses
with it.

So **today's gap is measured on the path being removed, and overstates the post-rework gap.** The
call is still to build 1024 samples, because that is what the evidence supports and 4 M9K is
already in the net-zero budget — but after the rework, re-measure. If gaps then fall below 11.6 ms
the buffer halves to 2 M9K as a pure win, and the budget goes net negative after all.

If the margin turns out thin, the lever is `chunk_bytes` at `main.c:746`, currently 4096 and
documented in-tree as "a number to measure from rather than a considered choice". It bounds how
much one service call can move and therefore how long it can block, so lowering it lowers the worst
gap directly, for the cost of more calls over the same bytes.

## Risks, and what to measure first

- **The ARM's main-loop period is unmeasured**, and it sets the stream BRAM's minimum size. The loop
  does USB, CLI, cheats and the command block. Measure it *before* sizing the buffer — a tick
  counter around one pass is enough, and it is the one number the design rests on. If it comes in
  well under 11 ms the buffer halves to 2 M9K and the budget goes net negative.
- **The filler change is delicate.** Mitigation is the existing controls plus new ones for the BRAM
  source, the write-pointer limit and the no-yield path.
- **Three masters becomes two.** The ARM stops touching PSRAM during gameplay, which also retires
  the never-verified assumption in `arm-filestream-manager.md` that the bounce path is safe
  alongside the 65816 executing from PSRAM.

## Order

1. **Measure, on one cart run** (all four figures are on the T9 readout, rows 24-27): the ARM's
   service interval, which sizes the stream BRAM; the longest single `f_read`, which says how small
   the read chunks have to be; and the cold start, which sizes the primed head. Everything below
   depends on these, and any of them could change the sizing above.
2. Merge the three `fs_*` RAMs — recover 2 M9K before spending 4, and it is independent of
   everything else here.
3. Stream BRAM + `STREAM_ADDR`/`STREAM_DATA`/`STREAM_RDPOS`, with bench tests. Use the plain
   per-byte write first; at ~875 KB/s it is already 5x the requirement.
4. Filler: BRAM source flag, write-pointer limit, no-yield path. A control for each.
5. Firmware: the SRAM ring, the two-stage offload, the new seams.
6. Delete the guard, the relay, the mailbox and the pump.
7. T9 ROM: re-point at the new API. Keep BURST — it is the only honest throughput figure we have.
8. Only once streaming works end to end: ch0/ch1 queues back to 512, recovering the other 2 M9K.
9. Only if wanted: the streaming bulk command, and `spi_tx_block` with DMA. Not needed to ship.

Step 8 is last on purpose. It is listed in the budget as free, and it is — but it is the one change
here that touches a part the cart has already validated, so it goes in on its own, with the
queue-wrap tests, and never alongside the filler work. A regression then has one possible cause.
