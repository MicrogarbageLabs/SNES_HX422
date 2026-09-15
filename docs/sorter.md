# HX-422 actor sorter (T14)

Status: **proposed. Nothing is built.**

The sorter builds the frame's OAM from the actor table in depth order, so top-down games get
correct front and back between actors. When a scanline has more sprites than the PPU can show, it
flickers only the actors on that line. **It flickers by leaving actors out, never by reordering**,
so the actors it does draw always stay in the right order.

## The problem

- **Between sprites, SNES priority is OAM order:** a lower index draws in front. So in a top-down
  view, OAM has to be sorted by depth every frame, front first.
- **The PPU shows at most 32 sprites and 34 8×8 slivers per scanline.** Past that it drops sprites
  itself. In a sorted OAM that's always the same back-most actors, so they vanish instead of
  flickering.
- **The usual fix, rotating OAM order every frame,** flickers everything and breaks front and back
  wherever actors overlap.

## What it does

It runs inside the frame's release as a job in `hx_frame`'s command buffer, alongside the collider:

1. **Gather.** Read the active actors from the actor table (the collider's table; see
   [lean-core-architecture.md](lean-core-architecture.md)), and each actor's frame descriptor.
2. **Sort.** Bucket-sort by depth, which is the actor's ground y.
   - An actor that jumps or flies stores its height z. It's drawn at y − z but still sorted by y.
   - A draw group (two flag bits) puts things like cursors and effects in front of, or behind,
     everything else.
   - Buckets over the screen's lines make this linear time, with no comparisons.
3. **Count lines.** Add each actor's sprites and slivers to a table with one entry per visible line.
4. **Choose what to leave out.** Any line over 32 sprites or 34 slivers makes the actors touching
   it candidates.
   - It leaves out just enough of them to fit.
   - It picks a different subset each frame, keyed by the frame counter in the job, so every
     candidate shows most frames.
   - An actor is always left out whole, because a flickering character looks better than half a
     character.
   - If the kept actors still need more than 128 sprites in total, it leaves out whole actors from
     the back, rotating the same way.
5. **Build OAM.** Write the kept actors' pieces, in sorted order, into a 544-byte OAM image in the
   BRAM staging area, and hide the unused entries off screen. The vblank upload DMAs it to OAM.

After step 4 no line exceeds the PPU's limits, so the PPU never drops anything on its own, and the
output is fully deterministic. **The FPGA keeps no actor state between frames**, the same rule as
the collider: the frame counter in the job is what makes the rotation repeatable.

## Data

**Actor table:** the sorter takes over bytes 10–11 and three flag bits, all of which the collider
already ignores:

| Offset | Field | |
|---|---|---|
| 7 | flags | bit 7 active (as now); bit 6 hidden (not drawn, still collides); bits 0–1 draw group |
| 10–11 | z | height above the ground in pixels: drawn at y − z, sorted by y |
| 12–15 | spare | still the 65816's own |

**Frame descriptor:** the header grows from 5 bytes to 8. It gains a piece count and a 16-bit
offset to the frame's sprite-piece list. The collider's mask moves from offset 5 to offset 8, a
one-constant change in its RTL and golden model.

**Piece:** x and y offset (signed), tile, attributes (palette and priority) and size, all emitted by
the asset tool. Flips are handled in data, as for the collider: the tool emits mirrored frames with
mirrored piece lists, so there's no flip logic in the FPGA.

## Cost

- **Logic and time (estimate):** about **1,200–2,000 LE** and about **3 M9K**, for the line table,
  the sort buckets and links, and the OAM image. For 64 actors and 128 pieces it should run in well
  under 0.5 ms of the release. My collider estimate came in at about half the real figure, so
  treat these as floors.
- **OAM goes up once.** The game's own vblank handler ([api.md](api.md)) uploads either the
  sorter's image or the game's WRAM OAM buffer, never both, so no vblank DMA time is wasted.

## Gate (T14)

- **Offline:**
  - a C golden model covering the sort, the line counts, the leave-out choice and the OAM image;
  - a bit-exact co-sim with negative controls;
  - a standalone fit at 96 MHz.
- **On the cart:** a top-down test scene with 48 actors walking through each other and bunching on
  the same lines.
  - The ROM compares OAM images against the model's for recorded frames.
  - On screen, front and back must stay right, and only actors on overloaded lines may flicker.
