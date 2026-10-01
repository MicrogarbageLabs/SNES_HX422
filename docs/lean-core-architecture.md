# HX-422 lean-core architecture

Status: **direction set 2026-09-12; lean core rev 0.2 PASSED on the cart 2026-09-18** (T0, see
[bringup.md](bringup.md)). This
supersedes the earlier ARM-mixer plan, which is in git history (commit `65aaa3a`). The ARM's
current job is described in [arm-filestream-manager.md](arm-filestream-manager.md).

## The pivot

- **The SNES 65816 runs everything**, from ROM (PSRAM), like a normal cartridge. No WRAM-resident
  engine, no ARM-side game logic.
- **The FPGA gets a minimal base** plus fixed-function engines added one at a time, starting with
  the audio mixer, which fits again once the base is small.
- **The ARM only services files and streams**: two file handles for loads and saves, and stream
  slots that keep the music and FMV rings in PSRAM filled. No mixing and no game logic
  ([arm-filestream-manager.md](arm-filestream-manager.md)).
- **No management logic in the FPGA.** Loads are 65816-driven file-handle calls; the 65816 decides
  what is resident. With 8 MB there's no need for a streaming sound-effect engine.

## Lean core (rev 0.2): measured

| | Stock base + signature (rev 0.1) | Lean core (rev 0.2) |
|---|---|---|
| Logic elements | 6,322 (41%) | **928 (6%)** |
| Memory bits | 155,726 (30%) | 8,192 (2%): just the snescmd BRAM |
| DSP multipliers | 2 | 0 |
| Worst setup slack | +0.145 ns | +0.179 ns |
| Packed `.bi3` | 145 KB | 64 KB |

It keeps what the stock firmware needs to load and run a game: the SNES bus synchronisers, SPI and
`mcu_cmd` (synthesis prunes everything it decodes that nothing consumes), SD DMA, the MCU slot state
machine, and the `$2A00`–`$2FFF` snescmd BRAM. The firmware's `load_rom` waits on snescmd for the
menu's reset handshake, so that BRAM is not optional. Everything else is gone: mappers, save RAM,
BS-X, cheats, CTX, the DMA core, MSU-1 and the DAC, RTC/S-RTC, and the `$213F`/`$2100` patches.
Games still get time: the ARM publishes its RTC into the snescmd window once a second, and a 64-bit
microsecond tick counter comes back at T4 ([api.md](api.md)).

### Memory map (SNES address A → PSRAM byte P)

| SNES | PSRAM | |
|---|---|---|
| `$C0-$FF:0000-FFFF` | `0x000000-0x3FFFFF` | 4 MB linear |
| `$40-$7D:0000-FFFF` | `0x400000-0x7DFFFF` | 3.875 MB linear |
| `$00-$3F`,`$80-$BF:8000-FFFF` | = the same offset in `$C0-$FF` | HiROM mirror; vectors come from `0x00FFxx` |

`P = {0, ~A23 & A22, A[21:0]}`, selected by `/ROMSEL` alone. `0x7E0000-0x7FFFFF` sits behind the
WRAM banks and is unreachable, as on any ExHiROM cart. **SNES writes are allowed for
`P >= 0x080000`**; the low 512 KB is the code region and read-only from the SNES. The firmware's
own PSRAM areas (menu, save, scratchpad) are all at `0xC00000` and up, outside the window.

ROMs use the HiROM layout with header byte map `$31` and carttype `$E3`, which the HX-422 firmware
maps to `/sd2snes/fpga_hx422.bi3`.

The signature `'HX422' 0 2 $A5` sits at `$2800-$2807` in the I/O banks. It's fabric, not PSRAM, so
it stays readable while PSRAM is busy.

## Bus release (the HX-420 pattern)

The 65816 hands the PSRAM bus to the FPGA and ARM for a bounded window, then takes it back:

1. The 65816 writes a command block into the BRAM mailbox and rings the doorbell.
2. It jumps to a few bytes of spin code in WRAM and polls a **sentinel** in BRAM (not PSRAM). It
   touches neither PSRAM nor ROM while it spins.
3. The FPGA and ARM own PSRAM: the stock SD DMA can seize the whole bus safely, and FPGA engines
   run at full bandwidth.
4. Completion writes the sentinel; the 65816 returns to ROM.

Rules:

- **Two explicit sentinel values** (e.g. `BUSY=$A5`, `DONE=$5A`). Anything else means keep
  waiting, so open bus or a stale byte can never release the CPU early.
- **The CPU leaves PSRAM before the bus is taken; the bus is returned before DONE is posted.**
- **Nothing the CPU touches during a release may be in PSRAM**, interrupt handling included. The
  next section covers how vblank keeps working.

## Interrupts during a release

A release doesn't mask vblank. Everything the NMI touches moves off PSRAM:

- **The vector table lives in BRAM.** The FPGA serves the native vectors `$00:FFE4-FFEF` (COP,
  BRK, ABORT, NMI, IRQ) and the emulation-mode ones except RESET from a 32-byte BRAM table instead
  of PSRAM `0x00FFxx`. The game writes the table at init and sets an **armed** bit. SNES reset
  clears it, so a fresh boot always takes RESET and the ROM's own vectors from PSRAM.
  - HX-421's reset-vector intercept passed on hardware.
  - Its full-table intercept returned 0 before the table held anything valid, and crashed. The
    armed bit prevents that.
- **The vector table and ISR code get their own always-mapped 1 KB block**, one M9K, proposed at
  `$3000-$33FF` in the system banks (A22 = 0). That region is fast (3.58 MHz) and is neither PSRAM
  nor the firmware's `$2A00` window.
  - The block's top 32 bytes are the vector table the FPGA serves when armed. The rest is ISR/DMA
    code the game writes at init.
  - It's reserved in every budget. NMI and IRQ must always work while the cart is locked, so the
    65816 can run DMA and WRAM routines.
  - It isn't the `$2A00` window because the stock firmware writes its own hook code and command
    bytes there at load time.
  - Precedent for running code from FPGA BRAM: after a core reconfig, the stock menu copies its fade
    loop to `$00:2A10` and runs it there ("ROM not available").
  - The HX-421 scene engine (`hx_scene.v`, 415 LE, co-sim verified) writes a frame's DMA body as
    65816 code into BRAM. So the ISR can be FPGA-generated each frame.
- **The DMA source is a BRAM staging window**, mapped where `/ROMSEL` is high and PSRAM isn't.
  **Settled at T5: 8 KB at `$30:6000-7FFF`** (and its A22 mirror). **16 KB since core rev 0.13**
  (John, 2026-09-25; built 2026-09-26): `$30:6000-7FFF` and `$31:6000-7FFF`, 8 KB per bank because a single DMA
  cannot cross a bank boundary, with channels armed to run in sequence across the two. It is for
  11-12 KB frames driven by an H-IRQ forced-blank trick that arms ordinary DMAs beyond the vblank
  window. Cost: +8 M9K, 43 of 56, leaving about 6 spare after the collider, metatile fetcher and
  sorter. If that gets tight the lever is the audio queues, not staging: 18 M9K is the biggest
  block in the core, and the one-shot queues at 512 samples hold 1.4 frames, where 384 would still
  hold one frame and a margin and return about 4 M9K.

  **Why staging must stay in block RAM:** it is what makes the DMA and the engines concurrent. The
  CPU driving a DMA out of fabric is not using PSRAM, so the audio filler, the collider and the
  sorter run alongside it for the whole transfer. Sourcing a DMA from PSRAM instead would put the
  CPU back on the bus and serialise the two. That also means a **longer** upload gives the engines
  a **bigger** window: a 12 KB frame is about 4.5 ms of PSRAM time, against the ~2.4 ms a vblank's
  worth of DMA gives. GP-DMA reads it at 2.68 MHz, and
  the vblank handler uploads from it on channel 0 while a release is running.
- **The ISR reads nothing from PSRAM**, because SD DMA may own the whole bus. Stack and direct page
  are in WRAM.

**Load time is unaffected.** The stock menu does `stz $4200` and `sei` before handing over to its
WRAM loop (`snes/main.a65`, `game_handshake`), so no interrupt fires while a core is programmed.

Releasing the bus also removes the hazard found during the HX-422 SD analysis: stock SD DMA into
PSRAM seizes the bus and would corrupt a ROM-executing CPU. Inside a release that doesn't matter,
so **no new SD engine is needed for loads.**

## BRAM scratch

A 2 KB block of FPGA block RAM at `$3400–$3BFF` in the system banks (A22 = 0). It sits next to the
vector and ISR block, in the CPU's fast 3.58 MHz region.

- **Always available.** It isn't PSRAM, so the 65816 and the vblank handler can read and write it at
  any time, including during a release.
- **Engines use it too.** The copy engine, the scaler and the other engines accept its addresses as
  a source or a destination. They reach it directly at full clock speed, without waiting for PSRAM.
- **DMA and HDMA can read it,** so HDMA tables kept here keep working through a release.
- **Dual-ported:** one port for the SNES bus, one for the engines. The only rule is that the 65816
  and an engine mustn't write the same bytes at the same moment.
- **Cost and timing, measured at T5:** the scratch, the 8 KB staging window and the copy engine
  together took the core from 1,109 to 1,504 LE and from 2 to 12 M9K, timing met at 96 MHz.
  Inferring the two blocks as **true dual-port** matters: writing both ports from one always block
  made Quartus duplicate each RAM, 22 M9K instead of 12.

`$3C00–$3FFF` and `$2200–$27FF` stay free for engine registers: the math unit, the tick counter
and the mixer's configuration. **T4 took `$3C00-$3C0F`** (rev 0.3, `hx_sys.v`):

| Address | | |
|---|---|---|
| `$3C00` | R/W | bit 0 = ARMED |
| `$3C01` | R | bit 0 = a reset disarmed the intercept since it was last armed: a RESET vector fetch, or the SNES clock stopping (the firmware holds the CPU in reset long enough for that). Arming clears it. |
| `$3C08-$3C0F` | R | the microsecond counter, 64-bit little-endian; reading `$3C08` latches all eight bytes |
| `$3C10-$3C1B` | R/W | the copy engine (T5): `+0..2` source, `+3..5` destination, `+6..7` length, `+8` spaces (bits 1:0 source, 3:2 destination: 0 PSRAM, 1 scratch, 2 staging), `+9` fill byte, `+A` command (1 copy, 2 fill), `+B` bit 0 busy |
| `$3C30-$3C3F` | R/W | the audio channel selected by `$3C41` (T8): `+0..2` source, `+3..5` length, `+6..A` step, `+B` volume, `+C..D` pan L/R, `+E` flags, `+F` trigger |
| `$3C40-$3C4F` | | audio globals (T8): `+0` R/W mixer to the DAC, `+1` R/W channel select, `+2` R/W headroom, `+3` W soft reset, `+4..5` R underruns, `+6..7` R filler accesses, `+8..9` R playing mask, `+A..D` R last output L/R, `+E..F` R frames rendered |
| `$3C60-$3C63` | R | the stream readback (T9), for the channel selected by `$3C41`: `+0..2` how many samples the **filler** has taken from it, absolute; `+3` bit 0 = that reading is valid. It is not a playback cursor -- the filler runs ahead to keep the queue full, so it leads what is heard by up to the queue depth, about 23 ms at 22 kHz. Selecting a channel clears the valid bit and the filler sets it when it next passes, so read the bit first: a stale count that reads high makes a refill look unnecessary and starves the stream |
| `$3C50-$3C5F` | | audio tuning and bring-up (T8): `+0..1` R filler requests, `+2..5` R the watched channel's position and drain, `+6` R filler state, **`+7` R/W voices allowed at once** (1–16; 0 or over 16 means all sixteen), `+8..9` R yield microseconds, **`+C..D` R starts refused by the cap** |

A RESET vector fetch (`$00:FFFC`) clears ARMED, and so does losing the SNES clock. So every reset,
from any source, boots with the intercept off and reads the ROM's own vectors.

## File handles, memset and memcpy

65816-side calls, each one command block, all executed inside a release. No FPGA state survives a
call.

| Call | Does | Who |
|---|---|---|
| **File handles** ([file-api.md](file-api.md)): OPEN / READ / WRITE / CLOSE on 2 slots | READ moves SD → PSRAM (file offset, destination, length); WRITE moves PSRAM → SD | ARM. READ uses the stock SD DMA; WRITE reads PSRAM over the MCU link and calls `f_write` |
| `memset(dest, value, len)` | fill PSRAM | FPGA copy engine (T5), or the ARM via MCU writes |
| `memcpy(dest, src, len)` | copy within PSRAM | FPGA copy engine (T5) |

The file handles replace the earlier single-shot `memload`, which is just OPEN + READ + CLOSE.
Music and FMV streams use the ARM's own stream slots, not these two handles.

The command block lives in snescmd BRAM. The SNES → snescmd → MCU path is the one the stock
in-game hooks already use on every sd2snes, which is safer than the generic config-register path
that failed on HX-421 silicon.

## Per-frame schedule

One release per frame spans vblank. Game logic ends it by posting the frame's job list:

```
active display   65816 game logic from ROM; posts the job list, enters the release (WRAM spin)
release begins   FPGA: this vblank's DMA data PSRAM -> BRAM staging, then sets STAGED
                 FPGA: mixer queues PSRAM -> BRAM
vblank NMI       vector from the BRAM table -> ISR in BRAM: GP-DMA BRAM staging -> VRAM/OAM/CGRAM
  (in release)   meanwhile FPGA: mixer fill continues; collision solver and bulk metatile fetch
                 run on PSRAM, results into BRAM
DONE             65816 leaves the spin; next frame's logic reads collision/metatile results from BRAM
```

- **Staging:** the measured budget is 6,064 B per vblank, about 0.25 ms to copy from PSRAM.
- **Mixer: 16 channels, built** (see [mixer.md](mixer.md)). Each channel is mono with pan; a
  stereo stream is two hard-panned channels, as on HX-421. The mixer only ever reads BRAM queues.
  Per NTSC frame (about 734 output samples at 44.1 kHz), all channels busy:

  | Channels | Use | Source rate | Per frame | Queue (~1.4 frames) |
  |---|---|---|---|---|
  | 0–1 | stream A, stereo: music or FMV audio | 44.1 kHz | 2,936 B | 2 × 2 KB |
  | 2–3 | stream B, stereo | 22.05 kHz | 1,468 B | 2 × 1 KB |
  | 4–15 | 12 one-shots, mono (the default voice) | 22.05 kHz | 12 × 734 B | 12 × 1 KB |
  | **Total** | | | **~13.2 KB** | **18 KB = 18 M9K** |

  The filler also runs outside releases, on the CPU's non-ROM cycles, so a lag frame can't drain
  the queues (see [mixer.md](mixer.md)).

  The fill takes about 0.3 ms of PSRAM time per frame. The 22.05 kHz channels are upsampled
  through the mixer's cubic path at step 0.5. Streams come from SD into PSRAM rings via the ARM
  stream command; one-shots play samples that a file READ put in PSRAM. The 65816 starts a one-shot
  by writing the channel's source address and length, and the queue filler walks it to the end.

  **Channel roles are runtime data, not wiring.** Every channel already has its own rate, volume,
  pan and source, so the 65816 decides what each one is. A stream played mono takes one centred
  channel instead of two, freeing a one-shot voice. The only fixed constraint is queue size:
  channels 0–1 have 44.1 kHz-sized queues, and channels 2–15 have 22 kHz-sized ones.

  | Setup | Streams | One-shot voices |
  |---|---|---|
  | Default | A stereo 44.1 (0–1), B stereo 22 (2–3) | 12 (4–15) |
  | B mono | A stereo 44.1 (0–1), B mono 22 (2) | 13 (3–15) |
  | Both mono | A mono 44.1 (0), B mono 22 (2) | 14 (1, 3–15) |
  | Cutscene or quiet scene | A only, stereo (0–1) | 14 (2–15) |

  Author mono versions of streams in the asset tool rather than mixing L+R in hardware. A mono
  stream also halves its SD rate and PSRAM ring.
- **Overlap:** the SNES DMA reads the staging BRAM through one M9K port while the FPGA writes other
  blocks (audio queues, results). Nothing collides, so everything runs alongside the DMA, which
  itself takes the whole vblank (about 2.3 ms NTSC).
- **Staging is single-buffered.** It finishes before the NMI within the same release. The ISR
  checks **STAGED**: if logic overran and the release started too late, it skips the DMA (a lag
  frame, as in any SNES game). Audio keeps playing, because the queues cover more than a frame.
  Double-buffer only if staging ever has to overlap the DMA.
- **Block RAM budget** (56 M9K of 1 KB each):

  | Use | M9K | |
  |---|---:|---|
  | Lean base: the firmware's `$2A00` window, which also holds the command block | 1 | measured |
  | **Vector table + ISR code, always mapped** | 1 | reserved |
  | Mixer channel state (16 ch) | 3 | measured |
  | Mixer queues (2 KB per 44.1 kHz lane, 1 KB per 22 kHz channel) | 18 | sizing |
  | DMA / FMV staging | 8 | sizing |
  | Collider | 3 | measured |
  | Metatile fetcher | 2 | estimate |
  | Queue-filler segment chains | 1 | estimate |
  | Actor sorter ([sorter.md](sorter.md)) | 3 | estimate |
  | Math unit ([math-unit.md](math-unit.md)) | 0 | CORDIC needs no table |
  | Image scaler, optional ([scaler.md](scaler.md)) | 1 | estimate |
  | BRAM scratch, `$3400–$3BFF`, shared by the 65816 and the engines | 2 | reserved |
  | **Total** | **43 (77%)** | |

## Actor collider (release engine)

It covers actor against actor only, with no background. Tile collision stays on the 65816, or
later goes to the metatile fetcher. **The FPGA keeps no actor state between frames.** Every frame
it walks a table the 65816 wrote, and every entry is plain data plus a pointer, which is what
keeps the logic small.

### The 65816 owns the data

The **actor table** sits in PSRAM (the writable region) and is written during game logic. The
frame's job list carries its pointer and count. Entries are 16 bytes, power-of-two aligned:

| Offset | Field | |
|---|---|---|
| 0–1 | x | world pixels, signed |
| 2–3 | y | world pixels, signed |
| 4–6 | frame pointer | 24-bit PSRAM address of the current animation frame's descriptor |
| 7 | flags | bit 7 = active. The sorter also uses bit 6 (hidden) and bits 0–1 (draw group). |
| 8 | layer | what this actor is (player, enemy, projectile, ...) |
| 9 | mask | which layers it collides with |
| 10–11 | z | height above the ground, used by the sorter ([sorter.md](sorter.md)); the collider ignores it |
| 12–15 | spare | the 65816's own use; ignored by the FPGA |

Each **frame descriptor** sits in PSRAM and is emitted by the asset tool from the CHR. It's derived,
never hand-authored: the HX-421 lesson was that authored masks drift from the art. The layout
follows `hx421_mask.h`:

| Offset | Field |
|---|---|
| 0, 1 | `w`, `h` in pixels (up to 64) |
| 2 | `stride` = bytes per row; **0 means box-only**, with no mask test |
| 3, 4 | `ox`, `oy`: the box's signed offset from the actor position |
| 5… | `h × stride` mask bytes, MSB-first (pixel x = bit `7 − (x & 7)` of byte `x >> 3`) |

**Flips are handled in data, not logic.** The tool emits the mirrored variants as extra frames and
the 65816 points at the one it's drawing. At 8 MB that storage is free, and it removes the flip
logic from the FPGA.

Animation, spawning, despawning and reacting to contacts all stay on the 65816. Switching frames
just means writing a different pointer.

### Phases inside the release

After the copy-prep phase, the collider runs during the NMI DMA. The numbers are for 64 actors:

1. **Load.** Read the active entries, then each actor's descriptor header, into a small BRAM
   table: about 1.3 KB of PSRAM reads, about 50 µs.
2. **Broad phase.** Test every pair i < j: a layer/mask filter (same rule as the HX-421 model),
   then an AABB overlap check. One pair per cycle, pipelined: 2,016 pairs is about 21 µs at 96 MHz.
3. **Narrow phase** (only when both descriptors have masks). On the survivors (HX-421 measured
   1.3%, about 27 pairs), fetch the overlapping rows, align B into A's columns with a 64-bit barrel
   shift, AND the rows, and test for non-zero with an OR tree. At most about 432 row operations.
   The first set bit gives the contact point.
4. **Results** go into SNES-readable BRAM: a contact list of `{a, b, cx, cy}` (6 bytes each, up to
   64) plus a count and an overflow flag.

**Measured worst case: about 22.4k cycles** (64 actors, 1–12 cycle PSRAM latency), about 0.23 ms
at 96 MHz. It runs alongside the mixer fill. Results describe the positions posted this frame and
are read by next frame's logic, the usual one-frame latency.

### Built: `fpga/cores/collider/`

| | |
|---|---|
| RTL | `hx_collider.v`, standalone core |
| Golden model | `ref/collide_ref.c` on HX-421's `hx421_mask.c`, copied unchanged |
| Co-sim | `tb/run-cosim.sh`: 28 scenes **bit-exact** |
| Negative controls | `tb/run-negative.sh`: 7 deliberately broken RTL copies, **all caught** |
| Fit | `synth/run-synth.ps1` (EP4CE15, virtual pins): **1,484 LE, 660 registers, 3 M9K, 0 DSP** |
| Timing at 96 MHz | **Closed: +1.48 ns** worst setup slack |

The co-sim scenes use a garbage-filled 64 KB image with odd addresses, junk flag/layer/spare bits,
dirty padding past `w`, box-only frames, 1- and 64-wide masks, negative coordinates, plus an empty
table, a single actor, one-sided masks, and two overflow scenes.

**The estimate was about twice too low** (I'd said 650–850 LE). The first cut was 1,693 LE and
failed 96 MHz by 3.4 ns: block-RAM output fed arithmetic and next-state logic in one cycle.
Fixing those paths one at a time kept exposing new ones. The fix for the whole class was to
register the RAM output, which packs into the M9K, so reads take two cycles. Together with a
single fetch pointer and latched per-pair row parameters, that gives the numbers above. What
remains is mostly the two 64-bit row registers (load, shift, AND) and the address arithmetic.

One mutant is deliberately not in the negative controls: making the box edges inclusive. Output
comparison can't catch it, because the exact pixel test means boxes that only touch never produce
a contact.

**Optional LE lever:** a `ROW_W` parameter of 32 would roughly halve the row datapath, at the cost
of limiting actor masks to 32 px wide.

## FMV mode

During a cutscene the 65816 has no game logic that needs PSRAM, so **FMV mode is one long
release.** The NMI and letterbox IRQs run from BRAM (vector table plus ISR), the pad is read through
the CPU's own registers, and PSRAM belongs to the FPGA and ARM for the whole clip. SD refills don't
have to fit in a per-frame slot.

### Three hops

| Hop | Who | When | Size |
|---|---|---|---|
| SD → PSRAM FIFO | ARM, stock SD DMA | continuously, in big multi-block bursts | whole frames |
| PSRAM FIFO → BRAM | copy engine, job posted by the ISR | during active display | one band per vblank (≤ ~7.2 KB), plus audio |
| BRAM → VRAM | ISR GP-DMA | vblank plus letterbox lines | one band |

**1. SD → PSRAM FIFO.** The ARM keeps a ring full ahead of a consumer index, **a quarter
sub-frame at a time.** The quarter is the unit every hop moves; nothing ever transfers a whole frame.
- **Layout:** the ring sits in writable PSRAM, laid out as whole-frame slots (e.g. 48 slots ×
  ~38.8 KB ≈ 1.9 MB, about 3 s of cover). Quarters sit at fixed offsets inside a slot, so none
  straddles the wrap, and it's consumed and refilled per quarter.
- **Container:** each quarter is stored contiguously (band CHR, tilemap quarter, its share of
  audio), so refilling one is a single read. Padding quarters to 512-byte sectors avoids
  partial-block transfers, although the stock firmware handles partial blocks anyway.
- **Consumer index:** the ISR advances it one quarter per field and writes it into the `$2A00`
  window; the ARM reads it through the stock snescmd path. When the ARM falls behind it batches
  several quarters into one multi-block read.
- **Firmware:** this is a small "stream" command rather than a `memload` per frame. HX-421's
  `firmware/audio/hx421_stream.c` is exactly that loop, already built and host-tested. Its
  `read_ptr` seam becomes the consumer index.
- **Frames are fixed-size** (HX-421's uncompressed format), so the ring holds a whole number of
  frames, nothing straddles the wrap, and any frame is one `f_lseek` away for seek and scrub.

**2. PSRAM → BRAM staging.** After each vblank's DMA the ISR posts the next copy job: the
source is the ring offset of the next band, and the length is a constant from the band table.
- **Single buffer is enough.** The copy engine has all of active display (about 13 ms) to move
  about 7 KB (about 0.3 ms), so staging is ready by the next NMI.
- **The CPU can't read PSRAM here, so it never parses headers there.** Lengths come from the fixed
  band table. Anything per-frame the ISR needs (palette flag, flip) is copied into BRAM with the
  band.

**3. BRAM → VRAM.** This is the band plan HX-421's `hxfmv.s` plays, 240×208 at 15 fps with
extra-line (letterbox) blanking: CHR runs {13,208} {221,188} {409,208} {617,164}, a tilemap quarter
per band, the 13 contested tiles on band 3, and an atomic BG12NBA/BG1SC flip.
- **Tested in bsnes-plus, not yet on the cart.**
- **The window should still hold on hardware.** The blank window is about 56 lines, and the DMA
  rate per line it depends on (163.9 B/line) *was* measured on hardware in HX-421's H3 test. That's
  room for about 9 KB against a band of at most ~7.2 KB.

### Audio

The clip's audio plays on **stream A** (channels 0–1, 44.1 kHz stereo). Its queue is filled by
the copy engine from each quarter's audio.

**Voice count, resolved:** the mixer was rebuilt with channel state in block RAM and now has **16
channels** (see [mixer.md](mixer.md)). The two stereo streams leave **12 one-shot voices**, and up
to 14 with the streams played mono. The 16-channel version is smaller than HX-421's 8-channel one:
2,300 LE against 3,170–4,197.
- **Clock drift:** the SNES field rate is about 60.1 Hz, so 44.1 kHz audio is about 733.8 samples
  per field, not 735.
- **Correction:** the queue is filled to a level, not a fixed byte count per field, and the 65816
  trims the FMV channel's mixer step by a few hundred ppm to keep the queue level steady. That's
  HX-421's drift-PLL lesson: one authority, the ring fill.
- **Video is the steady producer.** On hardware, 4 fields per frame is 15 fps natively, with no
  wall-clock gate.

### Interactive FMV

A release parks the 65816 in WRAM; it doesn't stop it. WRAM-resident code keeps running through
the whole clip, so a cutscene can carry an interactive layer: a mouse crosshair, sprites the
player spawns, and sound effects.

| The overlay can reach | It can't reach |
|---|---|
| WRAM: its own code and data, the OAM buffer, stack and direct page | PSRAM: ROM code, game data, samples |
| FPGA registers: the mixer's voices, the math unit, the tick counter | Any routine that lives in ROM, which is all compiled C |
| BRAM: the scratch, the job list, the vector and ISR block | File loads: the ARM is busy streaming the clip |

How it fits together:

- **The overlay is assembled for a WRAM address and copied there before the clip.** The release
  stub calls it once per frame.
- **It reads the mouse** from the variables the vblank handler fills, moves the crosshair and the
  bullet-hole pool in the OAM buffer, and triggers sounds by writing mixer registers.
- **The handler uploads OAM every frame,** so nothing else is needed to get the sprites on screen.
- **Sound effects work during the release.** The mixer's controls are fabric registers, and its
  queue filler is an FPGA engine reading PSRAM, which is exactly what a release hands it. A new
  voice's queue fills in a fraction of a frame, so a gunshot fires on the frame it's asked for.
  Panning is one store per frame per voice.
- **Everything must be resident before the clip starts:** the overlay's sprite CHR in VRAM, its
  samples in PSRAM. Loads can't run mid-clip.
- **The API's own routines are ROM code,** so `hx_init` copies a small release-safe subset into
  WRAM for the overlay to call ([api.md](api.md)).

**The alternative: per-frame releases.** The long release exists only so SD refills can take the
whole PSRAM bus. Run FMV on the ordinary per-frame release loop instead and the game's C keeps
running between frames, with no overlay at all. That needs in-game streaming at about 580 KB/s,
which is the path T9 builds for music: SD into ARM SRAM, then into PSRAM through the arbiter
([arm-filestream-manager.md](arm-filestream-manager.md)). T9's measurement decides whether it's
fast enough for FMV; if it isn't, the rework in [sd-dma.md](sd-dma.md) makes the direct path safe
during gameplay.

### Rules

- **Copy-engine reads must survive SD DMA.** Stock SD DMA takes the PSRAM address bus the moment
  it starts. An engine read in flight at that instant would return data from the wrong address, so
  the arbiter has to cancel and re-issue any engine access that SD DMA cut into.
- **Bandwidth:** at about 580 KB/s the SD DMA holds the bus for about 5% of the time (about
  1,130 blocks/s × 43 µs). The engines run in the gaps.
- **Transport:**
  - pause: the ISR stops advancing
  - seek/scrub: the ARM flushes and refills the ring from the new frame, and the consumer holds
    its last frame until data arrives (HX-421)
  - stop: the ISR asks the ARM to stop streaming and waits for its acknowledgement that no SD
    block is in flight, then leaves the release
- **Watchdog:** a hung stream must not leave the console parked.
- **20 fps** means three bands of about 8.3 KB plus tilemap. That needs roughly 10 KB of staging
  and a longer letterbox window, the same trade HX-421's 20 fps notes describe.

## Next steps

The build order now lives in **[plan.md](plan.md)**: a bottom-up waterfall, T0–T16, where each
task has its own gate and closes with a whole-core refit before the next starts. The first step is
still T0, `hx422_memtest.sfc` on the cart ([bringup.md](bringup.md)).

## The frame's work: a job queue now, armed DMA channels later

**Agreed with John, 2026-09-26.** T9 builds a per-frame job queue: the game posts a list into the
BRAM scratch, the vblank handler sets the yield bit and the core walks it — fill audio, collide,
sort, fetch metatiles — while the CPU is busy with DMA. One signal, everything behind it. The
release should also run a **WRAM-resident callback**, so a parked CPU is doing the game's own
WRAM-only work rather than idling, and it should start when the frame's logic ends rather than at
vblank: vblank is the deadline, not the window.

**Where it goes after that (John):** replace walking with **up to eight DMA channels armed by the
65816 before the NMI**, which measured ~150 B/line in another context. The handler then triggers
rather than configures. Two hardware facts shape that API, and both argue for the same shape:

- **A transfer consumes its own setup.** The SNES decrements the size registers (`$4305/6`) and
  advances the A-bus address (`$4302-4`) as it runs, so a channel cannot be armed once and re-fired
  every frame — those five bytes are rewritten per frame whatever happens. The win is not fewer
  writes, it is **moving them out of vblank**: the game arms during active display, on its own
  time, and the handler's vblank cost falls to a `$2116` write and one `$420B` kick per region.
- **The VRAM address is shared PPU state, not per channel.** `$2116` belongs to the PPU, so one
  `$420B` mask can only cover several channels if their destinations are *contiguous* in VRAM.
  Otherwise a `$2116` write has to sit between kicks.

Which gives the design rule for the 16 KB staging window: **lay staging out in VRAM order.** Then
the number of `$2116` writes equals the number of discontiguous VRAM regions, not the number of
transfers, and a whole bank of staging can go up as one channel with one address write. The bank
boundary already forces one split, so the floor is two.

Planned API, to be built with T9 so the queue never has to be retrofitted around it:

```c
void hx_dma_arm(u16 ch, u16 vram_word, u16 stage_off, u16 len);  /* in the game's own time */
void hx_dma_fire(u16 mask);                                       /* what the handler triggers */
```

`hx_dma_arm` writes the channel's registers and records its VRAM address in a small table the
handler reads; the handler walks armed channels in order, writing `$2116` only when the
destination is not contiguous with the previous one.

### T9a: the job queue, concretely

Proposed 2026-09-27, to be confirmed.

**The queue lives in the scratch**, at a fixed offset, because the scratch is fabric the 65816 can
write at any time and the core can read without touching PSRAM. 16 bytes of header and entries
after it:

| | |
|---|---|
| `$3400` | count: entries the game has posted this frame |
| `$3401` | status: bit 0 running, bit 1 done, bits 4-7 the entry it stopped on |
| `$3410+` | entries, 8 bytes each: opcode, spaces, 24-bit source, 24-bit destination, 16-bit length |

**The core walks it; the handler only starts it.** The handler sets the yield bit and writes a go
register; the walker reads an entry, drives the engine's registers internally, waits for that
engine to finish, and steps on. It clears `running` and sets `done` at the end. The handler holds
the window open until `done`, so the frame's engine work and the frame's DMA overlap for their
whole duration — which is the thing that makes the budget work.

**Audio is not a job.** The queue filler runs continuously whenever the yield bit is set; it needs
no instruction and must not wait behind a copy. The queue is for work with a beginning and an end:
copies, and later the collider, the metatile fetcher and the sorter.

**Each engine presents the same two bits** — a start and a busy — so the walker treats them
uniformly and a new engine costs an opcode, not a new mechanism. The copy engine already has both.

**Why not have the 65816 drive the engines directly, as it does now?** It can, and for one copy it
should. The queue earns its place when there are four or five pieces of work: the handler starts
them with one write and the CPU is then free for its DMA, instead of returning to poll each engine
in turn from ROM, which costs PSRAM cycles the engines want.

Built alongside it:

- **A WRAM-resident release callback**, so a parked CPU runs the game's own WRAM-only work rather
  than idling. Same mechanism the FMV overlay needs.
- **`hx_dma_arm` / `hx_dma_fire`**, so DMA setup happens in the game's own time and the handler is
  left with a `$2116` write and a `$420B` kick per region.
- **A cart test for the upper staging bank**, folded in here rather than standing alone.
