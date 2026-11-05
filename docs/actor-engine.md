# HX-422 actor engine (T14)

Status: **RTL built and in the lean core** (rev 0.34; `fpga/cores/actor/`, see RTL below):
bit-exact against the golden model (`fpga/cores/actor/ref/`) on 32 co-sim cases, with negative
controls, and replayed through the SNES windows with the real second-bus arbiter. Not yet tested on
the cart. Where this doc and `actor_ref.h` differ in detail, the header is the definition.

One engine does three jobs for up to **128 actors**, every frame, with **no release**:

1. **Depth sort:** the lower on the screen an actor stands, the further in front it's drawn.
2. **Per-line flicker:** when a scanline has more sprites than the PPU can show, only the actors
   on that line flicker, and the ones left out rotate fairly.
3. **Collision:** actor against actor, from 1-bit masks: pixel-exact, or on 2×2-pixel cells for
   about a third of the time (an option, below).

**Build options (core rev 0.52, John 2026-11-04):** the RPG's engine needs only the depth sort, and
its map bodies do collision in software, so the default core builds the engine **without the
collider and without the shuffle and direct sorts**. A core that needs them builds them back in:
`build-fpga -Collide` and `-SortModes` (the RTL's `COLLIDE` and `MODES` parameters). `$3C20`
reads bit 7 set when the collider is built in and bit 6 when the modes are (`HX_AE_HAS_COLLIDE`,
`HX_AE_HAS_MODES`). Without the collider, a GO runs the draw and then writes the results header
alone: the same bytes as option bit 2 gives with the collider (frame, no contacts, the flags, actors
drawn), and every result byte past it reads 0. Without the modes, options bits 4–3 are ignored and
every frame is the depth sort; locked actors still keep their own OAM entries. The lean engine is
checked against the golden model run with collision off and the depth sort, on all 52 co-sim scenes
given their original options (`run-cosim.sh lean`), with its own negative controls
(`run-negative.sh lean`).

The FPGA builds OAM. The programmer still owns tiles, VRAM, palettes and animation: each actor
carries its own OAM fields and a pointer to its current mask frame, and the engine only decides the
order and who is left out.

Decided by John (2026-10-14):

- **One actor is one sprite**, of either size the PPU's OBSEL pair allows. Bigger things ("macro
  actors") are several actors the programmer keeps together.
- **The FPGA builds the 544-byte OAM image.**
- **The HUD and every other sprite go in the actor table**, so the line budget sees all of them.
- **The engine keeps per-slot state between frames**, for fair flicker. It ended up as a 16-bit
  stamp rather than an age byte: the model showed a frame count can't be fair (see Leave out).

## Where the data lives

Nothing reads PSRAM, which the SNES is running from, so nothing needs a release:

| Data | Where | Size |
|---|---|---|
| Actor table, written by the 65816 at any time | block RAM, SNES-writable window | 128 × 16 B = 2 KB |
| Frame descriptors and masks, loaded from SD with the other assets | the second bus | 8 B header + mask; a 64×64 mask is 512 B, a 16×16 one 32 B |
| OAM image, read by the NMI's DMA | block RAM, double-buffered | 2 × 544 B |
| Results: contacts, touched layers, status | block RAM, double-buffered | 2 × about 1.7 KB |
| Leave-out stamps, plus the 16-bit counter | block RAM, owned by the engine | 256 B |

## The actor table

16 bytes per slot. Slots are fixed: the slot number is the actor's identity in the results.

| Offset | Field | |
|---|---|---|
| 0–1 | x | world pixels, signed |
| 2–3 | y | world pixels, signed: **where the actor stands** (its feet). This is the sort key |
| 4–6 | frame | second-bus address of the current frame descriptor |
| 7 | flags | bit 7 active; bit 6 hidden (collides, not drawn); bit 5 pinned (never left out); bit 4 screen-fixed (x and y are screen pixels, the camera is ignored: HUD); bit 2 locked (rev 0.47: keeps the OAM entry numbered by its slot, see Sort modes); bits 0–1 draw group |
| 8 | layer | what this actor is (player, enemy, projectile, ...) |
| 9 | mask | which layers it collides with; 0 for none (HUD) |
| 10–11 | z | height above the ground: drawn at y − z, still sorted by y |
| 12–13 | OAM bytes 2–3 | tile, and `vhoopppN` (flips, priority, palette, name table), copied as they are |
| 14 | bit 0 large size; bits 1–6 flicker group (0 = none) | |
| 15 | spare | the 65816's own |

**Flips:** the PPU flips the picture from the `v`/`h` bits; the asset tool emits mirrored masks as
separate frames, and the 65816 points `frame` at the matching one. No flip logic in the FPGA.

**Frame descriptor** (emitted by the asset tool from the CHR, never authored):

| Offset | Field |
|---|---|
| 0, 1 | mask `w`, `h` (1–64; in 2×2 cells when the game collides on cells) |
| 2 | `stride`, bytes per mask row; 0 = box only |
| 3, 4 | mask box offset from (x, y), signed |
| 5, 6 | sprite top-left offset from (x, y), signed. The tool sets it so the sprite's bottom edge sits on y |
| 7 | reserved |
| 8… | `h × stride` mask bytes, MSB-first, as now |

**On the SNES bus** (core rev 0.34, `fpga/hx422_lean/hx_ae_if.v`; defines in `snes/hxrt/hx422.h`).
Everything is in the system banks (A22 = 0: `$00-$3F`, `$80-$BF`), fast (3.58 MHz) and outside
PSRAM:

| Address | | |
|---|---|---|
| `$3400-$3BFF` | R/W | the actor table, slot s at +16·s. Not between GO and TAKEN |
| `$32:6000-621F` | R | the OAM image as at the last LATCH OAM: GP-DMA it to `$2104` (also at `$B2`) |
| `$32:6800-6E87` | R | the results (1,672 bytes) as at the last LATCH RESULTS (also at `$B2`) |
| `$3C20` | W | command, any bits at once: bit 0 GO (ignored while busy), bit 1 CLEAR (idle only; wins over GO), bit 2 LATCH OAM, bit 3 LATCH RESULTS |
| `$3C20` | R | status: bit 0 BUSY, bit 1 TAKEN, bit 2 OAM READY, bit 3 RESULTS READY. The two ready bits belong to the last GO: cleared when it's taken, set as each half finishes |
| `$3C21` | R/W | options: bit 0 count on-screen slivers only; bit 1 collide on 2×2-pixel cells; bit 2 no collision (core rev 0.39: every collide byte read as 0, so GO only draws; the results still come, with no contacts); bits 4–3 the sort mode (rev 0.47: 0 depth, 1 shuffle, 2–3 direct; see Sort modes) |
| `$3C22` | R/W | OBSEL: the value the game wrote to `$2101`, so the engine knows each size in pixels |
| `$3C24-$3C27` | R/W | camera x, y (signed, low byte first) |
| `$3C28-$3C29` | R/W | the leave-out counter CLEAR loads |
| `$3C2A-$3C2B` | R | frames run since CLEAR |

The camera, OBSEL and options are taken at GO, so the next frame's can be written straight after.
The latches are explicit writes because the lean core can't see vblank: the NMI writes LATCH OAM
just before its DMA, and the game writes LATCH RESULTS before reading them. The engine reads the
second bus as one more client of `hx_sram2`, below the staging copier (whose client is idle
since rev 0.37 removed the copier).

## A frame

1. The 65816's logic updates the table, then writes **GO**.
2. The engine copies the table into its own RAM, one 16-bit word a clock: 1,024 clocks, **10.7 µs**
   (about 230 master clocks, a sixth of a scanline). Then it sets TAKEN, and the 65816 can start
   editing the table for the next frame while the engine runs from the copy. The 65816 must not
   write the table between GO and TAKEN. The copy costs 2 M9K; without it TAKEN would have to wait
   for the whole load (each active actor's descriptor header comes from the second bus), about
   85 µs.
3. **Draw:** sort, count lines, choose who is left out, write the OAM image, set OAM READY. About
   **0.3 ms** worst case. GO by about line 215 and the picture shows this frame's positions.
4. **Collide:** the sweep below. Results land in the other results buffer, then RESULTS READY.
5. The NMI DMAs the newest complete OAM image (3–4 lines of vblank). If GO came too late, it
   re-sends the previous one: a lag frame for sprites, never a torn OAM.
6. The next frame's logic reads the results: the usual one-frame latency for collisions.

## The C API (decided 2026-10-19)

No call per actor. The table is a C array the game writes directly (`snes/hxrt/hx422.h`,
`snes/hxrt/actor.asm`):

```c
extern hx_actor hx_act[128];     /* pinned at $00:3400: the engine's table */

hx_act[PLAYER].x = px;           /* constant slot: ONE long store, sta.l $3400+off */
hx_act[i].frame  = walk_frame;   /* global index: four shifts, an add, one store */
HX_AE_CMD = HX_AE_GO;            /* end of the frame's logic */
```

- **Slots are the game's to assign.** Fixed slots (`#define PLAYER 0`) are the fast path, since
  816-tcc folds a constant index into the address. Loops use a **global** index variable; a
  walking pointer is slower, because 816-tcc keeps it on the stack. Measured from the compiler's
  output: a pointer-cast macro (`((hx_actor *)0x3400)[3].x`) costs six instructions where the
  extern array costs one.
- **Frames are numbers.** `.frame` and `.frame_hi` are the descriptor's second-bus address. The
  game adds the address `hx_bank_load` returned to the asset tool's offsets, and animates by
  storing a new one.
- **`hx_ae_init(obsel, opts)`** at boot: every slot inactive, camera 0, OBSEL and options set,
  CLEAR. OBSEL must be the value written to `$2101`.
- **`hx_ae_oam(1)`** after the first OAM READY: from then on the vblank handler writes LATCH OAM
  and DMAs the engine's image from `$32:6000` instead of `hx_oam`.
- **Camera and options** are the registers themselves: `HX_AE_CAM_X = cx;`.
- **Results:** `HX_AE_CMD = HX_AE_LATCH_RES;` then read `HX_AE_RES[]`.


## Draw: sort, count, leave out, build OAM

**Sort.** Order the drawn actors front first:

- by draw group: 3 (HUD, cursors) first, then 2 (effects above actors), then 1 (actors, depth
  sorted), then 0 (behind everything);
- inside group 1, by screen y, larger first (lower on the screen = in front). Because y is the
  feet, tall and short actors standing on the same line sort as level;
- ties to the lower slot index, every frame, so side-by-side actors never swap.

The RTL uses a stable radix sort: two passes of 9 bits over 512 buckets in one M9K. Each pass
clears the buckets, counts the digits, turns the counts into start positions, then scatters the
list into the other list RAM. The draw key is inverted, so a pass is ascending and still puts
larger keys first; ties keep slot order because each pass is stable. It costs 3,590 clocks for 128
actors (0.04 ms), whatever the order. The n² rank sort it replaced cost 17,153 clocks (0.18 ms).

**Count lines.** For each drawn actor, add 1 sprite and its width / 8 slivers to every screen line
it covers. The counter has to match the PPU exactly:

- a sprite near the bottom wraps: lines 256 and up show at the top;
- a sprite partly off the left or right edge: **whether its off-screen slivers count is checked
  on hardware**, not taken from documents.

**Leave out.** Walk the lines top-down. A line over **32 sprites or 34 slivers** makes every
non-pinned actor on it a candidate. Leave out the candidate that was **left out least recently**,
then take its counts off all its lines, and repeat until the line fits. Ties go to the one further
back.

- An actor is left out whole: a flickering character looks better than half of one.
- A flicker group is left out together, so a macro actor never loses a piece. Pin a boss instead
  if it must never flicker.
- Actors on lines that fit never flicker, whatever happens elsewhere.
- Leaving actors out never reorders the rest, so front and back stay right.
- With N candidates for K places, each actor shows K of every N frames, evenly. Two actors
  sharing one place alternate at 30 Hz.
- If pinned actors alone overload a line, nothing can fix it: the PPU drops sprites itself, and
  the status byte reports PINNED OVERLOAD so it shows up in testing.

**Stamps.** A 16-bit counter goes up by one on every single leave-out, and the slot left out takes
its value. "Left out least recently" is the largest counter − stamp. After the choice, an inactive
slot's stamp is set to the counter, so a new actor counts as just left out and shows first, and
every other stamp is clamped to at most 32,768 behind so it can never wrap. It's the only actor
state the engine keeps between frames.

The first draft used an age byte counting frames, which the model showed is unfair. Everything
left out in the same frame got the same age, so the tie rule picked the same actors again and
again: 7 actors sharing 4 places split into some shown 2/3 of the time and some 1/2, instead of
4/7 each. Stamping every leave-out separately gives exact rotation.

**Build OAM.** Write the kept actors' entries in sorted order: x and y from the actor (minus the
camera unless screen-fixed, y − z, plus the sprite offset), bytes 2–3 from the table, and the
high-table x bit and size bit packed. Unused entries are hidden at a position that can't wrap
back on screen for the current OBSEL sizes.

### Sort modes and locked actors (core rev 0.47)

John (2026-10-24) wanted 2D games served too, and the developer able to take priority over
from the engine. Options bits 4–3 pick the mode:

| Mode | Order | Leave-out |
|---|---|---|
| **0 depth** | draw group, then lower on screen in front (as above) | least recently left out: exact rotation |
| **1 shuffle** | draw group, then a fresh pseudorandom order every frame | the candidate with the largest random number: random |
| **2–3 direct** | none: slot n is OAM entry n | none: an overloaded line loses sprites to the PPU |

**Locked** (byte 7 bit 2) works in every mode: a drawn locked actor takes the OAM entry numbered
by its slot, and the other drawn actors fill the entries left, in order. Lower entries are in
front, so a cursor in slot 0, locked, is in front of everything wherever it is. Locked changes
nothing else: the actor still counts on its lines and can still be left out, which is what pinned
is for (a cursor wants both). A locked actor that isn't drawn leaves its entry to the others.
Direct mode is every actor locked, with no sort and no leave-out, so the developer's table order
is the OAM order and the developer handles priority.

Shuffle is the classic 2D flicker answer with the line budget kept: John chose (2026-10-24) to keep
the per-line leave-out with a random choice rather than leave it to the PPU. The numbers come from
a 16-bit xorshift (shifts 7, 9, 8) stepped once per slot, in slot order, on every GO in every mode,
so the sequence never depends on what's active; reset and CLEAR seed it with $ACE1. The draw sort
uses each slot's number as its key, and the leave-out takes the candidate with the largest, so the
one left out and the order shown are both random each frame. Unlike depth mode, shuffle doesn't
guarantee even shares or bounded runs: over 600 frames of 12 actors for 4 places the model's
shares spread by more than ±3 frames around 200 (stamps keep every share within 1).

RTL cost: a 128-bit locked vector, the xorshift, one more OAM-build state, and the shuffle's key
carried through the leave-out scan. Direct mode skips the draw sort and the line walk.

**One SNES rule the sort can't fix:** sprite against sprite is decided by OAM order *before* BG
priority. An actor drawn in front but with lower priority (walking behind a tree) hides the actor
behind it too, and the BG shows through where that actor should be. Levels have to avoid
overlapping actors at different priorities.

## Collide: the scanline sweep

The built collider tests pairs one at a time and fetches both masks' rows for every pair. At 128
large actors that doesn't fit in a frame, because the masks are on the 8-bit second bus (5 clocks a
byte, about 19 MB/s). The sweep reads **every mask byte once**:

1. Sort the colliding actors by the top of their mask box, in signed world y (the same radix sort).
2. Walk world y top-down, skipping empty spans. On each line, the active set is every actor whose
   mask covers it. Fetch each active actor's row for this line into a row buffer, prefetching the
   next line's rows while this line is tested.
3. Test every active pair once per line, one pair per clock: the layer/mask filter, x overlap,
   the "already hit" bit, then align with a single-clock 64-bit barrel shift, AND, and test for
   non-zero.
4. The first hit for a pair is its topmost overlapping row, and the leftmost bit in it: **the same
   contact the built collider and its golden model give**, so the 28 co-sim scenes still apply
   (the list is ordered by contact y instead of by pair, so the model sorts before comparing).
5. Record `{a, b, cx, cy}` (6 bytes), set the pair's hit bit, and OR each actor's layer into the
   other's **touched** byte.

**Results:** contact count, an overflow flag (the list holds 256), the 128 touched bytes, the
status byte (PINNED OVERLOAD, a late GO), and the frame number the results belong to.

## Cost

Time per frame, at 96 MHz:

| Scene | Draw (RTL) | Collide (RTL) | Collide (model's count) |
|---|---|---|---|
| 128 actors, 16×16, scattered | **0.31 ms** | **0.70 ms** | 0.22 ms (4 KB of masks) |
| 128 actors, 64×64, scattered | **0.32 ms** | **5.76 ms** | 3.42 ms (64 KB from the second bus) |
| 128 actors, 64×64, piled on the same 64 lines | **0.48 ms** | **7.51 ms** | 5.36 ms (512,925 pair tests) |

The RTL figures are clocks counted in the co-sim (`run-cosim.sh cost`). Draw runs from GO to OAM
done and includes the 10.7 µs copy and the load. Collide runs from there to RESULTS READY. The bus model averages
about 7 clocks per byte. Ring-shaped masks make hits come late or never.

The model's count is the floor it assumed: 5 clocks per byte and no overhead. The RTL is slower
than that for two reasons:

- the second bus takes about 7 clocks per byte in practice;
- the fetch engine spends about 10 clocks per actor per row on top of its bytes (choosing the next
  actor, reading its store, retiring, writing the row).

That overhead dominates small actors, so 16×16 costs three times the model's count. Pipelining the
fetch engine's per-actor steps is the obvious next speed-up if it's needed. Each hit also stops the
pair tester for about 20 clocks, which adds about 0.4 ms to the 128-actor pile, where every pair hits.

While the SD card loads assets it can take up to 63% of the second bus. That could stretch the 64×64
cases toward 13 ms, still inside a frame, and the draw half is unaffected. The design point stays
around 1 ms.

**Where the time goes** (`hx_actor_tb.v +prof`, clocks; the sweep's fetcher and pair tester overlap):

| Phase | 16×16 scattered | 64×64 scattered | 64×64 piled | 32 large + 96 small, piled |
|---|---:|---:|---:|---:|
| Copy, load | 9,241 | 9,241 | 9,241 | 9,241 |
| Sort by bottom edge (radix) | 3,590 | 3,590 | 3,590 | 3,590 |
| Line counts, walk, scan, leave-outs, stamps, OAM | 3,488 | 4,634 | 19,363 | 21,222 |
| Collider sort (radix) | 3,590 | 3,590 | 3,590 | 3,590 |
| Sweep: fetch only / both / pairs only | 19,261 / 28,942 / 1 | 246,592 / 286,753 / 0 | 2,778 / 530,591 / 169,142 | 60,417 / 108,617 / 179,338 |
| **Total** | **0.73 ms** | **5.79 ms** | **7.70 ms** | **4.03 ms** |

The two sorts are 0.07 ms whatever the scene (0.36 ms with the n² rank sort they replaced). Scattered large actors wait on the second bus; piled
ones on the pair tester, where each new hit costs about 13 clocks (the pipeline flush, the hit bit,
the contact record, and two read-modify-writes of the touched bytes).

**Decided 2026-10-16:** a radix sort for both sorts, then 2×2-pixel collision cells (both
**done**). Piles of every actor on the same lines are out of scope; no hit queue, no extra pair
testers. The 65816 keeps actors out of collision by giving them mask 0 (for example, actors more
than a margin off screen), so there is no on-screen-only rule in the engine.

### 2×2-pixel cells (`HX_AE_OPT_COARSE`)

With options bit 1 set, the whole collision runs on a grid of 2×2-pixel cells:

- a box's cell is floor((x + offset) / 2), and the same for y, with an arithmetic shift, so
  negative coordinates round down;
- the descriptor's `w`, `h` and mask rows count cells, so a 64×64 sprite has a 32×32 mask of 4
  bytes a row (a quarter of the bytes), and masks up to 128 pixels across are possible;
- a contact is reported as its cell's top-left pixel (cell × 2). Each actor's position is
  rounded by up to 1 pixel, so contacts are within a pixel or two of the pixel-exact ones.

The option is global, so every mask in a frame must be in cells. It costs 43 LE (two shifts at
the load, two on the contact). The masks come from the asset tool at half size.

| Scene (128 actors) | Pixels | 2×2 cells |
|---|---:|---:|
| 16×16 scattered | 0.73 ms | **0.41 ms** |
| 64×64 scattered | 5.79 ms | **2.00 ms** |
| 32 large + 96 small, piled | 4.03 ms | 2.57 ms |
| 64×64 piled (out of scope) | 7.70 ms | 4.62 ms |

Totals from GO to RESULTS READY, measured in the co-sim. The large scattered case, the worst case
in scope, is 2.0 ms, as estimated; a real scene of about 16 actors on screen is well under 1 ms.

The max-size case is a timing bound, not a usable scene: a 64-wide sprite is 8 slivers, so **only 4
fit on a line**, about 14 fit on the whole screen at once, and sprite VRAM holds only 8 different
64×64 graphics. The design point is 16×16 to 16×32 actors.

**Logic (measured, standalone fit on the EP4CE15):** **4,122 LE** (27%), 2,153 registers, **26
M9K** (of 56), no multipliers. Timing closes at 96 MHz with 1.24 ns to spare. That's inside the LE
estimate (3,000–4,500) but over the 18–20 M9K estimate. Where the 26 go:

| Blocks | M9K |
|---|---|
| Table, two byte banks | 2 |
| The engine's copy of the table (so TAKEN comes after 10.7 µs, not 85) | 2 |
| Draw store (2) and the two list RAMs (eligible/collider, order) | 4 |
| Radix-sort bucket counts (added after this fit) | 1 |
| Collision stores (pair side 1, fetch side 2) | 3 |
| Stamps | 1 |
| Line differences | 1 |
| Row buffer | 2 |
| Pair bits | 2 |
| Active list | 1 |
| OAM ×2 | 2 |
| Results ×2 | 4 |
| Two pipeline delay lines in the pair tester, which Quartus moved into block RAM (a synthesis setting keeps them in registers instead) | 2 |

With the core's 5,356 LE that's about 62% of the part. It fits the Cyclone IV. It doesn't fit the
Spartan-3 target, so it stays an optional add-on.

**Rev 0.55, in the core (default build: no collider, depth sort only): 1,435 LE, was 2,825.** The
per-slot flags moved from registers into block RAM: kept and locked (2 x 128) sit in a RAM read
at the draw store's address, so they arrive with its data wherever the engine asks; the OAM build's
kept-and-locked test reads a second copy one slot ahead; the flicker groups' pinned bits (64) are
read at the slot's group in the scan's second stage and used in its third, and cleared during the
table copy. The lean results header (16 bytes) is a block RAM too. Four more M9K, the same clock
count on every cost scene, all 52 co-sim scenes byte-exact on both engines.

## Gate (T14)

- **Offline:**
  - a C golden model of the whole engine: sort, line counts, the leave-out choice with stamps
    over a run of frames, the OAM image, and the sweep's contacts. **Done**, see below;
  - a bit-exact co-sim with negative controls. **Done**, see RTL below. The model's pairwise
    collision already equals the built collider's golden model on 370 scenes, so the RTL inherits
    that check;
  - a standalone fit at 96 MHz. **Done**: 4,122 LE, 26 M9K, +1.24 ns.
- **On the cart:** a top-down scene with 48 actors walking through each other and bunching on the
  same lines, plus HUD sprites.
  - The ROM compares OAM images and contacts against the model's for recorded frames.
  - On screen, front and back must stay right, and only actors on overloaded lines may flicker.
  - It also settles the two PPU questions above: off-screen slivers and the hide position.

## Golden model: `fpga/cores/actor/ref/`

| | |
|---|---|
| `actor_ref.h` | The formats and every rule, including the results layout. The definition the RTL is co-simulated against |
| `actor_ref.c` | The draw half (sort, line counts, leave-out, stamps, OAM) and collision by definition: every pair through HX-421's `hx421_mask_overlap`, unchanged |
| `actor_sweep.c` | Collision as the RTL will do it, the scanline sweep, written independently, with its cost counters |
| `actor_test.c`, `run-test.sh` | **2.26 million checks pass** |
| `run-negative.py` | **14 of 14 broken models caught** |

The test recomputes everything independently of the model and checks consequences:

- **OAM is decoded the way the PPU reads it.** The test re-counts every row from that decode and
  requires it to equal the model's counts and to stay within 32 and 34 unless PINNED OVERLOAD is
  set.
- **Order:** the front-to-back order is re-sorted from the table, and the drawn sprites must be
  that order with some left out, never reordered.
- **Leave-out:** only actors on rows that were over may be left out; pinned actors never are;
  flicker groups go together.
- **Fairness:** 4 to 9 actors 64 wide share one band of rows for 240 frames, starting from
  long-settled stamps. Each must be shown K/N of the frames to within one, and miss no more than
  ⌈(N − K)/K⌉ frames in a row.
- **Collision:**
  - 2×2 cells by a second definition: each scene's masks are drawn at twice the size at their
    cells' pixel positions and collided pixel by pixel, and must give the same contacts (600
    scenes, 63,822 hits). Seven directed cases check the rounding of negative coordinates;
  - the sweep equals the pairwise definition on 1,500 random scenes, in pixels and in cells, covering piles,
    rings, noise, box-only masks, 1- to 64-pixel sizes, junk padding bits, layer filters, and
    descriptors that wrap the end of the 512 KB bus;
  - the pairwise definition equals the built collider's golden model (`collide_ref.c`, in its own
    PSRAM format) on 370 scenes of up to 64 actors;
  - a pile of 128 shows every pair as a hit, with the first 256 listed and the overflow flag set.

The negative controls cover the sort key, the sort direction and ties, the wrap, the OAM y
offset, flicker groups, pinned groups, coarse stamps, the sliver limit, the off-screen test,
hidden actors, the sweep's pair-hit memory, mask padding, and retiring actors. Two further mutants
can't change any output (inclusive x edges in the sweep, and sweeping actors with mask 0), so
they're documented in the script rather than run.

The model also found a bug in itself: the box loader copied mask rows for inactive slots, whose
pointers aim at leftover data. A junk width over 64 wrote past the row buffer into the sweep's
pair-hit memory, and the sweep then missed hits. Inactive slots are now never read past the
header. **The RTL has the same hazard**, so it must not fetch rows for inactive slots either.

Still open, for the cart: whether off-screen slivers count (`HX_AE_OPT_ONSCREEN_SLIVERS`
switches the rule), the OAM y offset of one line, and the hide position.

## RTL: `fpga/cores/actor/`

| | |
|---|---|
| `hx_actor.v` | The engine: table copy, load, rank, line differences, leave-out, stamps, OAM, results header, and the double-buffered OAM and results with the SNES-side read ports |
| `hx_ae_sweep.v` | Collision: the scanline sweep, as two engines one row apart |
| `hx_ae_ram.v` | The block RAMs (simple dual port, and true dual port for the results) |
| `tb/gen_vectors.c`, `tb/hx_actor_tb.v`, `tb/run-cosim.sh` | Co-sim against `actor_ref.c`: **48 cases bit-exact** |
| `tb/run-negative.sh` | **66 broken copies of the RTL**, each of which must fail the co-sim. Runs by section: `sort`, `placement`, `leaveout`, `stamps`, `buffers`, `collide`, `coarse` |
| `synth/run-synth.ps1` | The standalone fit |

**How it works.**

- **Line counts** are a difference list: a sprite adds its counts on its first row and takes them
  off after its last. A sprite that wraps past row 255 counts from row 0. The walk down the rows
  keeps a running sum. Leaving an actor out takes it off the current row and undoes its entries
  further down, so the 224 rows are never recounted.
- **The sweep** is two engines one row apart:
  - The fetcher builds row L+1's active list, in slot order: it merges the survivors of row L with
    the actors whose box starts on L+1, and reads each one's mask row from the second bus.
  - Meanwhile the pair tester checks row L, one pair per clock through a 6-stage pipeline.
  - Because the list is in slot order and the rows go top-down, hits come out in exactly the model's
    (cy, a, b) order, with no sorting afterwards.
  - A row with only one actor fetches nothing.
  - A hit stops the tester: it drops the pipeline, records the hit, and reissues the pairs after it.
    So a record never races a read.

**What the co-sim covers.** The scenes follow `actor_test.c`:

- sorting;
- the camera, every screen edge on each side of the line, and the row wrap, with both sliver
  rules;
- fair rotation with 5 and 7 actors for 4 places;
- flicker groups, pinned groups and pinned overload;
- the stamp clamp: the counter starts 16 short of wrapping, so an unclamped stamp would wrap and
  look "just left out" by the third frame;
- three walker runs;
- a chaos run with every byte random, including OBSEL and the options, and frames that wrap the
  end of the bus;
- 20 random collision scenes;
- the overflowing pile;
- the same on 2×2 cells: 15 random scenes and the pile (the chaos run also sets the option at
  random).

The bench also checks the interfaces:

- **The second bus:** it fills everything a scene didn't write with random bytes, gives each
  request random latency, and checks that the request is held until acknowledged.
- **The registers:** it checks that the registers are latched at GO, that a GO while busy is
  ignored, and that TAKEN comes before the OAM. From TAKEN to the end of the run it writes random
  bytes into the table every clock, so an engine that read the live table after TAKEN would fail.
- **No tearing:** it reads OAM and the results throughout every run, and requires them to be
  exactly what the SNES side was last shown. Now and then it skips the latch after a run (a missed
  vblank), so the next run has to overwrite the newest image and fall back to the shown one.

**In the lean core** (rev 0.34): `fpga/hx422_lean/hx_ae_if.v` puts the engine on the SNES bus (the
map is under The actor table, above), and `hx_sram2` gives it a second-bus port below the staging
copier. `tools/build-fpga.ps1` copies the engine's three files into the build.

`fpga/hx422_lean/tb/hx_ae_if_tb.v` (in `run-tb.sh`) replays co-sim cases 0, 5, 10, 16 and 31
through the SNES windows: the table written byte by byte, the registers, GO, status polled, then the
OAM and results windows read back against the golden. It runs with the real `hx_sram2` arbiter and
the timed SRAM model, with a mixer and a copier asking for the bus at random above the engine. It
also checks:

- the decode edges;
- that the table and the registers read back;
- the status bits around GO;
- the frame counter;
- random table writes from the moment TAKEN shows.

14 more mutants cover the SNES side and the new port. Two of them got through the first cut of the
bench: TAKEN wired as ~BUSY (the bench only waited for TAKEN, so it now has to show while BUSY
is still set) and the engine granted over an access in flight (under random traffic a restarted
access only costs time, so the bench now fails any access that restarts before its last clock).

**Fit** (rev 0.34, the whole lean core): **9,904 LE (64%), 4,949 registers, 47 of 56 M9K, worst
setup slack +1.147 ns at 96 MHz.** With the radix sort: **9,987 LE (65%), 4,995 registers, 48 of
56 M9K (the bucket counts), worst setup slack +1.094 ns** (on the mixer, not the engine). With
2×2 cells: **10,030 LE, 4,980 registers, 48 of 56 M9K, worst setup slack +1.331 ns.**
 The core alone was 5,356 LE and 24 M9K. The first fit was
15,542 LE and did not fit: the lean project's aggressive-performance mode built three small RAMs
(`u_drw`, `u_st`, the sweep's `u_ls`) from about 10,000 LE of logic. `hx_ae_ram.v` now forces
M9K with `ramstyle`.

Next: the cart gate above.
