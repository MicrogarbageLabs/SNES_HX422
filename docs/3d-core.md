# The 3D core: an experimental tile renderer for the overworld

A second FPGA core, swapped in at the zone change into the 3D world map and out again to the 2D
zones. It renders a heightmap terrain (LOD rings for the airship's zoom-out, a slight world
curvature) and the airship as a 3D model, at a locked 20 fps, and hands the frames to the SNES
through the FMV stream port. Status: design (2026-11-06); nothing built yet.

## Decisions (John, 2026-11-06)

| | |
|---|---|
| Picture | **240 x 192**, 30 x 24 = 720 tiles, letterboxed 16/16 |
| Rate | **locked to 20 fps**: every frame delivered in three TV frames, whatever it shows |
| Colour | 6 bits a pixel: BG1 4bpp the material (16 colours), BG3 2bpp one of 4 grey light levels over it by colour math |
| Shading | optionally **dithered** between the 4 light levels (below) |
| Tiles | every tile has a fixed slot and is sent every frame: no solid-tile redirection, no tile packing, no per-frame tilemap (both tilemaps resident, flipped like the FMV's) |
| Sprites | none: the airship is a 3D model in the picture |
| Menu | **by fade**, not an overlay: the 3D picture fades out, the renderer pauses, the menu has VRAM; on the way back the renderer draws a fresh frame before the fade-in (not the old one resent: no chance of a stutter) |
| Cores | a 2D core (actor engine, canopy masking) and this one, swapped by `hx_core_swap`: ~500 ms measured, SRAM and PSRAM kept (docs/bringup.md, SW1) |

## Why this shape

The FPGA is not the limit; getting CHR into VRAM is (as the HX-421 TBDR work found). A frame is
720 tiles x 48 bytes (32 for BG1, 16 for BG3) = **34,560 B**, every frame, and the SNES takes it
only in force-blanked time:

| Per TV frame | Bytes |
|---|---|
| The blanked window: vblank + the 16/16 letterbox, ~70 lines at ~165 B/line (62 lines measured 10,135 B on the cart) | ~11,450 |
| The HDMA siphon, 24 B/line over the 192 shown lines (hs_d6, cart-proven) | ~4,600 |
| **Usable** | **~16,000** |

Three TV frames give ~48 KB against the 34.6 KB a frame needs: 20 fps with ~13 KB spare. **Without
the siphon it is ~360 B short** (three windows, ~34.2 KB), so at 240 wide the siphon is part of
the design. No OAM goes up (no sprites) and no tilemap does. Because the rate is locked and every
tile is sent, a frame costs the same whatever is in it: detail, dithering and motion never cost
frames.

## The core

Swapped in, so it carries only what the 3D world needs:

| Kept | Why |
|---|---|
| Mixer, effects, control engine | music, sound effects and voice in the 3D world |
| Stream port | the frames' path to the SNES |
| Mover, SD DMA, second-bus arbiter | loading terrain into SRAM |
| System block, command block, multiplier | the runtime |

Dropped: the actor engine and whatever else only the 2D zones use. That leaves roughly **8,000 LE,
33 M9K (about 33 KB) and 90 of the 112 multipliers** for the renderer (estimates from 0.60's fit).

## The pipeline

1. **Terrain in SRAM.** A heightmap grid: each vertex is a height and a material byte, its x and z
   implicit from its place in the grid. A 256 x 256 window and its coarser LOD copies (1/2, 1/4)
   fit in about 170 KB. The mover (PSRAM) or SD loads refill the edges as the airship moves (the
   window wraps). The airship model is a small mesh beside it.
2. **The camera.** The SNES writes position, heading, pitch and the airship's pose once a frame.
3. **Transform.** The visible grid cells, by LOD ring (full resolution near the airship, coarser
   outwards, sized so a triangle stays a few pixels across), through the view matrix on the
   multipliers. **Curvature** is one multiply-add a vertex: y -= k(dx^2 + dz^2). Perspective is
   1/z from a table and one refining step. Triangles behind the near plane are clipped.
4. **Bin.** Each triangle goes into the lists of the 32 x 32 render tiles it touches
   (8 x 6 = 48 of them; the last column is half a tile). Transformed vertices and the bins stay in
   block RAM, so SRAM isn't read again for every tile.
5. **Raster, with Z on-chip.** One 32 x 32 tile at a time: every triangle in its bin, one pixel a
   clock, a 16-bit Z test. The Z buffer is the tile's own, in block RAM (2 M9K). A full-screen Z
   in SRAM would need ~14 MB/s at 2.5x overdraw, most of the second bus.
6. **Shade.** A triangle's material gives the 4-bit BG1 index. Its light (the sun on the face,
   haze with distance) is a fraction from 0 to 3 in steps finer than one level; it becomes the
   2-bit BG3 level, dithered or not (below).
7. **Encode.** The finished tile's 16 CHR tiles into the SNES's planar formats, into their fixed
   slots in the frame record in SRAM, laid out in the order the SNES DMAs them (as the FMV
   encoder lays out its records).
8. **Deliver.** The stream port feeds the record to the vblank DMA and the siphon. The 65816
   triggers, flips the CHR bases and tilemaps after the third burst, and runs the game.

## Dithered shading (a feature, optional)

BG3 gives four light levels. Dithering between neighbouring levels makes the steps in between:
where the light is 1.25, a quarter of the pixels get level 2 and the rest level 1, in a fixed
pattern. With a 4 x 4 ordered (Bayer) pattern that's 16 steps a level, 3 x 16 + 1 = 49 shades
from four, so a slope fading into shadow, the haze towards the horizon or the curve of the airship
reads as a gradient instead of four bands.

- **How:** the light's fraction is compared against a threshold from the pixel's screen position
  (its x and y low two bits index a 16-entry table): above it, round up a level; below, down. One
  comparator and a 16-entry table, a few dozen LE.
- **Screen-fixed, not temporal.** The pattern stays put on the screen; changing it frame to frame
  would shimmer at 20 fps.
- **Per material and global.** A material flag says whether its light dithers (water and flat
  ground might, a cliff face or the airship's hull might not), and a register turns it all off.
- **The pattern** is a register-loaded table, so a 2 x 2 (5 steps a level, coarser and calmer) or
  a different 4 x 4 can be tried on the cart without a rebuild.
- **Material blends** could use the same mechanism on BG1 (dithering between two materials where
  grass meets sand, say). Not planned; the hardware wouldn't need much more.
- **Cost on the SNES side:** none. Every tile is sent every frame anyway.

## Estimates

FPGA, a frame of ~5,000 visible triangles at 240 x 192:

| Stage | Clocks |
|---|---|
| Setup, ~16 a triangle (pipelined on the multipliers) | ~80k |
| Raster, a pixel a clock, ~4x overdraw (dithering is in the same clock) | ~185k |
| Vertex and height fetch from SRAM | ~30k |
| CHR into SRAM, 34.6 KB at 5 clocks a byte | ~175k |
| **Total** | **~470k, about 5 ms** of the 50 ms a frame has |

The renderer could run at well over 100 fps; at 20 it idles most of the time, so it can afford
the simplest structures: one raster unit, no caches beyond the bins. As in the 2D zones, only the
FPGA reads the second bus.

Logic: roughly 4,000-4,500 LE (setup and transform ~1,500, raster and Z ~800, binning ~400, shade
and dither ~100, encode ~400, the output and DMA list ~300, registers and control ~500), against
~8,000 free.

Block RAM, of ~33 M9K free:

| | M9K |
|---|---|
| Z, one 32 x 32 tile, 16 bit | 2 |
| Colour, two tiles (one being rastered, one encoded) | 2 |
| Transformed vertices, ~2,000 | ~11 |
| Bins, ~8,500 entries | ~12 |
| 1/z table, the materials, the dither table | ~2 |
| **Total** | **~29** |

SNES: the 65816 sets up DMAs, flips, and runs the game; most of its time is the game's.

## SRAM in the 3D world

| | Size |
|---|---|
| Music head, ring; voice ring (as in 2D) | ~180 KB |
| Sound records, `$7E000` | 8 KB |
| Frame records, two (one rendering, one being sent) | ~70 KB |
| Terrain window and LOD copies, the airship mesh | ~170 KB |
| Free | ~80 KB |

## VRAM (64 KB): one tilemap, the flip moves the char bases

While frame N is shown, every one of its slots is in use; the only time any of them can be
written is the flip window, when nothing is shown. So the slots the two frames share don't have
to be the old frame's bottom and the new frame's top: any of the old frame's slots can take any
of the new frame's tiles, as long as all of them fit in that one window. That freedom lets both
parities number the screen the same way:

| | Slots | Tile number | BG1 base (BG12NBA) | BG3 base (BG34NBA) |
|---|---|---|---|---|
| Even frames | 0-719 | the slot | `$0000` (nibble 0) | `$A000` (nibble 5) |
| Odd frames | 512-1231 | the slot - 512 | `$4000` (nibble 2) | `$C000` (nibble 6) |

The 512-tile offset moves BG1's base by 16 KB (512 x 32 B) and BG3's by 8 KB (512 x 16 B), both
legal 8 KB steps; that's why it is 512 and not the 256 a BG1-only layout could use. In both
parities, screen tile p is tile number p, so **one static tilemap serves both layers and both
parities**: entry p = p, written once. The flip is two register writes, `$210B` and `$210C`, in
the flip window.

| VRAM | Bytes | Holds |
|---|---|---|
| `$0000-$99FF` | 39,424 | BG1 CHR, 1,232 slots |
| `$9A00-$9FFF` | 1,536 | free |
| `$A000-$ECFF` | 19,712 | BG3 CHR, 1,232 slots |
| `$ED00-$EFFF` | 768 | free |
| `$F000-$F7FF` | 2,048 | the tilemap (BG1SC = BG3SC = `$78`); rows 24-31 never shown (512 B free) |
| `$F800-$FFFF` | 2,048 | free |

61,184 B used, 4,352 free (and the tilemap's last eight rows).

**A frame's delivery** (frame N even, N+1 odd; the other way round is the mirror image):

| Part of N+1 | Tiles | Bytes | When |
|---|---|---|---|
| Slots 720-1231 (not N's) | 512 | 24,576 | TV frames 1 and 2's windows, and the siphon in all three |
| Slots 512-719 (N's too) | 208 | 9,984 | TV frame 3's window: after N's last line, before N+1's first; then the two base writes |

The shared part fits the window with ~1.5 KB to spare, the rest fits two windows and three
siphons (36.7 KB) with ~12 KB to spare. Without the siphon the rest gets 24.4 KB: 210 B short.
The frame record is laid out in this order for its parity (the shared slots last), as BG1 runs
and BG3 runs, so each burst is one or two contiguous VRAM runs; the siphon carries on the current
run. Checked by `tools/vram3d.py`.

**The rest of the PPU setup:** both layers take the tilemap entry's palette bits, so the whole
picture uses one: palette 2 puts BG1 at colours 32-47 and BG3 at 8-11, clear of each other. The
picture is 240 of the 256 pixels wide: the PPU's window hides BG1 and BG3 outside x = 8-247 (no
blank tile needed). Vertically the map's row 0 is the first line under the top letterbox (with
the usual BGnVOFS -1). While the menu is up the renderer is paused and the menu has VRAM to
itself.

## The menu

Open: fade the picture out (brightness), pause the renderer, load the menu into VRAM, fade it in.
Close: fade the menu out, have the renderer draw a fresh frame from the current camera, send it
in the usual three bursts while the screen is still black, then fade in. A frame is ~5 ms of
rendering and three TV frames of sending, well inside a fade. The menu needs no core swap: it is
the 65816's BG and DMA work.

## The swap

Into the 3D world: fade the music, `hx_core_swap("fpga_hx422_3d.bi3")` (about half a second),
set the engines up again (the mixer's voices and master, the SRAM access length, the streams) and
fade back in. The terrain can be loaded into SRAM before the swap: a swap keeps it. Back out the
same way with the 2D core.

## Open items

- **The colour-math palette:** 16 materials x 4 light levels that read well added together, and
  how dithering looks on it (the reference model's viewer can show both).
- How fast the terrain window can be refilled at the airship's top speed.

## Build order

1. **A C reference model** (like `ref/mix_ref.c` for the mixer): terrain and camera in, frame
   records out, dithering included, and a PC viewer to see them. It fixes every format before
   any RTL.
   **Started 2026-11-06: `fpga/hx422_3d/ref/r3d_ref.c`** (`shot` one frame, `fly` a circling
   flight; PNG previews and `.rec` records). Integer throughout except the terrain bake: the Q14
   transform, curvature, `recip30` (normalise, a 512-entry table of 2^20/m, shift), edge functions
   with a top-left rule, 16-bit inverse-depth Z as a screen plane (one `recip30` of the area a
   triangle), the 4 x 4 Bayer dither, the planar encode and the record in its parity's DMA order.
   The preview is decoded back out of a simulated VRAM through the one tilemap and the parity's
   bases and must match the render pixel for pixel. First flight (16 frames, a 256 x 256 grid,
   three LOD rings): 2,000-2,800 triangles drawn, about 5.0 ms a frame (worst 5.3) by the clock
   estimate, the layout round trip clean every frame.
   **Near-plane clipping** (2026-11-06): in camera space before projection, at z = one cell; a
   triangle across it is cut to the 3 or 4 corners in front (the winding kept) and set up as one
   or two triangles, the cut point by the same `recip30` and a multiply. One cell also gives the
   16-bit Z its whole range (2^30/z >> 6), and the guard band is +/-16,384 pixels. `r3d_ref test`
   checks it: 2,000 random triangles across the near plane against a floating-point ray cast
   through the unclipped triangle, 0.8% of 8.9 M covered pixels differing (edge rounding);
   `-noclip`, the old drop, differs on all of them and fails. At airship heights the near plane
   is never in view (the flight's frames came out byte-identical); it matters for the airship
   model and for low passes over ground.
   **The rings' cracks** (2026-11-06): a ring's outer band, two quads wide, is built of 2 x 2
   blocks fanned from their centre vertex; a block side on the ring's outer edge skips its middle
   vertex, so it is the coarser ring's edge exactly (the same two vertices, the same integers out
   of the same transform). With the top-left rule that is watertight by construction. Each frame
   now counts its holes (sky with ground both sides and ground above it in its column; a one-pixel
   notch in the skyline has only sky above): the 16-frame flight went from 344 crack pixels to 0.
   **Pops and borders** (2026-11-07, after the first cart flight showed squares popping colour as
   the rings step): `r3d_ref pops <n>` renders each camera with the rings where they are and one
   step on and counts the 8 x 8 areas whose mean colour moves. Baked per-level vertex maps (a
   coarse vertex takes the commonest material and the mean light of the cells round it),
   per-triangle material (the one two corners share) and light (the corners' mean, x171>>9), a
   quad diagonal that follows material borders, coastlines cut by drawing the ground at its true
   height under a flat sea, wider rings (`-rings 40,96`), and coarse triangles that dither their
   quad's two commonest materials (packed `m | m2<<4 | f<<8`, one comparator a pixel against the
   Bayer table transposed): 24.2 pop areas a frame down to 6.75.
   **Block culling** (2026-11-07): each level's grid in blocks of 8 x 8 quads with their lowest
   and highest vertex baked; a block is tested as a box (8 corners through the rotation, its
   height range widened by the least and most the curve drops over it) and skipped if all
   corners are behind the near plane or past one screen edge. `r3d_ref cull <n>`: random
   cameras rendered culled and unculled must be identical (1,000 of 1,000; `-cullbreak`, flat
   boxes, fails 126 of 300). Triangles generated 33,015 -> 6,561 a frame, ~7.2 -> ~4.2 ms; the
   600-frame flight 7.70 -> 4.92 ms, byte-identical records.
   **The sun and the time of day** (2026-11-07, `-sun`, `-time T`, `-days D`): the world is 2,048
   cells round; a vertex's hour angle is the time plus its longitude, so day and night sweep
   round it. A vertex's light is its slope (height differences over its level's step, Q8) dotted
   with the sun, times a 1,024-entry 1/sqrt table, plus a moonlight floor; flat for the sea. The
   mood is the palette, computed per frame from the sun's height at the camera (night a third of
   the day's colours and bluer, sunset warmer, the town material lit at night, the light layer
   and the sky likewise) and sent as the frame's CGRAM (`fly` writes `fNNN.cg`; `r3d_hxv` takes
   it per frame and checks it). Haze fades by night. Pops unchanged (5.7-7.2 areas a frame by
   the time); culling still identical. Without `-sun` the records are byte-identical to before.
   **Geomorphing and the fall past the horizon** (2026-11-07, after the cart showed distant
   polygons still changing): toward rings 0 and 1's outer edges each vertex slides, by its
   distance from the camera itself (not the snapped ring centre), to where the next level puts
   it (on the coarse grid it stays; on a coarse side, the mean of its ends; at a coarse quad's
   centre, the mean of that quad's diagonal), with its light likewise, fully coarse before the
   last 4 + 2s cells; past halfway a triangle takes the coarse quad's material mix. In the
   slide the true ground (hraw) slides and the flat sea goes over wherever it dips under, so
   coastlines slide too. The outermost ring's own edge (whole hills appearing on the skyline as
   it steps) is hidden by a steeper fall past 112 cells (`-fall 1800 -fallr 112`): by the edge
   everything is below the horizon, and distant mountains rise over it as on a planet. Pop areas
   6.75 -> 1.58 a frame (sunset 1.44); culling identical (500 of 500), no new cracks (3 hole
   pixels in the 600-frame flight, was 5), 4.81 ms a frame.
   **Terrain shadows** (2026-11-07, with `-sun`; `-noshadow`, `-soft H`): a sweep along the
   sun. Grid lines are walked away from the sun a major-axis cell a step (the minor axis by the
   heading's fraction, the height read between two vertices); a running shadow line falls by
   the sun's slope a step and is pushed up by each height passed; a vertex under it is in
   shadow by how far (0-16, soft over 8 height units). Two laps a line for the wrapped world:
   ~131k steps, ~1.4 ms at a step a clock, to be spread over frames as the sun moves slowly.
   Each level averages it over its s x s cells, as the light. The shadow takes the sun's part
   of a vertex's light, not the moonlight. `r3d_ref shadows`: against a ray march in doubles
   from 3,000 random vertices at seven sun heights, 99.9-100% agree away from grazing rays;
   `-shadowbreak` (the line falling twice as fast) fails 4 of 7. On this gentle terrain
   shadows cover ~0% of the ground at midday, 6% at 23 degrees, 26% at 10, 67% at 4.
   **Exposure:** a low sun's light is scaled up (0.55 / sin elevation, 1x to 4x; `-noexpose`)
   so lit slopes at sunset glow against shaded ones while the palette carries the dimming.
   **One colour rule for coasts** (2026-11-07, after the cart showed the last pops were mostly at
   coasts, 1.20 of 1.58 areas a frame): every level and the slide take the level's material
   (the vertices' at the finest, the quad's two-material mix coarser, the next level's past
   halfway in the slide); ground above the sea gets it with water turned to sand, the sea with
   land turned to shallow water; the ground's light is the sand's when that material is mostly
   water. A coast then looks the same whichever level draws it: pops 1.58 -> 0.09 areas a frame
   (0.05 coastal), mean move 0.037 -> 0.017; culling, clipping and shadows still pass.
   **Clouds and sky fog** (2026-11-07, `-clouds`, `-nomist`, `-wind W`): one cloud-cover map
   (its own noise, wrapping, moved by the wind) drives puffs where it is high, a mist sheet high
   up where it is moderate, and the clouds' shadows on the ground (the cover where the sun's
   ray from a vertex meets the puffs' height, up to 10/16 of the sun taken). Puffs are lumpy
   flat-bottomed balls (48 faces) on a 16-cell grid in the map's space, 1-4 a cloud, box-tested
   as the terrain blocks are, lit by the sun (brighter than the ground), the snow material, so
   no palette slot and the day/night tint for free. **See-through by dithering:** a vertex
   carries an opacity, interpolated across the triangle as a third plane beside Z (one more
   adder a pixel), and a pixel is drawn where it beats the 4 x 4 pattern, turned and shifted per
   cloud so overlapping clouds don't hide each other's holes. A puff thins where it is edge-on
   (soft silhouettes); the mist (a 16-cell grid, the sky's colour, brighter, both sides) thickens
   at a grazing look, so toward the horizon, and fades out before the fall at 112, as do the
   puffs. Without `-clouds` the records are byte-identical to before. The day flight with clouds
   (`-fpitch 30`): 4.94 ms a frame (worst 5.27); random cameras 4.7 ms (worst 9.4, inside a
   cloud); culling still identical.
   **Mesh sprites** (2026-11-07, `-sprites`): an OAM for 3D models. A mesh is up to 64 vertices
   (int8, 1/16 cells) and 96 faces (3 vertex numbers, a material, a baked Q6 normal, wound
   outward). A sprite entry: the mesh, flags (shown, casts a shadow, sits on the ground),
   x/z (Q8 cells), y (height x 256, above the ground with the flag), yaw/pitch/roll (1024ths),
   scale (Q4), and a velocity, a forward speed along its heading and a turn rate that the core
   adds every frame (`moam_step`), as the actor engine moves 2D sprites: walkers circle a
   town with no CPU. Per sprite a rotation from the sine table; per vertex rotate, scale, offset
   and the terrain's transform; per face the normal turned and lit by the sun (with the
   exposure and the terrain shadow where it stands). Tested as a box, and its shadow's reach
   tested apart (a model just off the screen still throws its shadow onto it). **Model
   shadows:** each face toward the sun is cast onto the ground, each corner marched down the
   sun's ray (half a cell a step, then 5 halvings) to the first ground it meets, and a face
   whose cast is over 2 cells a side is split at its own midpoints (up to 3 times) so a long
   shadow follows the ground. The raster's second pass over a tile marks the pixels whose
   surface is at or just behind a shadow triangle (a window in inverse depth), once however
   many overlap, then takes most of the sun's part of their light; light is now dithered at
   the tile's end, after the shadows. Below ~8 degrees of sun models cast nothing (the light is
   diffuse; the shadows would be 60-cell streaks). `r3d_ref sshadows`: each ground pixel taken
   back to its world point and a ray cast toward the sun against every model face, at five sun
   heights round each town: 98.5% of the shadowed pixels marked, 99.8% of the marks right,
   2+ pixels from an edge; `-sshadowbreak` (a mirrored sun) scores 11%. Getting there: one
   flat cast 88%/85%; split faces 98%/83%; the march (the old cast jumped rises) 98%/99.8%.
   **Binning by tile overlap:** a triangle goes only into the tiles none of whose corners are
   all outside one edge (three edge tests at 4 corners a tile), not its whole bounding box;
   pictures identical, and a long sliver no longer costs every tile under its box. The day
   flight with sprites and clouds: 5.10 ms a frame (worst 5.68).
   **Cloud shadows** now start under the puffs (cover 100, full by 150) and take up to 13/16 of
   the sun.
   **When the camera must be in** (2026-11-07, `fly` reports it): the delivery's timeline in lines
   from the cycle's first shown line (S0 at 24 B a shown line, V1/V2/V0 at ~165 B a window line,
   the flip at line 786), each render tile needed when the stream port first reads one of its
   SNES tiles, less 4 lines. Rendering takes ~5 ms of the 50, so the camera need only arrive a
   few ms before line 0, not a cycle early (the earlier "two cycles of delay" assumed rendering
   took a cycle; it doesn't). For the day flight with sprites and clouds: **whole frame first,
   84 lines avg, 93 worst (5.9 ms) before line 0; tiles in the order they are sent, 38 avg, 47
   worst (3.0 ms).** Input to display is then ~54-56 ms either way (the camera's lead plus 786
   lines), the order saving ~3 ms (and ~6 ms in the worst frames, e.g. inside a cloud). The
   order is fixed per parity (it depends on the layout, not the picture): a 48-entry table, plus
   a late flag where the stream port overtakes the renderer. Cheap, so the design takes it.
   Still to do: the airship model, and a palette pass.
2. **The SNES player on the cart, fed by the model's frames** (from the FMV 200 player: 6bpp,
   192 lines, the siphon): proves the VRAM layout, the bandwidth and the flip with no renderer.
   **Built 2026-11-06, awaiting the cart.** No new engine: the 192hq player (`hxrt/fmv2.asm`)
   is driven by its header's run table, so the 3D layout goes in as data. `tools/r3d_hxv.c`
   packs a `r3d_ref fly` directory into `r3d.hxv`: S0/S1 siphon passes carry BG3's unshared
   slots (4,096 B each), V1/V2 BG1's (8,192 each), V0 the shared slots and CGRAM (10,240), then
   the BG12NBA/BG34NBA flip ($00/$05 even, $02/$06 odd). The player writes its static map at
   word `$7C00` (byte `$F800`), so the one tilemap sits there rather than at `$F000`; both are
   free. The packer replays the file by its own header through a VRAM model: every flip's picture
   equals its record and no S0-V2 write touches the frame on screen; three planted faults (an
   odd VMADD on the shared slots, the odd BG34NBA, CGRAM one colour off) each fail it.
   ROM `snes/r3d_play` (`hx422_r3d.sfc`) loops the 30 s flight and shows the player's counters.
   **The sky is colour 15, not the backdrop:** the siphon takes every HDMA channel, so there is
   none for a backdrop gradient. The model fills uncovered pixels with BG1 colour 15 and a
   dithered BG3 light rising down the screen; colour 0 stays black for the masked side columns.
3. **The RTL, stage by stage, bit-exact to the model**: transform, bin, raster and Z, shade and
   dither, encode, output. Each with its bench and negative controls, as the mixer has.
4. **The 3D core build** and the swap at a zone change.
5. **Terrain streaming** and LOD.
