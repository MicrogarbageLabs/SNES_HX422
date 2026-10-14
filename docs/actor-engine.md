# HX-422 actor engine (T14)

Status: **golden model built** (`fpga/cores/actor/ref/`, below). No RTL yet beyond the collider
core it grows from (`fpga/cores/collider/`, see [lean-core-architecture.md](lean-core-architecture.md)).
Where this doc and `actor_ref.h` differ in detail, the header is the definition.

One engine does three jobs for up to **128 actors**, every frame, with **no release**:

1. **Depth sort:** the lower on the screen an actor stands, the further in front it's drawn.
2. **Per-line flicker:** when a scanline has more sprites than the PPU can show, only the actors
   on that line flicker, and the ones left out rotate fairly.
3. **Collision:** pixel-exact, actor against actor, from 1-bit masks.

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
| 7 | flags | bit 7 active; bit 6 hidden (collides, not drawn); bit 5 pinned (never left out); bit 4 screen-fixed (x and y are screen pixels, the camera is ignored: HUD); bits 0–1 draw group |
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
| 0, 1 | mask `w`, `h` (1–64) |
| 2 | `stride`, bytes per mask row; 0 = box only |
| 3, 4 | mask box offset from (x, y), signed |
| 5, 6 | sprite top-left offset from (x, y), signed. The tool sets it so the sprite's bottom edge sits on y |
| 7 | reserved |
| 8… | `h × stride` mask bytes, MSB-first, as now |

**Engine registers** written once per scene or per frame: the camera (cam_x, cam_y), the OBSEL
value the game wrote to `$2101` (so the engine knows each size in pixels), and GO.

## A frame

1. The 65816's logic updates the table, then writes **GO**.
2. The engine copies the table (about 21 µs), so the 65816 can start editing it for the next frame.
3. **Draw:** sort, count lines, choose who is left out, write the OAM image, set OAM READY. About
   **0.3 ms** worst case. GO by about line 215 and the picture shows this frame's positions.
4. **Collide:** the sweep below. Results land in the other results buffer, then RESULTS READY.
5. The NMI DMAs the newest complete OAM image (3–4 lines of vblank). If GO came too late, it
   re-sends the previous one: a lag frame for sprites, never a torn OAM.
6. The next frame's logic reads the results: the usual one-frame latency for collisions.

## Draw: sort, count, leave out, build OAM

**Sort.** Order the drawn actors front first:

- by draw group: 3 (HUD, cursors) first, then 2 (effects above actors), then 1 (actors, depth
  sorted), then 0 (behind everything);
- inside group 1, by screen y, larger first (lower on the screen = in front). Because y is the
  feet, tall and short actors standing on the same line sort as level;
- ties to the lower slot index, every frame, so side-by-side actors never swap.

A radix sort over 128 entries: about 1,000 clocks, no comparisons.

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

**One SNES rule the sort can't fix:** sprite against sprite is decided by OAM order *before* BG
priority. An actor drawn in front but with lower priority (walking behind a tree) hides the actor
behind it too, and the BG shows through where that actor should be. Levels have to avoid
overlapping actors at different priorities.

## Collide: the scanline sweep

The built collider tests pairs one at a time and fetches both masks' rows for every pair. At 128
large actors that doesn't fit in a frame, because the masks are on the 8-bit second bus (5 clocks a
byte, about 19 MB/s). The sweep reads **every mask byte once**:

1. Sort the colliding actors by the top of their mask box, in world y (radix sort, as above).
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

| Scene | Draw | Collide |
|---|---|---|
| 128 actors, 16×16, scattered | under 0.1 ms | **0.22 ms** (4 KB of masks) |
| 128 actors, 64×64, scattered | about 0.2 ms | **3.42 ms**, limited by reading 64 KB from the second bus |
| 128 actors, 64×64, piled on the same 64 lines | about 0.3 ms | **5.36 ms** (512,925 pair tests) |

The collide figures are counted by the model's sweep (`actor_test.c` prints them), at one pair
test per clock and 5 clocks per second-bus byte, with ring-shaped masks so hits come late or never.
The draw figures are still estimates.

While the SD card loads assets it can take up to 63% of the second bus, which can stretch the large
cases to about 10 ms. That's still inside a frame, and the draw half is unaffected.

The max-size case is a timing bound, not a usable scene: a 64-wide sprite is 8 slivers, so **only 4
fit on a line**, about 14 fit on the whole screen at once, and sprite VRAM holds only 8 different
64×64 graphics. The design point is 16×16 to 16×32 actors.

**Logic (estimate):** about 3,000–4,500 LE and about 18–20 M9K: the table and its copy, the row
buffers, the pair-hit bits, the line table, sort storage, two OAM images, two result buffers and
the stamps. The core is 5,356 LE today, so about 60% with this. My collider estimate came in at half
the real figure, so treat these as floors. It fits the Cyclone IV; it doesn't fit the Spartan-3
target, so it stays an optional add-on.

## Gate (T14)

- **Offline:**
  - a C golden model of the whole engine: sort, line counts, the leave-out choice with stamps
    over a run of frames, the OAM image, and the sweep's contacts. **Done**, see below;
  - a bit-exact co-sim with negative controls, plus the collider's 28 scenes against the sweep;
  - a standalone fit at 96 MHz.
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
  - the sweep equals the pairwise definition on 1,500 random scenes (104,290 hits), covering piles,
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
