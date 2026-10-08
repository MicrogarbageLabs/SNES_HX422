# T9 rework: streams through BRAM, with the drain off the game loop

Status: **steps 1-5 and 7 built; streaming confirmed working on the cart for one
lane-fill, then stalling. Three cart-only bugs found and fixed so far, below.**

### What the cart found that the bench could not

1. **The SPI guard was the bug, not the path.** `hx_spi_lock` counted
   `FPGA_SELECT`s, and stock `save_sram()` breaks that invariant two ways: a bare
   leading `FPGA_DESELECT()` underflowed the unsigned count to 255, and a `SELECT`
   with an error return before its `DESELECT` would have stuck it high. Replaced by
   reading the chip select line through `ODR`, which cannot leak and needs no stock
   code patched.

2. **The RDPOS readout never selected a channel.** `$3C60` reports whichever channel
   `$3C41` last named, so in two-lane mode it was showing channel 1. The instrument,
   not the fault -- the second time this project has been misled that way.

3. **The lane write address must be re-sent before every burst.** The FPGA cursor
   auto-increments but wraps at the end of the *whole buffer*, not at a lane end
   (`hx_stream_buf.v:146`). So lane 0's second burst landed at byte 2048 -- lane 1's
   base -- and counted against `wr_pos1`. Lane 0's write pointer then never moved,
   the filler saw itself level with it, and the voice went quiet after exactly one
   lane. `LANERD 1024 / LANEWR 2048` named it outright.

   `hx422_lane_addr()` already computed the correctly wrapped address and a host
   test already asserted it ("after which it wraps to the lane's base"). The gap was
   that `main.c` never called it per burst -- which no unit test of the helper can
   catch, and worth remembering as the shape of the next one.

   A later hardening option: wrap `wa` within the lane in the RTL, so a lane can
   never be written by its neighbour's overrun and the address never needs sending.
   Deferred because it costs a resynthesis and the firmware fix is complete alone.

4. **The starve catch-up deadlocks a lane** — the root cause of "plays once and goes
   quiet", and the last of the four. `hx_audio.v:872` drags `f_off` to the mixer's
   position when the mixer outruns the filler. For a PSRAM source that is correct
   recovery: a file has data at any offset, so skip what was missed and carry on. A
   lane only holds what the ARM has written, so the read head lands at or past
   `f_wrpos`, `f_wahead` reads false for ever and the filler stops; meanwhile
   `str_rdpos` still holds the last *fetched* offset, so the ARM computes
   `lane_wr - rdpos`, sees a full lane and stops writing. Both sides individually
   correct, jointly stuck, and one starve makes it permanent.

   Fixed in `F_DEC` rather than beside the catch-up in `F_SYNC`, because `f_lane_q`
   is *assigned* in `F_SYNC` — `f_wrpos` there still selects the previous channel's
   lane, and taking the lane from `f_cur_src[0]` instead would put a segment-RAM
   output into a one-cycle decision, the shape that has cost this core four timing
   fixes. By `F_DEC` everything the clamp reads is a flop.

   Behaviour change: a starved lane voice resumes at the **newest written sample**,
   not at the mixer's position. Right for a live stream — drop the stale audio and
   stay in sync — so a lag spike is a brief discontinuity instead of silence.
   PSRAM voices are untouched; the clamp is gated on `f_bram`.

### What the test suite could not have caught, and now can

Two gaps let this reach hardware, and both are worth keeping in mind for the rest of
the rework:

- **`str_rdpos0` was never wired into the audio bench at all.** The number the ARM
  bases its entire room calculation on was not observable from any testbench.
- **No lane test ever starved the filler.** Every one keeps it fed, and the fault
  only exists after a starve.

The new checks were mutation-verified, which mattered: the obvious one — "a starved
lane voice resumes fetching once refilled" — **passes with the clamp removed**,
because the refill moves the write pointer past the overshot offset and the filler
recovers unaided. Only the two *distance* checks catch it. Reading the PASS would
have meant shipping with the clamp untested.

A third instrument trap, after `HX_MIX_REQS` and `f_rdoff[9:0]`: the first version of
the recovery test counted `FILL_REQ`, which is the PSRAM request line — a BRAM fetch
never raises it, as the check two lines above it exists to prove. It now counts
`ACCESSES`, which counts a fetch that actually landed.

### Still open

`f_drain > f_pos` at `hx_audio.v:872` is a bare comparison of two wrapping 24-bit
counters — the same distance-versus-comparison trap, now the fifth in this core. At
44.1 kHz those wrap every ~380 s, so a long music track will hit it. Left alone
deliberately: changing it alters starve recovery for PSRAM voices too, and mode L
currently passes on hardware. It belongs in its own change with its own test. This replaces the streaming half of T9. The
core's segment chains, rings, resident loops and the mixer are verified on the cart and are not
touched.

Every figure here is measured on the cart, read out of the current build (`build/fpga/lean`, 1 Oct,
8,733 LE, 44/56 M9K), or taken from the firmware sources with a file and line.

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
wide, so a byte at a time wastes half of every access as well. ARM-side TX DMA cannot fix *that*:
the per-byte handshake **is** the arbitration backpressure.

The BRAM path has no handshake. `fpga_write_snescmd` is select, command, data, dummy, deselect — no
slot wait, no polling.

### How fast the BRAM path is

SPI runs at **42 MHz** — `stm32f4xx/spi.c:46` sets `SPI_CR1_BR = 0b000`, pclk/2, pclk at 84 MHz.
That is **5.25 MB/s** raw.

And `mcu_cmd.v:283` shows the snescmd MCU port **already auto-increments** its address after each
write. The firmware throws that away: `snescmd_writebyte` (`snes.c:510`) re-sends `set_addr` before
every byte, so each payload byte costs two CS transactions and six SPI bytes.

| form | SPI bytes per payload byte | rate | vs 176.4 KB/s |
|---|---|---|---|
| as the firmware uses it today | 6 | ~875 KB/s | **5.0x** |
| `set_addr` once, then 3-byte writes | 3 | ~1.75 MB/s | 9.9x |
| a streaming command, data every byte | ~1 | ~5 MB/s | 28x |

Throughput is therefore not the hard part, and never was after the first row of that table. **The
hard part is latency**, which the rest of this document is about.

## Shape

    SD ──► ARM SRAM ring ──DMA/SPI──► stream BRAM ──► filler ──► queues ──► mixer
           (~139 ms)        ▲          (23.2 ms)
                            │
                  SysTick, every 10 ms —
                  NOT the game loop

Three buffers, each answering a different number. Getting these confused is the main way to
mis-size this thing, so they are worth stating plainly:

| buffer | lives in | covers | size |
|---|---|---|---|
| primed head | PSRAM | cold start: open + seek + first read | **~1 KB** (measured) |
| ARM SRAM ring | ARM SRAM | SD read latency and its outliers | 12 KB/lane = **139 ms** |
| stream BRAM | FPGA | **the drain interval, nothing else** | 1024 samples = **23.2 ms** |

**Two streamed lanes, and that number is set by ARM SRAM, not by block RAM.**
`stm32f401.ld:16` gives 65,424 bytes; the map puts `.data` at 1,032, `.ahbram` at 8,992 and
`.bss` at 14,256, so **40.2 KB is free** and the heap and stack share it. Two 12 KB rings take
24 KB and leave ~16 KB, which is comfortable. Four would need 48 KB, which does not exist --
an earlier draft of this document said 12 KB a lane while the lane count was rising, and the
two were never multiplied together.

Since the MCU write path is a lane's only writer, a lane with no ring behind it cannot be fed
at all: it would be unused address space rather than latent capability. So the lane count
follows the ring count, and both are two.

`stm32f401.ld:16` gives 64 KB of SRAM; the map file puts the end of `.bss` at `0x20005F18` against
a stack top of `0x20010000`, so ~40 KB is free below the stack. 12 KB a lane is 139 ms at full
rate, past the SD spec's 100 ms worst-case read, and leaves ~16 KB for stack and growth.

PSRAM leaves the audio path for the streamed *body*. Resident spans, resident loops and the primed
heads all keep using it, unchanged.

## The drain must not live in the game loop

This is the part the first draft of this plan got wrong, and it is the reason the design has an ISR
in it at all.

The two-stage split — SD into SRAM, SRAM into BRAM — only works if the two stages can run
*independently*. Put both in one sequential main-loop pass, as the first draft did, and a stall in
stage 1 pauses stage 2: the loop sits inside `f_read`, nothing moves bytes into the BRAM, and the
BRAM starves. **The ring's 139 ms of depth cannot help, because during the stall nothing is
draining it.** The depth is there; the mover is not.

That coupling, not SD itself, is what set the buffer size. Measured on the cart with the drain in
the loop, the worst service gap was **18.4 ms against a 23.2 ms buffer — 79% utilised**, and that
18.4 ms is a property of one SD card on one day. Sizing a block RAM against it would be sizing
against the slowest card any user ever plugs in, and covering the spec's 100 ms worst case needs
4,410 samples a lane, about **16 M9K against the 12 we have free.** There is no affordable buffer
that survives a worst-case stall while a blocking read shares the loop.

So decouple it. The drain runs from **SysTick, every 10 ms**, and the buffer then sizes against a
hardware tick instead of a card:

| drain runs from | worst interval | what the number depends on |
|---|---|---|
| game loop | 18.4 ms measured | the SD card, unbounded |
| **SysTick** | **10 ms** | the tick, and nothing else |

The ring then genuinely does the job it was put there for: absorb SD variance, while the drain
keeps feeding the BRAM straight through a stalled read.

### Why this is safe on this part

Two independent peripherals, which is what makes it work at all:

- The FPGA is on **SPI1**, a hardware peripheral (`config-mk3-stm32:149`).
- The SD card is **bit-banged on GPIO** — `sdnative.c` toggles `SD_CLKREG` with `__NOP()`/`__DSB()`
  padding, and contains **no DMA at all**.

So there is no SD DMA to contend with, and the ISR can push SRAM into the stream BRAM while the
main loop is parked inside a stalled SD read.

What the F401's multi-AHB bus matrix does arbitrate: accesses to *different* slaves run genuinely
in parallel; accesses to the *same* slave are round-robin per cycle. The TX DMA touches SRAM1
(read) and APB2/SPI1 (write); the bit-banged SD touches GPIOC on AHB1 and its SRAM1 buffer. **The
only overlap is SRAM1**, and SPI1 at 42 MHz wants a byte every 190 ns, so with word-sized memory
reads the DMA steals roughly **1 SRAM cycle in 63, about 1.6%.**

And that is safe rather than merely small, because the **SD clock is software-generated**. A cycle
lost to arbitration stretches it, and SPI-mode SD has no minimum clock rate and tolerates arbitrary
stretching — so bus contention cannot corrupt an SD transfer, only make it imperceptibly slower.
This would need much more care if SD were on SDIO with hardware timing. It is not.

### What the ISR actually does

Not byte-pushing. It sets up a DMA and returns:

1. work out how many bytes to move (SRAM ring fill against BRAM space), clamped at the ring's wrap;
2. assert CS, poll out the command and address bytes — a few microseconds;
3. point DMA2 at the ring: `PAR = &SPI1->DR`, `M0AR` = ring tail, `NDTR` = count, memory-to-
   peripheral, `MINC`, enable; set `SPI_CR2_TXDMAEN`;
4. return.

A DMA-complete interrupt deasserts CS and advances the ring tail. So the periodic ISR is **~2 us of
register writes, not 2 ms of byte-pushing** — the obvious objection to doing this in an interrupt
goes away.

Three implementation notes:

- **`SysTick_Hook()` already exists for this.** `timer.c:22` defines it weak and noinline and
  `timer.c:48` calls it at the end of `SysTick_Handler`; nothing overrides it today. Defining a
  strong `SysTick_Hook()` in `main.c` hooks the drain in with **no patching of the handler**, and
  `main.c` is already a patched file, so this adds no new one.
- **DMA2 Stream 0 is taken.** `spi.c:159` uses it for SPI1_RX. TX goes on **DMA2 Stream 3 or 5,
  channel 3**, both of which map to SPI1_TX on the F401.
- **A burst split across ticks costs nothing**, because the FPGA's write pointer auto-increments:
  the next burst resumes exactly where the last ended. So clamping at the ring wrap needs no
  special case.

This is also what makes the streaming bulk command **load-bearing rather than optional**. Draining
10 ms of four lanes at full rate is 3,528 bytes: byte-at-a-time that is 4.0 ms per tick, **40% of
the CPU sitting in an interrupt**, which is not acceptable. As a single DMA burst it is 0.71 ms the
CPU does not participate in. The bulk command is simply the natural format for that burst, and
every lane added makes it less optional rather than more. (Four lanes at full rate at once is the
worst case and the one to size for; voice acting at 22.05 kHz halves its share, and in practice
only the two music lanes stream continuously.)

### The one new contention to manage

Not the bus — **SPI1 itself.** The main loop also drives it for FPGA access, including
`spi_rx_block`, which already owns DMA2 Stream 0. Two masters on one peripheral needs a guard: the
main loop sets a flag around its FPGA transactions and the ISR skips its tick if the flag is set.
Transactions are microseconds, so skips are rare, and a 23.2 ms buffer against a 10 ms tick absorbs
a skipped tick without noticing.

That headroom is the argument for keeping 1024 samples rather than trimming to 512. At a guaranteed
10 ms drain interval, 512 samples (11.6 ms) is 1.16x and 1024 (23.2 ms) is 2.3x. The 2 M9K saved is
not worth spending the entire margin on ISR jitter and skipped ticks.

## Measured, 3 Oct

From the T9 loop meter, two-lane streaming run, drain still in the game loop:

| figure | value | means |
|---|---|---|
| `LMAX US` | 18,441 | worst gap between services — **the reason for the ISR** |
| `COLD US` | 11,805 | cold start: START to first bytes in the ring |
| `OPEN US` | 4,988 | of which the open path (resolve + `f_open` + arbiter start) |
| `RMAX US` | 1,144 | longest single 512-byte `f_read` = **447 KB/s** read rate |
| `OV23` | 0 | no gap reached 23.2 ms |
| `OV12` | climbing | gaps pass 11.6 ms repeatedly |

Four things settle:

1. **The primed head is ~1 KB.** 11,805 us at 44.1 kHz mono is 521 samples, 1,041 bytes. With the
   file handle held open across a concatenated voice file the per-trigger figure is
   `COLD - OPEN` = 6,817 us, 301 samples, **601 bytes**. `OPEN` being 42% of the cold start makes
   holding handles open worth doing on its own.
2. **`RMAX` does not generalise, and must not be used as a bound.** 1.14 ms is one card, nearly new,
   read-only, on an unfragmented file — close to the *best* case. Controllers do wear-levelling and
   block remapping at unpredictable moments, and that varies by card, by fill level and by age.
   `RMAX` shows the path is not inherently slow; it bounds nothing about other cards. This is
   precisely why the drain is decoupled rather than the reads chunked: **chunking cannot help**, a
   512-byte read is already the smallest unit and is exactly the read that can stall.
3. **447 KB/s cross-checks the earlier split independently.** 2.24 us/byte of read against a
   6.6 us/byte total is 34% read, against 62% write measured separately. Two measurements agreeing
   is reason to trust both.
4. **The stream BRAM is 1024 samples a lane** — sized on the 10 ms tick with margin for skipped
   ticks, rather than on `LMAX`. Two lanes of that is 4 M9K -- see the buffer section for why
   two and not four.

### The gap was self-inflicted, which is worth knowing

`hx422_stream.c:144` is `run = umin(a->chunk_bytes, room)`, and in steady state `room` is just what
playback consumed since the last service. So the gap feeds itself: the service moves what was
consumed, and moving it costs time in proportion. Stability needs `consume_rate x bounce_cost < 1`:

| path | per-byte cost | product |
|---|---|---|
| today, through PSRAM | 6.6 us | **1.16** — just over, and this *is* the measured starvation |
| after, into BRAM | ~2.4 us | **0.42** |

That 1.16 is the 17% shortfall showing up from a second direction. It also means the measured
18.4 ms gap is partly an artefact of the slow path being deleted — but that is now beside the
point, because with the drain on SysTick the buffer does not size against the gap at all.

If the margin ever does need trimming, the lever is `chunk_bytes` at `main.c:746`, currently 4096
and documented in-tree as "a number to measure from rather than a considered choice". It bounds how
much one service call can move, and therefore how long it can block.

### A side effect worth collecting

Measuring the collider's frame budget ([engine-budget.md](engine-budget.md)) showed that the audio
fill window, not the engines, is the largest single claimant on frame time: 929 us at 14 voices
against the collider's 235. Moving the two stream lanes into BRAM removes 1,468 samples a frame
from that window — **232 us of frame time back to the game**, on top of the 17% throughput shortfall
this rework exists to fix. That was not among the reasons for doing it, and it is a bigger prize
than the whole collider costs.

Further: 15.2 clocks a sample against a 7-clock PSRAM floor is ~8 clocks of filler FSM per sample.
Closing that would recover up to ~400 us more. Out of scope here, but it is the cheapest frame time
in the design and it is in a block already built and verified.

## What this deletes

Most of the value, and all of it code that has already bitten:

- the underrun guard registers (`$3C5A-5C`) and `guard_en`
- the per-channel read-position readback (`$3C60-63`) and its validity bit
- the `$2BA0` relay mailbox
- `hx_stream_pump()` and its once-per-frame latency in both directions
- the torn-read sequence protocol, the uninitialised-mailbox hazard and the stale-channel-readout
  hazard — three separate cart bugs, every one an artefact of shuttling a write pointer through the
  65816 because the ARM cannot reach the audio registers

The FPGA tracks the write pointer itself, because the write auto-increments and the hardware
therefore *is* the pointer. Nothing has to be published, so nothing can tear, lag or come up
uninitialised. The ARM reads the filler's read position back over SPI and needs no broker either.

## FPGA

### The buffer

One BRAM, **2048 samples x 16 bits = 4 M9K**, as **two** 1024-sample lanes. Lane 0 and lane 1
carry stereo music, or mono music on one and triggered voice acting on the other.

Two is the cheap case because **2,048 words is a power of two**. Three or four lanes both cost
**8** M9K, not the 6 the bit total implies for three: the address is 12 bits and the fitter
allocates the power-of-two depth the address width implies, so 3,072 words occupy the same eight
blocks as 4,096.

Four lanes were briefly taken on exactly that reasoning -- if three cost eight, the fourth is
free. It is free in block RAM and **not free in ARM SRAM**, which is what actually limits the
lane count: two 12 KB rings fit in the 40.2 KB available and four do not. Trimming back to two
banked 4 M9K for the engines still to be built, which is worth more than two lanes nothing can
feed.

### Predicting M9K cost needs two rules, not one

This is the second time an M9K estimate has come in wrong, and the two failures are different:

| rule | what it cost | where |
|---|---|---|
| an M9K is at most **36 bits wide**, so a wider word takes more blocks however shallow | the `fs_*` merge recovered 1 M9K, not the 2 claimed | step 1 |
| the fitter allocates the **power-of-two depth** the address width implies, not the depth declared | three lanes cost 8 M9K, not 6 | step 2 |

Reasoning from total bits alone gets both wrong. A fit is cheap; run
`fpga/hx422_lean/synth/run-synth.ps1` before quoting a number.

Two ports and no more: **ARM writes, filler reads.** That is a true dual-port M9K. A third port
would push all four blocks into logic, which is how the scratch RAM cost the core its fit earlier
in bring-up — one address per port, always.

That rule is also why the ARM does **not** write the mixer queues directly, tempting as it is:
`q_ram` already has the filler writing and the mixer reading, and a third port there turns 18 M9K
into logic. The snescmd BRAM cannot be reused either — 1,536 bytes is 768 samples, a third of what
is needed, and its SNES port already carries the command blocks. Only the *write mechanism* is
borrowed from it.

### Registers (MCU/SPI side, new)

| command | does |
|---|---|
| `STREAM_ADDR` | set the write pointer: lane + sample offset |
| `STREAM_DATA` | write a byte, auto-incrementing — modelled on `mcu_cmd.v`'s `0xd2` |
| `STREAM_BURST` | as `STREAM_DATA` but every byte from count 2 onward writes and increments, so a whole DMA burst lands under one CS |
| `STREAM_RDPOS` | read a lane's filler read position |

These sit on the MCU path by design, so the ARM reaches them directly; the relay exists only
because `hx_audio` is wired to the SNES bus alone.

### The filler

A fourth segment flag, **bit 3 = source is the stream BRAM** (joining ring, more, loop). `fs_flg`
is 3 bits today and becomes 4. For such a segment:

- the read address is `f_off & 1023` within the lane's half, not `f_cur_src + f_off*2` in PSRAM;
- the read completes in a cycle or two with no arbitration, so `psram_req` is never raised;
- the filler must not read past the hardware write pointer — the rule the guard used to enforce,
  but against a register in its own clock domain rather than a value relayed through two CPUs;
- **and it needs no yield window.** A BRAM read touches no PSRAM, so the 65816 need not be parked.
  Streams stop competing for the refill window, which is what holds the voice count to six against
  the handler's ~350 us.

This is a change to the filler's fetch path, the most delicate code in the project — it carries
three guards that each cost a cart session to find. All 55 existing negative controls must still
pass, and the new path needs its own.

### The head/body seam needs no new mechanism

The segment chain already expresses it. Segment 0 is the head: PSRAM, `more` set. Segment 1 is the
body: stream BRAM, `ring` set. Because the BRAM source flag is **per segment** rather than per
channel, a voice reads its head out of PSRAM and crosses into block RAM on the seam the chain logic
already handles. The body simply has to start at the file offset where the head ended.

A corollary worth having: **any line shorter than the head length needs no streaming at all.** It
is an ordinary resident one-shot, on the path the cart has already verified. That is a natural
threshold rather than two code paths arguing over short lines.

### What the two lanes are for

| lane | typical use |
|---|---|
| 0 | music, left — or mono music, freeing lane 1 |
| 1 | music, right — or triggered voice acting from a concatenated file, with a primed head per position |

So it is stereo music, **or** mono music plus voice acting, not both. That is the trade two lanes
buys, and it is bounded by ARM SRAM rather than block RAM: a third ring would need 12 KB that is
not there.

A lane can also be used as a ring **smaller** than the lane, which the bench verifies at 512
samples inside a 1,024-sample lane. Two 512-sample rings in one lane would give three streams at
the cost of halving that lane's jitter budget from 23.2 ms to 11.6 -- against a 10 ms drain tick
that is 1.16x and too thin to rely on, but it exists if a scene ever needs it.

A streamed voice spends two of its four chain segments: **segment 0 is the head in PSRAM** with
`more`, **segment 1 is the lane in BRAM** with `ring`. A streamed intro-to-loop needs no third
segment, because the ARM makes the handover by seeking to the loop point and carrying on writing
into the same ring -- the core only ever sees a ring. A *resident* intro-to-loop is the same shape
with both segments in PSRAM, the body carrying `loop` so it may be any length.

One latency property, since it is not obvious from the diagram: the head lives in PSRAM, so
fetching it is release-gated like any other PSRAM read. A voice triggered mid-scene cannot pull its
head until the next yield window, which puts **up to one frame between trigger and audible**. The
head is only ~48 us of window (301 samples x 15.2 clocks) against the ~982 us a gameplay frame has
(see [engine-budget.md](engine-budget.md)), so this is latency and not bandwidth. It also cannot be
designed away by pre-staging the head into BRAM: the head exists precisely to cover the ARM's cold
start, so if the ARM had to write it first there would be no head.

## ARM firmware

`hx422_stream.c` keeps its structure; the seams change:

| seam | now | becomes |
|---|---|---|
| `offload` | `f_read` then `sram_writeblock` to PSRAM | `f_read` into the SRAM ring, from the game loop |
| *(new)* drain | — | SRAM ring to stream BRAM by DMA, from `SysTick_Hook()` |
| `read_samples` | the `$2BA0` mailbox, via the 65816 | `STREAM_RDPOS` over SPI, directly |
| `publish_guard` | writes the mailbox | **gone** — the hardware is the pointer |

The split is the whole design: the game loop owns the card, the ISR owns the drain, and neither
waits for the other.

## 65816 API

Smaller than it is now. `hx_music()` is unchanged — path, offsets, loop point, span and stride.
`hx_stream_pump()` goes away entirely, and `hx_stream_setup()` no longer takes a PSRAM ring
address: a streamed voice is a lane number plus a head.

## Budget

Per-RAM, from the current fit report:

| RAM | M9K | bits used | packing |
|---|---|---|---|
| `q_ram` (mixer queues) | **18** | 147,456 | full |
| `hx_engine` `stage` | **16** | 131,072 | full |
| `hx_engine` `scratch` | 2 | 16,384 | full |
| `snescmd_buf` | 1 | 8,192 | full |
| `hx_sys` `ram` | 1 | 8,192 | full |
| mixer `cfg_ram` | 1 | 4,096 | half |
| mixer `st_ram` | 1 | 2,048 | a quarter |
| `fs_ram` (merged, was 3 RAMs) | 2 | 3,200 | see below |
| mixer `pos_ram` | 1 | 384 | a twenty-fourth |
| | **43** | | |

Two things fall out:

1. **The three `fs_*` RAMs occupied 3 whole M9K to hold 3,200 bits**, because a RAM that does not
   fill a block still takes one — `fs_flg` was the worst offender in the design at 192 bits in a
   9,216-bit block. Merged into one array (**done**, 5 Oct), they take **2**, so this recovered
   **1 M9K, not the 2 first claimed here.**

   The reason the first estimate was wrong is worth recording, because it applies to every future
   packing decision on this part: **an M9K is at most 36 bits wide.** Its legal shapes are
   8192x1 through 256x36, so a word wider than 36 bits needs more than one block however few words
   there are. The merged entry is `flg(3) + len(24) + src(24)` = 51 bits, so it takes
   `ceil(51/36)` = 2 blocks and total-bits arithmetic (3,264 against 9,216) never came into it.
   Splitting the fields differently does not help — `src` alone is 24 and `len+flg` is 27, one
   block each, still 2 — so 2 is the floor for this structure unless the field widths shrink,
   which would be a functional change.
2. **`q_ram`'s 18 blocks are 18 because of the streams.** It holds 2x1024 + 14x512 = 9,216 samples
   (147,456 bits exactly) — channels 0 and 1 carry double-depth queues *for the stream lanes*; back
   at 512 the array is 8,192 samples = 131,072 bits = 16 M9K. **Recovers another 2.**

   But **not unconditionally**, and the first draft of this section was wrong to call it free. Queue
   depth is set by the *refill interval*, not by where the data comes from: 512 samples is 11.6 ms
   at 44.1 kHz, shorter than a 16.6 ms frame, so a once-per-frame yield window starves a full-rate
   voice. That is exactly why ch0/ch1 are 1024 (23.2 ms) today. The shrink is only safe **because**
   a BRAM-sourced filler needs no yield window and can top up continuously. If that part of the
   design were dropped, this 2 would go back and the rework would be net +3.

Unlike `fs_ram`, the queue shrink is bound by depth rather than width: `q_ram` is 16 bits wide, so
an M9K holds 512 words of it, and 9,216 words is exactly 18 blocks against 8,192 words' 16.

So, with the merge measured rather than estimated:

    44  current
    -1  merge the three fs_* RAMs          (DONE, measured: 43/56, +0.174 ns)
    -2  ch0/ch1 queues back to 512, now that streams buffer elsewhere
    +4  stream BRAM, two lanes              (DONE, fitted)
    ---
    45  net +1

**Not net zero** — that claim rested on the merge recovering 2, which the 36-bit width limit rules
out. 45 of 56 leaves **11 blocks free**, and T12, T14 and T15 are all still to come.

The plan's projection of 43 M9K for the finished core is stale either way: the core is at 43
*before* the stream buffer. `hx_engine`'s `stage` RAM is 16 M9K on its own, 29% of the device in
one object, and that is where to look first if the remaining 11 bind.

If T12/T14/T15 later need room, the lever is not the audio block at all: **`hx_engine`'s `stage`
RAM is 16 M9K, 29% of the device in one object.** Worth a look before anything else is cut.
Dropping to 10 channels would free 6 M9K but cost six voices, and is a worse trade than either item
above.

## Risks

- **The filler change is delicate.** Mitigation is the existing 55 controls plus new ones for the
  BRAM source, the write-pointer limit and the no-yield path.
- **SPI1 now has two masters.** The guard flag is the mitigation and the buffer's 2.3x headroom is
  the backstop. The failure mode to watch for is a *long* main-loop transaction — `spi_rx_block`
  busy-waits, so a ROM load could hold SPI1 for many ticks. That does not happen during gameplay
  streaming, but it wants an assertion rather than an assumption.
- **DMA completion handling is new code in an interrupt.** A missed completion leaves CS asserted
  and wedges SPI1 for everything. Wants a watchdog: if a burst has not completed by the next tick,
  force CS high and resynchronise from `STREAM_RDPOS`.
- **Three masters becomes two.** The ARM stops touching PSRAM during gameplay, which also retires
  the never-verified assumption in `arm-filestream-manager.md` that the bounce path is safe
  alongside the 65816 executing from PSRAM.

## Order

1. ~~Merge the three `fs_*` RAMs~~ — **DONE, 5 Oct.** Recovered **1** M9K, not 2 (43/56), timing
   +0.174 ns, all 57 negative controls catching. The suite needed three repairs to get there, and
   one of them mattered beyond this step: `run-tb.sh` checked that each mutant actually changed the
   file with `cmp -s`, but `cmp` is not installed in this MSYS2, so it returned "command not found"
   — non-zero, read as "the files differ" — and every mutant was reported as applied whether it was
   or not. Now `md5sum`. Behind that were two stale controls that had never applied, one of which
   then proved *vacuous* when re-pointed: every `rdpos` test used a single-segment voice, where the
   segment base is zero and the subtraction under test cannot be wrong. That needed a new test with
   a seam in it, which is the first real coverage the read position has had.
2. ~~Stream BRAM + `STREAM_ADDR`/`STREAM_DATA`/`STREAM_BURST`/`STREAM_RDPOS`~~ — **DONE, 6 Oct.**
   `hx_stream_buf.v` and `hx_stream_cmd.v`: four lanes, 8 M9K, +4.985 ns, 243 LE. The command
   decode sits *beside* `mcu_cmd`'s `casex` rather than inside it, so every stock command the
   firmware depends on carries no risk, and the read path muxes in `main.v`. Two benches check
   properties rather than round-trips: that `wr_pos` moves on the sample and not the byte, that a
   burst resumes without a fresh address (the drain is split across ticks), that both write forms
   agree about where a byte lands, and that a write opcode does not claim MISO. `STREAM_RDPOS`
   returns zero until step 3 gives the filler a read position to report.
3. ~~Filler: BRAM source flag, write-pointer limit~~ — **DONE, 6-7 Oct.** Four-bit segment flags,
   the lane as the segment's `src`, and the hardware write pointer in place of the guard. Five
   controls, 90 bench checks. Integrated into `main.v` and the core closes at **+0.159 ns, 46/56
   M9K** — after a first attempt failed at −0.494 because `f_wrpos` muxed on a slice of the segment
   RAM's *output*, which is the fourth time this core has hit that shape and the fourth time a
   registered copy one state earlier fixed it (`f_lane_q`, beside `f_flg_q` and `f_len_q`).
   **The no-yield path is NOT done** and is deliberately separate: `F_IDLE` still gates on `yield`,
   so a lane voice works but still waits for a window. It buys voice-count headroom, not
   correctness, and it is the change most likely to perturb the existing controls.
4. ~~Firmware, game-loop side~~ — **DONE.** `f_read` lands straight in the ring; the bounce through
   `hx_buf` is gone with the PSRAM write that needed it. The arbiter is reused unchanged except for
   one relaxation: its ring no longer has to be a power of two, because that requirement belonged
   to the *core* masking a PSRAM ring. Keeping it would have cost 46 ms of latency cover (12 KB and
   139 ms, rounded down to 8 KB and 93 ms) for nothing.
5. ~~Firmware, ISR side~~ — **DONE, and simpler than planned.** `SysTick_Hook()` drains with one
   `STREAM_BURST` per lane and **no DMA**: 10 ms of two lanes is 1,764 bytes, which at 42 MHz is
   ~336 us, 3.4% of the tick. DMA would take that to about nothing but adds a completion interrupt,
   a wedged-transfer watchdog and a second user of DMA2, and 3.4% does not justify them yet. The
   burst is already the right shape for DMA when it does.
   The SPI1 guard is real and necessary: `hx_spi_lock` is raised by the `FPGA_SELECT` macros in
   `fpga_spi.h`, so it covers every transaction in the firmware rather than the few the game loop
   happens to use. Checking it in the ISR is not a race, because SysTick *preempts* the main loop —
   a count seen clear cannot be taken until the ISR returns.
6. Delete the guard, the relay, the mailbox and the pump.
7. ~~T9 ROM: re-point at the new API~~ — **DONE, 7 Oct**, and it was the gate to testing any of
   the above. `hx_stream_lane()` and `hx_stream_lane_head()` point a voice at a lane instead of a
   PSRAM ring; modes A and Y use them, and the PSRAM ring allocations are gone with the path that
   needed them.
   Two things fell out rather than being designed. The **deferred start is gone**: it existed only
   because a voice begun on an empty PSRAM ring deadlocked — the guard held the filler off and the
   filler could not reach the four queued samples a start waits for — and a lane reads as empty, so
   the voice starts itself once the ARM has written something. And the **throughput measurement had
   to be re-pointed**: it read the `$2BA0` mailbox, which the rework deletes, so every figure on the
   screen would have read a flat zero with nothing to say why. It now reads the KB the ARM has
   actually pulled off the card, which is the more honest number anyway — what arrived, rather than
   what the ARM claimed it had written.
   Keep the loop meter too, and re-measure: the gap should collapse, and that is the check that the
   decoupling actually worked rather than merely compiled.
8. Only once streaming works end to end: ch0/ch1 queues back to 512, recovering the other 2 M9K.

Step 8 is last on purpose. It is listed in the budget as free, and it is — but it is the one change
here that touches a part the cart has already validated, so it goes in on its own, with the
queue-wrap tests, and never alongside the filler work. A regression then has one possible cause.
