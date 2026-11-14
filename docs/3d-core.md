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
| Sprites | mesh objects (the hero, the airship, sparse landmarks) on the OBJ layer, palettes 4-7; **no siphon in the H-blank above a sprite line**, at most **120 sprite lines** a frame (below) |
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
the design. No tilemap goes up; the mesh objects' sprites and OAM do (the sprite-line rule
under "A frame's delivery"). Because the rate is locked and every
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
36 M9K (about 36 KB) and 90 of the 112 multipliers** for the renderer. The M9K are counted from
0.60's fit report: of its 37, the actor engine has 17; what stays has 20 (the mixer 9, its control
engine 4, the effects 3, the stream port 2, the system block 1, the SNES command buffer 1). The
effects' delay lines are already in SRAM. LE and multipliers are estimates.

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
4. **Bands** (decided 2026-11-07, John; it replaced tile bins the same day). The screen is six
   bands of 32 lines, taken in the order the SNES needs them (even frames top to bottom; odd
   frames the second band first and the top one last). Each band is a pass: the geometry is
   fetched and transformed again, culled to the band's lines (a block whose box can't reach them
   is skipped), and every triangle that reaches the band is set up and rastered at once. Nothing
   is stored between the transform and the raster: no bins, no triangle store, no vertex store,
   so a busy scene can never overflow anything; it only takes longer. (Tile bins would have
   needed ~52 M9K for the worst pass's 3,343 triangles and 4,645 vertices, more than the core has:
   the forest section.)
5. **Raster, with Z on-chip.** Into the band's own buffers in block RAM: 240 x 32 pixels, a
   16-bit Z test, one pixel a clock. When the band's geometry is done, its tiles are encoded
   (step 7) and the next band starts. A full-screen Z in SRAM would need ~14 MB/s at 2.5x
   overdraw, most of the second bus.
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

(That table is the first estimate, for one pass. As bands, measured in the model with forests:
16.9 ms worst, 12.0 avg, on the forest route; 10.7 worst on the high flight.)

The renderer could run at well over 100 fps; at 20 it idles most of the time, so it can afford
the simplest structures: one raster unit, no bins, the geometry fetched six times. As in the 2D
zones, only the FPGA reads the second bus.

Logic: roughly 3,600-4,100 LE (setup and transform ~1,500, raster and Z ~800, the band cull and
pass control ~100, shade and dither ~100, encode ~400, the output and DMA list ~300, registers and
control ~500), against ~8,000 free.

Block RAM, of ~36 M9K free:

| | M9K |
|---|---|
| Z, one band, 240 x 32 at 16 bit | 15 |
| Colour, one band at 12 bit (material 4, light 6, shadow mark, the hero's mask) | 12 |
| 1/z table, the materials, the dither table | ~2 |
| **Total** | **~29, ~7 spare** |

Fixed, whatever the scene. 16-line bands would need ~16 M9K but twelve passes: 24.1 ms worst and
the camera 11.0 ms ahead, so 32 it is. The encoder reads the band's colour while the next band's
geometry starts; its raster waits for the encode, ~0.3 ms a band.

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
| `$9A00-$9FFF` | 1,536 | OBJ tiles (48) |
| `$A000-$ECFF` | 19,712 | BG3 CHR, 1,232 slots |
| `$ED00-$EFFF` | 768 | OBJ tiles (24) |
| `$F000-$F5FF` | 1,536 | the tilemap, rows 0-23 (BG1SC = BG2SC = BG3SC = `$78`) |
| `$F600-$F7FF` | 512 | the tilemap's rows 24-31, never shown by BG1 / BG3: **BG2's sun and moon** (below) |
| `$F800-$FFFF` | 2,048 | OBJ tiles (64) |

61,184 B for the picture and 512 B for BG2. **Every other byte is OBJ tiles: 136, one kept blank
for the BG2 moon's corners, so two sets of 67.** That's 4,352 B, the sets double-buffered for the
mesh objects (below). All of it is reached by one
OBSEL setting: base `$8000` (2) with name select 2, so table 1 is at `$8000` and table 2 at `$E000`.

| OBJ tiles | VRAM |
|---|---|
| table 1, rows 13-15 (tiles `$D0-$FF`) | `$9A00-$9FFF` |
| table 2, row 6 cols 8-15 and row 7 (`$168-$17F`) | `$ED00-$EFFF` |
| table 2, rows 12-15 (`$1C0-$1FF`) | `$F800-$FFFF` |

The base `$C000` that the mockup first used reaches only table 2's 88 of these. The free tiles come
in rows, so the objects use **8x8 entries** (OBSEL size 0, 8x8 / 16x16, with only the small size
used). Any free tile then takes any piece, nothing fragments, and empty pieces are left out. If
the tilemap moves to `$F800` (the r3d_play player puts it there), the free set is the same 136:
rows 8-11 of table 2 instead of 12-15, and BG2's rows at `$FE00-$FFFF`.

**Nothing else writes the tilemap's rows 24-31 or the OBJ tiles.** The FMV player's HDMA dummy line
sends 24 bytes to word `$7FA0` (byte `$FF40`) every TV frame. That lands in BG2's rows with the map
at `$F800`, or in the OBJ tiles with it at `$F000`. The 3D player aims it at the start of the
first siphon run instead, where the real data overwrites it. The menu's way back rewrites the
512 B block with the static map.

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

**The sprite-line rule** (cart-tested 2026-11-07, `snes/obj_siphon/`). The PPU fetches each line's
sprite slivers in the H-blank before that line. While force-blanked it fetches nothing, so a
siphon H-blank leaves the next line's sprites garbled or missing. The cart tests showed:
- Every variant breaks sprites: a shorter burst (12 B), an earlier blank (`irq_siphon_obj`), the
  3-chip INIDISP fix (mode 1 to `$21FF`), and sprites in OAM 64-127 instead of 0-63.
- Without force blank the sprites are fine but every VRAM write is dropped (`obj_siphon_noblank`).
- Lines whose H-blank above has no siphon are clean, even between siphon lines (`obj_bands`).

The nesdev threads report the same, with no known workaround. So:
- **The core leaves out the siphon in the H-blank above every line where a sprite shows.** A sprite
  over lines y..y+h-1 costs the H-blanks after lines y-1..y+h-2: h siphon lines. Sprites side by
  side share lines, so the cost is the number of lines covered, not the number of sprites.
- The FPGA builds OAM, so it marks the covered lines and writes each frame's siphon HDMA table
  without them. The bytes those lines would have carried move to TV frames 1 and 2's windows.
- **Budget:** a lost line is 24 B in each of the three TV frames, 72 B a frame. The rest has
  ~12 KB to spare. Sprite tiles (up to 2,176 B, a 68-tile set) go in windows 1 and 2, leaving
  ~9.9 KB: **~137 lines**. The rule is **at most 120 sprite lines a frame**, which the game keeps to (one or
  two lines of margin per sprite included). Typical scenes: on foot, the hero plus two landmarks is
  ~100 lines; the airship (up to 64) plus a landmark is 100-130 lines, at the cap.
- **The sprites are double-buffered.** The sprites must change in the same vblank as the picture,
  so frame N+1's tiles go into the set N isn't showing (the two 67-tile sets under "VRAM"), in
  windows 1 and 2. Only **OAM goes up at the flip**, in TV frame 3's window (~1.5 KB spare):
  the entries used plus the 32 B high table, ~200 B for the worst mockup scene, 544 B at most.
  Set A is even frames and set B odd. Which tiles make up a set is the core's allocation: the
  134 tiles (the 136 less the blank, and one spare) split into two lists of 67.
- **The mockup's scenes** (`r3d_ref objmock`, 8x8 entries, empty ones left out): on foot (hero,
  castle, windmill) 37 tiles; the airship low 43; high 19; in the clouds 22. The worst line has 10
  entries (of the PPU's 32), so a set of 67 has room for a second object or a nearer camera.

**The rest of the PPU setup:** both layers take the tilemap entry's palette bits, so the whole
picture uses one: palette 2 puts BG1 at colours 32-47 and BG3 at 8-11, clear of each other. The
picture is 240 of the 256 pixels wide: the PPU's window hides BG1 and BG3 outside x = 8-247 (no
blank tile needed). Vertically the map's row 0 is the first line under the top letterbox (with
the usual BGnVOFS -1). While the menu is up the renderer is paused and the menu has VRAM to
itself.

**Superseded 2026-11-08: the moon is BG1's again, with its maria, and BG2 is the place labels'
layer** (see "The world and its objects" below; `-bg2` keeps what follows, and `bodycheck` still
checks it).

**The moon on BG2, the sun in BG1** (2026-11-07, modelled: `r3d_ref bodycheck dir`). The moon is
a 32x32 BG2 body with its own maria, in a band of lines. It has static tiles and BG2's own palettes,
so it costs the terrain's palette nothing. The sun is a BG1 disc in the hot colour it shares with
lava. An earlier version put the sun on BG2 too, but one band can hold only one body.
- **VRAM: the tilemap's rows 24-31**, which BG1 and BG3 never show:

  | Where | Holds |
  |---|---|
  | rows 24-27, cols 0-3 | the moon's 16 map entries: palette 4 for its left half, palette 5 for its right |
  | rows 24-27, second halves | 4 of its tiles |
  | rows 28-31 | its other 8 tiles |
  | the sprite pool's last tile (`$FFE0`, BG2 tile 1023) | a blank tile for the 4 corner entries (the disc never reaches the box's corners) |

  That's 12 unique tiles, as BG2 tiles 945-959 (char base `$8000`, BG12NBA's high nibble 4). No
  flips: the maria are drawn once, not mirrored. The sprite pool keeps its blank tile at zero, so the
  pool is 135 tiles.
- **One band a frame**, when any of the moon's disc is in the sky's pixels:
  - The CPU sets BG2HOFS/VOFS in vblank so the box sits on the moon. BG2 is on for the box's 32 lines.
  - Window 2 clips BG2 to the box's 32 columns.
  - BG2 turns on and off at the band's two edges. This is the FMV subtitle band's mechanism: the CPU
    repoints siphon channel 6 for one line at each edge, at a cost of ~8 siphon bytes a TV frame.
  - With `-nobg2`, or with the moon off the band, it's drawn in BG1 as before: lit in snow at light
    level 3.
- **In front and behind.** BG2 is below BG1. Where the moon shows, the renderer writes BG1 colour 0
  (transparent), in sky pixels only, so terrain, clouds and sprites in front hide it. No colour math
  on BG2.
- **The moon's art and phase** (palettes 4 and 5, CGRAM 64-95):
  - The disc's radius is 11 (384 pixels). Its maria are 8 dark patches placed like the real ones
    (Imbrium, Serenitatis, Tranquillitatis, Procellarum and others), 103 pixels, with dithered edges.
  - Each pixel's index is its bucket plus 7 if it is a mare. The bucket (1-7) is |x| / the half-chord
    of its row: how far across its row of the disc it is.
  - On a sphere the terminator is a straight cut in those units, the same in every row:
    t sin psi + sqrt(1 - t^2) cos psi > 0 is lit (psi the phase angle). So each frame's phase is just
    the two palettes, each entry lit (highland grey, or mare grey) or the sky's colour: ~60 B of CGRAM.
  - The lit side is left or right, the sign of the sun's direction on the screen. It isn't tilted.
  - By night the dark side hides the stars behind it. By day the renderer clears only the lit
    pixels, so the dark side is BG1's own dithered sky, and the lit part is pale (the sky a level
    brighter, the maria half that).
  - Seven buckets put the terminator within ~2 pixels a row of the sphere. A crescent thinner than one
    bucket doesn't show.
- **The sun** is BG1's: a disc of radius 7 in colour 11 at light level 0, the fixed hot (31, 22, 6),
  with BG1's own glow (the sky a light level brighter) out to radius 20.
  - It is drawn down to 14 degrees below the true horizon (sine -0.25), in sky pixels only. From
    height, the curving world puts the hills' skyline several degrees below the eye line. A cut near
    0 (it was -0.05) made the setting sun vanish in open sky above the hills on the cart's clip. Now
    the terrain hides it as it sinks.
  - The moon is drawn down to the same depth.
- **The palette this frees for lava** (the model's default; `-nomerge` is the old palette):

  | Colour | Was | Now |
  |---|---|---|
  | 8 | dark forest | dark forest and dark rock merged: one dark moss, (4, 7, 4) by day |
  | 11 | dark rock | **hot: the sun and lava's glow**, (31, 22, 6) day and night |
  | 12 | snow | snow |
  | 13 | road, then the sun | **lava's body**, (22, 6, 2) day and night (the road merges into dirt; the town's walls are sand) |
  | 14 | town red (roofs, walkers' bodies, the airship's fin) | **the stars** and the BG1 moon, (24, 24, 27), their own colour again: nothing that isn't terrain is drawn in BG1 (below) |

  **John, 2026-11-07: anything that isn't terrain is a sprite with its own palette.** Towns,
  castles, landmarks, the hero and the airship are all OBJ, in palettes 4-7. There are no NPC
  walkers on the overworld; any there are, are sprites too. So BG1's 15 colours are terrain, sky,
  stars and lava only, and colour 14 is free. The model's BG1 town and walker meshes (`-sprites`)
  predate this. The sprite budget (the 120-line rule, two 67-tile sets) now has to hold the towns:
  one town close up is ~40 tiles and ~40 lines, so towns are spaced like the other landmarks.

  The moon left BG1 altogether. Over a day's flight the dark merge changes 1.3% of pixels, 5.3% at
  most, on steep high slopes.
- **Checked** (`bodycheck`):
  - Every phase both ways against the sphere: at most 14 pixels differ, and the lit share is within
    0.036 of (1 + cos psi) / 2.
  - The corner tiles are empty.
  - The block reads back exactly through the map and palettes, and its writes stay in rows 24-31 and
    the blank tile.
  - Six scenes, each beside its `-nobg2` picture. `frame`'s preview reads BG2 back out of VRAM every
    frame. `-moonbreak` fails it.
- **On the cart** (`r3d_moon_sky.hxv`, 2026-11-07): r3d_play shows the BG2 moon, but without the
  band. The player's layout leaves `$F000-$F7FF` free, which the core's doesn't.
  - BG2 gets a whole map there (BG2SC `$78`): every entry is `$7F7F` (tile 895, `$EFE0`, zero,
    transparent) except the moon's 16. The 12 tiles are at `$ED00`.
  - BG2 is masked outside window 1 or outside window 2 (`$2123 = $F3`), so the moon's column is
    clear above and below it.
  - Each record carries 6 bytes after V2's runs: WH2, WH3, BG2HOFS, BG2VOFS. The player reads them at
    V2 and writes them in the V0 window with the flip (`fmv2.asm` F2_MOONREAD / F2_MOONFLIP), so
    the moon moves with the picture whose BG1 leaves its hole.
  - The static block carries the entries and tiles after its track table (416 B, ending at 2,540 of
    2,560).
  - Header +218 = 6, +219 = 1. Other clips have 0 there, and a moon clip is refused under a game.
  - `r3d_hxv` reads BG2 back through that map, scroll and window every frame against the art, and
    fails if a run touches the moon's map or tiles. `-break 4` (a scroll off by one) fails it.
  - The band itself (the core's way, with its VRAM full) is still to be tried on the cart.

**Forests you walk through** (2026-11-07, modelled: `r3d_ref forestcheck dir`, `forestwalk dir`).
As in a 2D RPG, you disappear into a forest with the top of your head sticking out. **A forest isn't
part of the terrain map** (John): the ground stays the ground, and the forest is its own mesh on
it, in BG1 and the terrain's palette (`forest_mesh`):
- **The taller forests are pines on trunks** (John: no bulge for the pines, elevated, with small
  trunks). A forest over 13 units has no body:
  - Each of its cells within **40 cells** of the camera is a pine. Past that there are fewer:
    (40 / r)^2 of them, wider to cover the gaps, out to **104 cells**, near the horizon (the ground
    falls away past 112). Each pine has a rank, its own hash. It stays while the density is over its
    rank, and shrinks away over a short stretch as the density passes it, so none pops. That's 104
    cells for what 64 cost: the forest route's worst frame 8,075 bin entries against 8,088, 9.88 ms
    against 9.89. (John: 32 was too short, then: as far as it goes.) Its crown
    (a 4-sided pyramid as below) is raised on a brown trunk, a square post 0.3 cells wide in the dirt's
    colour (9), so the crown starts ~0.9 cells (8-12 units) off the ground.
  - Past 28 cells the trunk shortens, and from 36 the crown reaches down into the ground. A crown on
    no trunk would float, and far off it'd hang over sky on a skyline. The far ground is the coarse
    rings', up to several units under the fine ground, so the crowns sink 2 units at 36 cells and 10
    at 64.
  - The tips reach 1.2-1.5 x the forest's height, smaller at its edge. They shrink into the ground over
    the last 10 cells.
  - Cost of the longer reach: the forest route goes from 5.49 to 6.06 ms average (worst 9.23 to
    9.89), and the high flight from 4.36 to 4.65.
  - The ground under them is the forest's floor, in its green.
  - The trunks show under the crowns along the forest's edge. Deep inside, the crowns hide the hero
    completely and the silhouette shows.
  - `rground8` there is the ground.
- **A low wood is one rounded object** (the "first forest"; John: large objects, not on a sprite,
  rounded at the corners, sitting at the terrain's height). Each piece is built per cell near the
  camera:
  - **The outline** is the 0.5 contour of the forest's mask, blurred (3x3, twice) and traced by
    marching squares. So it's smooth with round corners, not the cells' staircase, and stray single
    cells fall below it and vanish.
  - **The top** fills the contour at the forest's floor over the ground, so it sits at the terrain's
    height, in colour 7, the forests' green: (2, 8, 6), deeper and bluer than the grass's.
  - **The rim is a hedge's** (John: the bulge exaggerated, narrower at the bottom). It hangs from
    every contour point in five rings:

    | Ring | Out from the outline | Height |
    |---|---|---|
    | foot | -0.15 cells (tucked in) | into the ground |
    | low | 0.45 | 25% |
    | bulge | 0.8 | 55% |
    | shoulder | 0.6 | 85% |
    | top | 0 | the top's edge |

    Each point's outward comes from the field's slope there, so the bulge follows the outline round
    the corners. The undercut is the dark moss (8) and the rest the forest's green, and the light
    rounds it.
  - Seen from above the undercut faces away and is culled, so a **crease** shows it: a shadow on the
    ground from the foot out to 0.95 cells, under the overhang.
    - It's drawn by the shadow pass, as a model's shadow is: the ground keeps its own colour and loses
      the sun's part of its light. A band of dark moss there read as a solid brown base round the wood
      (John).
    - It marks shadow bit 2, so the shadows check's marks (bit 1) are the models' only.
    - It darkens only plain terrain (flag 1). A wood's top is flag 3: ground to the shadows check, but
      near the crease in depth at its far edge, where it was shaded in a streak.
    - The rim's band from the foot to the bulge is the forest's green, darkened by the light (it faces
      down). The tucked-in foot, hidden, is the dark moss.
  - **To the checks**, the top is ground (it takes the model shadows) and the rim is scenery.
  - `-cellforest` brings back the per-cell lids and walls tried before (straight walls, bulged for
    low woods; John didn't want flat-walled meshes), and the first try, a raised patch of the height
    map, read as more terrain.
- **The trees** stand out of the top within 24 cells, where the cell is well inside the outline of the camera (`-notrees`: none):
  - One 4-sided pyramid a cell (4 triangles, ~2 drawn), jittered in place, height and width.
  - Each face is lit by its own slope to the sun, so every tree has a bright side and a dark one, and
    the forest a ragged skyline.
  - They shrink into the lid over their last 6 cells, so they don't pop.
  - A face's corners go clockwise on the screen seen from outside (`setup()` culls the rest). The
    first trees had them the other way round: the faces toward the camera were culled and the forest
    was seen from behind.
- **Range:** the objects are drawn out to 40 cells, rising out of the ground over the last 10 (no
  popping). Past that, a forest is its green on the ground.
  - `-flod1` / `-flod2` add 4x4 and 8x8-cell lids further out, but they're built on the fine ground,
    so they stick up past the coarse rings' skyline in notches: the flight's holes go 23, 9, and 0
    without them. So they're off.
- **Low over the forests** (`fly -forestpath`: a loop through the low wood, the biggest middling
  forest and the biggest pine forest, ~4.5 cells over the treetops, ~25 degrees down; clip
  `r3d_forest_fly.hxv`): frames average 5.49 ms, the worst 9.2 ms low over the big pine forest
  (thousands of pine triangles within 32 cells). The camera is needed 149 lines before the first
  shown line in the worst frame if the whole frame is rendered first, 51 in send order. 5 one-pixel
  holes, in 3 frames near the end. The pines' range or a coarser pine further out is the lever if
  that matters.
- **Cost:** in a 590-frame flight, frames average 4.26 ms (worst 5.00), against 4.16 with no
  forests, of the 50 ms a 20 fps frame allows. No VRAM bandwidth: the picture is the same tiles.
- **Walking, the world engine and placement read the ground** (hgtg, `ground8`), so the hero walks
  under the lid, and the pass map and the `world` check are unchanged. `rground8` is the drawn
  surface: the lid where there's a forest. Model shadows are laid on it, and test cameras and
  `cam_clear` keep above it and the trees' tips.
- **What limited the pines' reach was memory, not time.** Rendering takes 6-10 ms of the 50, but
  tile bins hold ~8,500 entries (12 M9K), and every far pine is a triangle or two. Low over the
  pines the worst frame already took 8,088 with pines to 64 cells, every cell. Ways round it, in
  the order they were tried (the band renderer, last, is the design):
  - **Thin the far pines** (above), which is what's used.
  - **Render in passes of render rows**, in the order the SNES needs them (even frames rows 0-5;
    odd frames 1-5, then 0). Each pass fetches and transforms the geometry again, but culls its
    blocks against its own rows (`box_out` with the pass's pixel rows), and bins and rasters only
    its rows' tiles, streaming each out as the SNES will take it. The pictures are the same as one
    pass, every frame.
    - Three passes, the delivery's thirds (`-bands`): little gain, since the horizon (where far
      trees pile up) falls in one third: worst pass 7,084 entries.
    - Six, one a row (`-bands6`): worst pass 3,792 entries, so bins of 4,250 (6 M9K, not 12).
    - **Adaptive** (`-adaptive`): rows grouped into as few passes as the last frame's counts say fit
      the 4,250 (with 30% to spare, `-amargin`). If a pass fills the bins anyway (the view swung:
      a fast turn, a cut), it stops there and its rows go one a pass.

  Measured, the forest route (low over the pines) and the high flight, 590 frames each. The SRAM
  reads count the vertices (3 B, ~3/4 of a vertex a triangle) and the forest's cells (a presence
  bit per 8 x 8 block in block RAM; a block in view: 2 B of bounds, 64 cells of 4 B).

  | | One pass | Six passes | Adaptive |
  |---|---|---|---|
  | Bin entries, worst pass | 8,075 (95% of 8,500) | 3,792 | 3,792 (of 4,250) |
  | FPGA, worst (of 50 ms) | 10.3 ms | 16.9 ms | 18.1 ms (8.6 avg) |
  | Camera before line 0, avg / worst | 2.97 / 4.74 ms | 2.32 / 6.17 ms | 2.83 / 6.02 ms; 8.20 ms on 2 frames that threw a pass away |
  | SRAM read a frame, avg / worst | 37 / 51 KB | 106 / 140 KB | 65 / 161 KB |
  | High flight: camera worst, SRAM worst | 2.65 ms, 31 KB | | 2.51 ms, 68 KB |

  The adaptive passes on the forest route: 1 pass on 15 frames, 2 on 244, 3 on 244, 4 on 82, 5-6
  on 5. On the high flight, 1-3 passes, nothing thrown away.

  **The bus.** The worst frame reads 161 KB and writes the 33 KB record: ~3.9 MB/s at 20 fps, or
  10.4 ms of the 50 at 5 clocks a byte. The mover measured 13.17 MB/s with all 16 mixer voices
  running, so the audio keeps its share; the renderer's peak, 161 KB within ~18 ms of work, is
  ~9 MB/s. It fits, with the reads as estimated here.

  Adaptive passes were adopted, then dropped the same day: **a bin entry points at a triangle, and
  the triangles and their vertices have to be stored too**, which the first estimate left out.
  Counted per pass (distinct camera-space vertices of the kept triangles):

  | Worst pass, forest route | Count | Bits each | M9K |
  |---|---|---|---|
  | Vertices (screen x, y, Z, light) | 4,645 (pines share few) | ~50 | ~26 |
  | Triangles (3 vertex numbers, material, light, flags) | 3,343 | ~70 | ~26 |
  | Bins | 4,250 | 12 | ~6 |

  ~58 M9K against 36, before Z and colour (one pass: 7,230 vertices, 5,546 triangles, far more).
  High flight, adaptive's biggest pass: 2,741 triangles, 2,419 vertices.

  **So: the band renderer** (decided, John 2026-11-07; the model's default, `-adaptive`,
  `-bands6`, `-onepass` and `-probeband H` for the others). Its pictures are the six passes'; its
  time is six passes', the band drawn whole before its tiles are encoded:

  | | Band renderer, 32 lines | 16 lines (`-probeband 16`) |
  |---|---|---|
  | Block RAM | ~29 of 36, fixed | ~16 |
  | FPGA, worst / avg (forest route) | 16.9 / 12.0 ms | 24.1 / 17.4 ms |
  | Camera before line 0, worst (forest; high flight) | 6.9 ms; 2.8 ms | 11.0 ms; 5.2 ms (estimated whole-band) |
  | SRAM read a frame, worst (forest; high flight) | 140 KB; 90 KB | about twice |

  Nothing to overflow: a denser scene costs time only, and there's ~33 ms of it spare.
- **The holes check** counts a crack only where the ground (terrain flag 1) is on both sides. The
  notches between pine tips on a far skyline are sky between scenery: the high flight had 105 of
  them, the forest route 6, and every flight now has none. Without forests it's unchanged (0).
- **To the checks**, the top is ground (it takes the model shadows), and the trees and the rim are
  scenery (terrain flag 2): solid to the fog and holes checks, but not a shadow's ground for
  `sshadows`. `sshadows` also leaves out ground in a forest's own shade (its top between it and the
  sun): a model's shadow stops on the forest's top, and no forest casts a shadow yet.
- **Disappearing into it is the depth test.** The hero is an OBJ sprite, and wherever the forest is
  nearer, the renderer clears the sprite pixel.
- **Each forest's height comes from its size** (the model's defaults; in the real world data, the
  globe tool paints each forest with its own):

  | Size | Height | Floor (the lid) | Trees' tips | What shows |
  |---|---|---|---|---|
  | under 120 cells | 13 | 13 | 13-14.5 | the head (the hair tops out at ~15) |
  | under 500 cells | 17 | 70% | 1.2-1.5 x | none: the silhouette |
  | larger | 26 | 70% | 1.2-1.5 x | none: the silhouette |

  A low wood's floor stays at its full height: the hero's head is big, and any lower shows the
  shoulders between trees. So its trees barely show. The generator makes 28 forests: 20 low, 6
  middling, 2 tall.
- **The silhouette.** When less than a tenth of the hero shows, every other hidden pixel of it is
  drawn in its palette's colour 15, (20, 22, 27). The forest shows between them, so it reads as a
  ghost of the hero through the trees.
  - It uses the sprite's own tiles: no extra tile, line or BG1 colour.
  - The renderer marks the hero's pixels whatever is in front, so it knows which are hidden.
  - Only the hero gets it.
- **Still rough:**
  - Forests cast no shadows yet.
  - Bounded forests aren't modelled yet: a ring of solid "thick wood" cells in the pass map, with
    gaps as entrances, each a trigger cell that changes zone behind a fade.
- **Checked** (`forestcheck`), for the hero (79 pixels at the walk camera):

  | Where | Showing | Silhouette |
  |---|---|---|
  | outside | 78 | none |
  | a low forest's edge | 24 (the top) | none |
  | deep in a low forest | 12 (the head) | none |
  | deep in the tall forest | 0 | 40 pixels |

  `-nocanopy` (no forests) and `-nosil` each fail it. All the other checks pass, and the flight has no
  holes.
- **Tried and dropped:**
  - The canopy as a raised patch of the height map, with lumps on every vertex or a 2-cell lattice.
  - Cone trees made of the grid's own block centres.
  - All of these read as more hills.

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

## The 65816 interface (spec, 2026-11-07)

**The rule:** the 65816 never sends commands and never does the math. It writes intent into
block RAM the core reads directly (one long store a field, as the 2D actor table at `$3400`);
the core moves, turns, collides, follows and renders. Game logic runs at 60 fps; the renderer
takes a snapshot at 20.

**Address plan** (the actor engine's windows, free in the 3D core; to confirm against the core's
decoder when the RTL is written). System banks, fast (3.58 MHz), outside PSRAM:

| Address | | |
|---|---|---|
| `$3400-$3BFF` | R/W | the live mesh sprite table, slot s at +32·s (64 slots) |
| `$3C20-$3C3F` | R/W | the register page (below) |
| `$32:6000-60FF` | R/W | 16 motion presets x 16 B |
| `$32:6100-617F` | R/W | 8 lights x 16 B |
| `$32:6180-61FF` | R/W | 8 ground fog zones x 16 B |
| `$32:6200-63FF` | R/W | 64 collision shapes x 8 B |
| `$32:6400-64FF` | R/W | 16 animations x 16 B |
| `$32:6500-65FF` | R/W | each slot's animation state, 4 B a slot |
| `$32:6800-69FF` | R | the results, as at the last snapshot (double-buffered) |
| SRAM (second bus) | | the meshes, the pass map, the terrain: loaded with the area, never by the 65816 |

**A mesh sprite** (32 B, little-endian):

| Off | Field | |
|---|---|---|
| 0-2 | x | Q8 cells, signed (a child: the offset in its parent's frame) |
| 3-5 | z | Q8 cells, signed |
| 6-8 | y | height units x 256, signed; above the ground with SITS; a child's: its offset |
| 9-10 | yaw | 1024ths (bits 0-9) |
| 11-12 | pitch | 1024ths |
| 13-14 | roll | 1024ths |
| 15 | scale | Q4, 16 = 1x |
| 16 | mesh | number in the area's mesh bank |
| 17 | flags | bit 0 SHOWN, 1 SHADOW (casts one), 2 SITS (on the ground), 3 COLLIDES, 4 SOLID (blocks movers), 5 CHILD (follows `parent`), 6 MOVES (the core steps it), 7 PAD (driven by the pad register) |
| 18 | preset | motion preset number (mode, speeds, shapes) |
| 19 | parent | slot it follows with CHILD |
| 20-21 | vx | Q8 cells a TV frame, signed |
| 22-23 | vz | Q8 cells a TV frame, signed |
| 24-25 | vy | height units x 256 a TV frame, signed |
| 26-27 | fwd | Q8 cells a TV frame along the heading (the mesh's +x), signed |
| 28 | vyaw | 1024ths a TV frame, signed |
| 29 | layer | what it is (bit number 0-7) |
| 30 | mask | which layers it reports touching |
| 31 | spare | the game's |

**A motion preset** (16 B): 0 mode (0 free: no terrain rules; 1 walk; 2 fly; 3 static), 1 top
speed (Q8 cells a frame), 2 acceleration (Q8 a frame), 3 turn rate (1024ths a frame), 4 climb rate
(height units x 16 a frame), 5 clearance (height units over the block height a flyer keeps; a
walker's step-up), 6 first shape, 7 shape count, 8 boost (Q4 x speed), 9-15 spare. The sound
handles' lesson: one byte (`preset`) switches everything a sprite does.

**An animation** (16 B, shared like a preset): 0 first (added to the slot's mesh: the frames are
meshes mesh + first to mesh + first + frames - 1, so one walk serves every walker whose meshes are
laid out alike, and switching walk / idle / wave is one byte), 1 frames (1: no mesh swap), 2 ticks a
frame, 3 mode (0 loop, 1 ping-pong, 2 once: holds the last frame and reports FINISHED), 4 pitch
spin, 5 roll spin (signed 1024ths a TV frame, added to the live pitch and roll as `vyaw` is to the
yaw: a windmill, a tumbling rock), 6 pitch swing, 7 roll swing (1024ths: pitch by the sine of the
swing's phase, roll by its cosine; added at the snapshot only, never written back: rocking, swaying),
8 bob (height units: up twice a swing, never below the pose), 9 the swing's period (ticks), 10-15
spare.

**A slot's animation state** (4 B): 0 animation (`$FF` none), 1 control (bit 0 RUN, bit 1 RESTART:
from the first frame, the core clears the bit, bit 2 BY MOTION), 2 speed (Q4, 16 = 1x), 3 spare.
The clock runs a tick a TV frame at 1x; BY MOTION it runs a tick a 1/16 cell moved at 1x (the
distance as max + min / 2 of |dx|, |dz|: no root), so feet keep pace with any speed, stop when the
sprite stops, and slow when it is blocked. The core steps the clocks at 60 Hz with the rest; the
renderer draws at 20, so a frame should last 3 TV frames or more (the demo's walk: a two-step cycle
every 1 1/3 cells, about 2 a second at walking pace).

**A collision shape** (8 B): 0 kind (0 box turned by the yaw, 1 cylinder), 1-2 half sizes x and z
(1/16 cells; a cylinder's radius in 1), 3-4 bottom and top (1/16 cells above the sprite's y),
5-6 offset x and z (1/16 cells, in the sprite's frame), 7 spare.

**A light** (16 B): 0-2 x, 3-5 z (Q8 cells; offsets with a parent), 6-7 y (height units x 16),
8 radius (cells), 9 level (16ths of a light level, 0-48), 10 parent slot (`$FF` none), 11 flags
(bit 0 on), 12-15 spare. Its light adds to a vertex's by (1 - d²/r²) x level, terrain and models.

**A ground fog zone** (16 B): 0-2 x, 3-5 z (Q8 cells, the centre), 6 radius (cells), 7 density
(16ths), 8-9 the fog's top (height units x 16), 10 flags (bit 0 on), 11-15 spare. The game
switches and thickens them (morning valley fog, a haunted marsh); the core draws each as one
see-through sheet at its top: a vertex's opacity is the density x how deep the ground lies under
the top (full at 3 cells) x the slant of the look (1/sin, floored at 0.15) x a soft rim (the outer
35%), none where the ground is over the top, so hills stand out of it. The clouds' pale colour,
so it follows the day and the night with the palette.

**The register page** (`$3C20`):

| Address | | |
|---|---|---|
| `$3C20` | W | bit 0 FRAME DONE (the game's 60 Hz logic is consistent: the core may snapshot), bit 1 CLEAR (every slot off, results cleared) |
| `$3C20` | R | bit 0 TAKEN (a snapshot since the last FRAME DONE), bit 1 LATE (the renderer used an older snapshot), bit 2 RESULTS READY |
| `$3C21` | R/W | feature switches: bit 0 sun, 1 shadows, 2 clouds, 3 mist, 4 model shadows, 5 dither, 6 haze, 7 morphing |
| `$3C22-$3C23` | R/W | time of day, 1/65536 of a day (16 bits: the top 10 the 1024ths, the low 6 a fraction of one, so a slow day moves the sun a little every frame); the core doesn't advance it. A day/night switch is one write: the time that puts the sun over (or opposite) the player's longitude |
| `$3C24` | R/W | camera mode: 0 free (the registers below), 1 follow `$3C25` (behind it along its heading), 2 orbit `$3C25` (behind it along the yaw register's heading, which is absolute: the game turns the camera, the sprite turns on its own; John, 2026-11-09) |
| `$3C25` | R/W | followed slot |
| `$3C26-$3C2E` | R/W | free: x, z (Q8 cells, 3 B each), y (Q8 cells, 3 B); follow: back, up (Q8 cells, 2 B each), height offset |
| `$3C30-$3C33` | R/W | yaw, pitch (1024ths); follow: added to the sprite's |
| `$3C34-$3C35` | R/W | the pad word, as `$4218` reads it |
| `$3C36` | R/W | the pad's slot (with PAD in its flags) |
| `$3C38-$3C39` | R/W | the moon, 1/65536 of a turn east of the sun (its elongation: 0 new, 1/4 first quarter, 1/2 full, 3/4 last quarter); the core doesn't advance it: the game adds a month's share each day (the model's demo: a turn every 8 days), so it rises later each day and its phases follow |
| `$3C37` | R/W | star rate, 256ths: how fast the stars turn as the camera travels, against a true planet's (32 = 1/8, the default; 0 a sky that ignores travel, 256 a true planet). Only the stars: the sun and moon keep the true rate, as the sun's direction is the lighting's. Writable any frame (an area or a cutscene may want a stiller or livelier sky) |

**The world data** carries the world's circumference in cells (2 B; pole to pole is half of it),
written by the globe tool from its radius (2 pi r, rounded). The sun's longitude, latitude, the
stars and how fast the sky turns as you travel all scale from it; the core reads it at load.

**The results** (per slot 4 B, then the contacts): status (bit 0 BUMPED: a move was blocked and
slid, 1 ON GROUND, 2 CAN LAND: in a landing zone, flat, slow, 3 BLOCKED: no move possible),
zone number (the pass map's, 0 none), ground height under it (2 B); then a count and up to 64
contact pairs (slot, slot) whose shapes overlap and whose layer is in the other's mask; then 64 B,
each slot's animation frame (bit 7 FINISHED: a one-shot reached its end, so the game can chain the
next).

**The pass map** (SRAM, the area's, 2 B per 2 x 2 cells): byte 0 the block height (a flyer must
be at least this plus its clearance to enter; `$FF` a wall at any height; the valleys' cut passes
lower), byte 1 bit 7 WALK, bit 6 LAND, bits 0-5 the zone (0 none; a town, a cave mouth: the game
sees it in the results).

**A TV frame** (60 Hz), in the core: for each slot with MOVES: the preset's mode; PAD applies the
pad (turn, strafe, climb, forward, back, boost, with the preset's speeds and acceleration);
velocity, forward along the yaw, turn; then the rules: a walker's destination must be WALK and
not more than its step-up above where it stands; a flyer's must be at least the block height
plus its clearance; neither may overlap a SOLID shape. A blocked move tries x alone, then z alone
(sliding along walls), and sets BUMPED; nothing at all, BLOCKED. Then SITS sprites take the
ground's height, CHILD slots their parent's frame, the follow camera its sprite. Contacts by
bounding circles, then shape against shape. About 0.3-0.4 ms of the 16.7.

**A snapshot** (20 Hz): at the renderer's deadline (as bands, about 6.9 ms before the cycle's
first line at worst, 2.8 on the high flight: modelled, 2026-11-07; around line 677 of the 786, in
the third TV frame's picture), if a FRAME DONE has come since the last snapshot, the core copies the live table, the
lights, the registers and the camera it worked out (about 1.3 KB, ~15 us) and renders from the
copy; else it renders the last one again and sets LATE. The game can write the live table at
any time; FRAME DONE marks it consistent.

**What a game frame costs the 65816:** pass the pad (one store to `$3C34`), a few stores for
scripted sprites, one to three loads of results, FRAME DONE: about 10-30 us. In C the tables
are arrays pinned at their addresses, written by constant slot or a global index (816-tcc folds
a constant slot into one `sta.l`; a pointer costs about six instructions), as `hx_act`.

## The world and its objects (John, 2026-11-07 and 08)

Decided while flying the model's worlds on the PC (the live viewers, below).

- **A flat map that wraps both ways** (FF8's kind), not a globe: no poles, no edge. Latitude is a
  gentle sine band by z (`-flatmap L`, to L degrees), so the north can still feel northern; the
  day line still sweeps east-west, so flying east outruns the sun. The sun's response to travel has
  its own rate (`-sunk K`), as the stars' has (`-skyk`).
- **Its size: about 2,048 cells round** for ~40 places, mostly reached by airship (1,024 also
  built and flown). At 1,024, 40 places fit ~112 cells apart; at 2,048, ~190.
- **The curvature comes from the size**: a true sphere's, `CURV_K(C)` = 65,536 pi / C (`-curvc`:
  2,048 gives 101, 1,024 gives 201; the old 6 was a planet ~34,000 cells round). On foot it is a
  quarter of that, blended to the full curve by the airship's height. The core: a register.
- **The airship** (the game's preset, data, not the core): 30 cells a second, 60 with boost (B),
  its side-step boosted too (the core's pad rule now boosts the strafe); it climbs and sinks 240
  height units a second, so boarding reaches cruising height in under a second and landing takes
  as long. **Cruising is over every mountain** (the walls' top, 255, plus its clearance): a wall
  in the pass map used to block a flyer at any height, which on a whole world made every range a
  wall; now a wall is as high as the land goes. The hero walks at ~9.4 cells a second, ~14 running.
- **The camera** follows the airship exactly (it lifts and drops with it); it eases (~0.5 s) only
  after a landing, as the hero steps off beside the ship. On foot it keeps the landed ship's view
  and **never comes lower than 16 cells over the ground** (the higher of the ground under the hero
  and under itself), tilting down as it rises: from `r3d_live probe`, walking right up to the
  moored airship from every side with a castle and windmill near, the sprite layer's worst is 58 of
  a set's 67 tiles and 93 of 120 lines at 16 (87 tiles at the old 6.9; 12 the least that fits, with
  no margin).
- **Hybrid objects:** anything that can be drawn in BG1's own colours (towns, and likely bridges,
  ruins, docks) is a 3D mesh in the terrain layer, costing no sprite tiles or lines; only what needs
  its own colours is a sprite (the hero, the airship, castles). The airship stays a sprite.
- **Mesh objects and cloud puffs were drawn inside out** until 2026-11-07: their faces went to the
  rasteriser wound the other way, so the back-face test kept the far faces (towns showed their walls
  from inside, not their roofs; over a flight the kept puff faces were the camera-facing ones 34% of
  the time). Fixed; the trees and pines were wound right and are unchanged.
- **Clouds fade near the camera**: a puff's vertex thins from 16 cells to clear at 4, and the whole
  puff goes with the camera within 6 cells of its skin (the on-foot camera, 16 cells over high
  ground, can be at the puffs' height). Only the opacity the puffs already carry.
- **Pines are turned**, each by one of 8 steps of a quarter turn from its cell's hash (a table of
  8 corner sets), with the light wrapped ((b + 0.35) / 1.35) and a per-tree offset of up to 3/16 of
  a level: square to the world, every tree lit alike and a wood looked one flat green along some
  views, and wholly so backlit. `-pinesquare` the old.
- **Lava** (`-volcano [X,Z,A]`): a cone with a crater lake spilling through a notch in its rim and
  down its side, colours 13 (crust) and 11 (glow) at light 0, so it keeps its colour by night and in
  shade; lava is no footing. Two materials and a light of 0: nothing new in the core.
- **The moon is BG1's** again, drawn by the renderer as the sun is: radius 11, the highlands in
  colour 14 (the stars' fixed white), the maria in snow (12, a third by night), the same 8 maria
  (a 128 B mask); by day the sky a level brighter and the maria half that, dithered. Each pixel lit
  or not on the sphere (the crescent now tilts toward the sun; BG2's palettes cut 7 buckets a half
  and only left or right). `bodycheck`: 0 pixels off the sphere at every phase, both ways.
- **The sprite rule, said exactly:** 120 is screen lines with sprites on them; a picture's sprites
  are the same in all three TV frames (OAM goes up at the flip only), so each such line loses its
  siphon H-blank in all three: 72 B a frame a line.

**Place labels on BG2, pre-rendered** (modelled in the world viewer). Walking up to a place shows
its name over it; A enters it.
- The world tool draws each name once in a small proportional font (5 lines, capitals) with a
  one-pixel dark outline, a strip 7 lines tall, cut into 8 x 8 tiles that don't follow the letters,
  kept with the area's data. No font in VRAM.
- Touching the place, the game copies its strip into BG2's tiles in a window (32 B a tile) and
  points BG2's band at it (scroll over the place, window 2 to its width, the priority bit over
  BG1). No sprites, no siphon line lost.
- The slot is the BG2 moon's old block, the tilemap's rows 24-31: one map row and **14 tiles, a
  strip 112 pixels wide** (~26 characters at this size). The model's 40 names: the widest 75 pixels,
  10 tiles, 320 B.
- **Touching:** the core's zone (the pass map, 2 x 2-cell blocks, a 3.6-cell ring) says which place;
  the game then checks the hero's distance from that place's footprint box, turned with it, within
  0.75 cells of its walls. Walking straight at every place from 16 sides until its walls stop the
  hero, the label shows every time (524 of 524 at 1,024, 552 of 552 at 2,048). (`pass_zone` judged
  a block by one corner cell, so on two sides of a place blocks 3 cells off were left out; fixed.)

**The live viewers** (`fpga/hx422_3d/ref/r3d_live.c`, Win32): the model's world engine, renderer
and VRAM read-back in a window at 20 fps, keys for the pad (WASD, arrows, Shift, Space to board or
land, E/Q, T, C, L, V to the volcano, Enter for A), the sprite layer's cost in the title bar.
`tools/r3d-live.bat` (the 256-cell window, 1,024 round), `r3d-live-2048.bat`, and the whole
worlds built with `-DGN=1024` / `-DGN=2048` (`r3d-world-1024.bat`, `r3d-world.bat`): continents
from slow noise, 40 places streamed into the engine's 64 slots near the camera, the shadow sweep
windowed round the camera, a map and a sheet of the labels written to `build/`. ~3 s to start,
5-7 ms a frame on the PC.

**Flat ground, an experiment (John, 2026-11-08: the grassland shimmers under its light).**
`-flatground` (G in the viewers, START in the emulator's demo, `$3C2F` bit 0 there):
- the land and sand one light, 32/16 (two levels exactly: no dither), no slope, no terrain
  shadow, no haze. Haze alone over a flat level made a hard line at a fixed distance (`-dither2`'s
  half-level step), so the land is on the 4 x 4 dither and then lost its haze too;
- rock, dark rock and snow keep their whole shading (it was pulled halfway to the flat level; John,
  2026-11-09: "flat works for the grass, but the brown mountains lose their definition");
- the low woods' tops matte (24 + 12 x the sun's cosine, sixteenths) and mottled: a world-fixed
  noise blends the dark forest green into the canopy's in patches ~3 cells across, a second one
  moves the light +-4/16. Their rims, the pines, the sea, lava and objects keep their light.
Off, the pictures are byte-identical to before. The cart test flight (`r3d.hxv`, 3 min, recorded
from the PC emulator's core by `emu/r3d_flight.c`, `bkg.wav` under it) has it on.

## The plan: a generic renderer and a generic palette (John, 2026-11-09)

After step 3b, a review of the RTL against the goal that the core know nothing about the scene:
no materials, no terrain, no forests in the hardware, only generic GPU pieces driven by tables.
The scene's meaning moves into data (the front end's material table, the microcode, the frame's
registers), so a map editor can make as much on-screen variety as the colours allow. Nothing below
is built yet; the order of work is at the end. The pipeline's speed is to be gone through next,
from the lessons below.

### What is scene-specific today

The geometry engine (`hx_3d_geo.v`) is already generic: its program and constants are data. The
special cases are all in `hx_3d_rast.v`:

| Special case today | Generic replacement |
|---|---|
| Water (materials 1, 2) always on the 4 x 4 dither (`fourby`) | a dither-mode field in the render state |
| Shadow = 4 + 6/16 of the light, only above 4 (`sh_s`) | a shadow table, shade to shadowed shade, loaded per frame |
| Empty pixel = material 15 (the sky), on the 2 x 2 | a background register (a colour family) and the per-row shade table the scene already has |
| The forest crease marks only plain ground (`t_shadow == 2`, `t_terr == 1`) | caster mask / receiver class: a caster marks a pixel when its mask has the pixel's class |
| The "plain ground" bit in the colour RAM | the receiver class |
| The shadow's depth window (+1/16, -1/8, +-2 in inverse depth) | registers |
| The clouds' see-through threshold and pattern offset | the render state's plane mode (opacity cut) and pattern-offset field |
| Fixed Bayer and 2 x 2 tables | loadable dither tables (this doc always said register-loaded) |
| Lava's light forced to 0 (the model's vertex light, materials 11/13) | an emissive flag in the material table: the front end gives a fixed shade; the raster needs nothing |
| The VRAM layout written out twice (shared slots 208/512, the record's offsets, the 38,400 B slot, CGRAM at 34,560) | a 720-entry tile-to-offset table a parity (~1 M9K), so resolution or letterbox is data |
| Band order, band height, screen size as bare numbers (`8'd31`, `10'd959`, `5'd29`) | parameters |

**The render state.** Each triangle carries a 4-bit index into a 16-entry table loaded per frame:
depth test and depth write, dither mode (none, 2 x 2, 4 x 4), plane mode (none, two-family mix,
opacity cut), pattern offset, receiver class and caster mask, which shadow table. The raster reads
its fields and nothing else; water, clouds, creases and models become entries.

Clean-ups that change nothing: the encoder's dead `o1`, `o3`, `o1_n`, `o3_n`, `shd`, `pk`, `ps` and
`p` (the drainer computes the offsets); `hx_3d_geo.v`'s comment that `rast_done` pulses when the
triangle is drawn (it now pulses at the handover); and `hx_3d_rast.v` split into modules along its
seams (sequencer, call reader with the cache's tags, prefetcher, bus arbiter, raster, encoder and
drainer), the reader being test harness that the terrain front end replaces.

### The palette: 8 colour families x 8 shades

The old palette tied each BG1 colour to a terrain element (deep water, grass, forest, road, ...),
4 light levels each. The new one is generic and gives up some attempted realism for variety, so
that as few things as possible need the OBJ layer:

- **BG1's 16 colours are 8 families x 2 bases:** red, orange, yellow, green, blue, violet, gray, and
  teal as the spare pair (orange's dark end is already brown). BG1 index 0 is transparent, but it
  shows the backdrop (CGRAM 0) and colour math still applies there (CGADSUB bit 5), so the gray
  family's dark base is the backdrop and all 16 are usable. The masked side columns then need the
  colour window's clip to black, since CGRAM 0 is no longer black.
- **BG3's 4 levels make each family an 8-step ramp:** shade 0-7 picks BG1 `family x 2 + (shade >> 2)`
  and BG3 `shade & 3`. BG3's index 0 shows the fixed colour, so one of the four is COLDATA, set at
  the flip. Dithered between neighbours (the 2 x 2 checker), 15 shades a family; the old scheme had
  7. Each light step is half the size, which also helps the pops (lesson 7 below).
- **Subtract, not add** (CGADSUB bit 7). Measured with a palette fitter (all 16 bases and the 4
  levels solved together against even-lightness ramps with a slight hue shift, in OKLab) and
  mocked up on the model's own frames: adding washes every family's dark half towards gray (red and
  orange nearly meet, yellow and green go olive); subtracting starts bright and takes light away,
  so the darks stay saturated (brown to orange, olive to yellow, cobalt, emerald) and shadows keep
  their hue. Fit error 0.10 (add's best 0.18). The cost: a step at shade 3 to 4, where the ramp
  changes base (most in blue and teal); the dither between them softens it. The fitted palette
  (0-31; dark base / light base):

  | Family | Dark | Light |
  |---|---|---|
  | red | 17,6,8 | 31,20,20 |
  | orange | 17,7,0 | 31,21,14 |
  | yellow | 13,11,0 | 27,24,10 |
  | green | 8,12,0 | 19,26,16 |
  | blue | 6,10,16 | 21,23,31 |
  | violet | 11,9,17 | 27,21,31 |
  | gray | 10,11,11 | 25,23,24 |
  | teal | 0,12,11 | 16,25,26 |

  BG3 subtracts 0 (COLDATA), 4,3,3, 8,6,6, 12,9,10. To do: gray's light base to a true white (the
  mockups' snow and sails came out gray); the fitter into `tools/`.
- **Time of day without touching BG1.** COLDATA can't wash the whole screen on top of the light
  layer: colour math is one operation a pixel, and its second operand is the sub screen (BG3) or
  the fixed colour, not both (CGWSEL bit 1); with BG3 on, COLDATA shows only under BG3's index 0.
  So the wash is the light layer itself: COLDATA and BG3's 3 colours tinted per frame (8 bytes; a
  warm sunset subtracts less red, a cool night less blue) and the darkness by INIDISP's master
  brightness. The 16 BG1 colours never change. The sky's family is the renderer's choice per frame
  (blue by day, red or orange at sunset, violet at dusk), a BG1 index, not a palette change. In the
  mockups the night sky was too bright: the renderer should take lower sky shades at night.
- **Other splits of the 16, if 8 steps prove coarse:** 5 families x 3 bases (12 steps); or gray with
  3 bases (12 grays for clouds, stone and sky) and the hues with 2. 8 x 2 is the balance chosen.
- **Later, if wanted:** the tilemap's high bytes written per frame (VMAIN increment on the high
  byte, 720 B) into a second, flipped map would let each 8 x 8 tile pick a BG3 set (plain or
  tinted), at the cost of NES-style clash at tile edges. The OBJ VRAM this palette frees would hold
  the map.

**The pixel is `{family 3, shade}`, never a material.** The band's colour RAM holds the family, the
shade undithered (6 bits: 8 steps and their fraction), the receiver class and the mark: 11 bits
against 10 today (+1 M9K). The shadow table and the dither then run once, at the encode, and BG1 and
BG3's bits fall out of family and shade. The two pre-dithered levels the colour RAM holds today go.

**Materials become a software table** in the front end (the geometry engine's constants, not per
pixel), so there can be far more than 16: material to family, shade range (dark and lit), blend
partner, flags (emissive, dither mode, render state). The per-vertex material blend (two materials
a triangle, each corner's share as a plane against the pattern) already gives soft borders between
families, along the land. Mocked up on the model's flights:
- **water** in the blue family at both depths (teal read green next to the grass);
- **two styles that mix:** *natural* (grass green, sand yellow, rock gray, forest teal) and *bold*
  (light grass yellow, sand orange, rock and dark forest violet) are only table entries, so one
  world can use both. Mostly lush green with **straw** patches (yellow, darker than the sand so
  beaches stay apart) as everyday variety, **ochre** (orange) for a region or two (badlands, autumn
  valleys, round a volcano); a world-fixed dryness map painted by the editor, the borders dithered.
  Golden (the sand's own yellow) runs into beaches.

The limit is the 64 colours on screen (8 families x 8 shades, and the dithers between), not the
number of materials; the light layer's tint re-moods all 64 by area or time.

### Lessons from steps 1-3b

1. **M9K is the binding limit, then LE and routing; multipliers are nearly free** (26 of 112 used).
   Tile bins died on M9K (~58 needed); fixed-function setup died on LE and congestion (97%).
2. **Microcode for irregular, low-rate arithmetic; fixed function only per pixel.** Each hazard rule
   in the engine's ISA bought 96 MHz; the simulator enforces them.
3. **The time goes to geometry and the bus, not pixels:** the engine ~80% of a frame, the raster ~8%;
   in 3a, ~258,000 byte accesses at ~9 clocks each dominated. The SRAM is one byte an access
   (`hx_sram2`, access length 5-7 plus arbitration), so bytes a frame is a first-order cost: the
   model's worst ~140 KB read plus the 35 KB record is ~16 ms of the 50 at ~9 clocks a byte.
4. **Overlapping stages beat speeding them up:** the raster beside the engine, the buffered encode
   and the prefetcher took the forest route from 32.2 to 19.1 ms average.
5. **Vertex reuse matters, and a small cache gets most of it** (64 entries 65%, 512 entries 69%);
   reuse that follows the mesh's own shape (a grid's rows) should do better than hashing.
6. **Six bands stream the geometry six times:** the price of fixed memory, so the per-band work must
   be as small as possible and anything that can be done once a frame should be.
7. **Pops come from thresholds flipping together** (light steps, LOD switches, clock steps):
   continuous inputs, slides, and smaller steps (the palette above) all help.
8. **Verification:** a bit-exact C specification, byte-identical records and planted faults worked;
   rebuild before trusting a check; iverilog's `always @*` doesn't run until an input changes
   (continuous assignments instead).

### The pipeline, to start from

To be gone through for speed next; the shape the lessons point to:

| Stage | Runs | What |
|---|---|---|
| 0. Pre-pass | once a frame | Generic *drawable* records (generator, box, data address, transform): terrain blocks by ring, meshes, pine instances, cloud puffs. Each box tested once, its screen rows give a band mask, the visible ones kept on chip (~1 M9K). Replaces the call's band byte; box transforms once instead of six times. |
| 1. Generate | per band | A microcode program by drawable kind: **grid patch** (a two-row buffer of projected vertices: each vertex projected once a band), **mesh** (the 64-entry cache, exact for meshes of 64 vertices or fewer), **instanced** (one template, a transform an instance). |
| 2. Transform, curve, project | microcode | A fused projection operation or a second 40 x 28 multiplier (multipliers are spare). |
| 3. Setup | as now | |
| 4. Raster | as now | The render state replaces the special cases. |
| 5. Resolve and encode | per band | Clear on read (0 written behind the encoder: saves 6 x 8,192 clocks, ~0.5 ms); shadow table, dither, family and shade to BG1/BG3; the layout table. |

Bus: a grid patch needs ~3 B a triangle (~5 B a vertex, 81 vertices, 128 triangles) against ~29
for today's calls and missed vertices (an estimate, not yet modelled); a burst mode for the 3D port
in `hx_sram2` (the grant held for N sequential bytes) should bring ~9 clocks a byte towards the
access length.

### Measured: `r3d_pipe` (2026-11-09)

`fpga/hx422_3d/ref/r3d_pipe.c` measures the pipeline stage by stage with the bus in, and prices each
change in M9K (John: block RAM is the scarce resource). The engine's clocks are exact (the
simulator on the core's program, every call in every band it reaches) and so is the raster's
hand-over; the bus is bytes x clocks a byte (9 today); variants not built are estimates (shadow
tags for other caches, the program's measured miss path for projections saved). The "3c" rows
estimate the real front end: the model's own per-pass SRAM bytes (`-tridump` now writes `fNNN.fe`
beside each frame; the records are unchanged) and a transform of 40 clocks a fetched vertex. M9K by
the device's packing; the baseline is the last fit's 53 of 56. Run: `r3d_ref -tridump -nosky
-forestpath fly <dir> 120`, then `r3d_pipe <dir> 120`.

Forest route (120 frames), average / worst ms, and M9K:

| Variant | ms | M9K |
|---|---|---|
| As built (6 x 32 lines, cache 64, encode buffered; the call harness) | 34.8 / 53.7 | 53 |
| + clear on read | 34.2 / 53.1 | 53 |
| + burst bus port (~6 clocks a byte) | 29.4 / 46.1 | 53 |
| - encode buffer | 36.6 / 55.7 | 47 |
| cache 128 entries | 34.5 / 53.6 | 56 |
| perfect reuse (a vertex once a band: a grid row buffer's bound) | 34.4 / 53.5 | 53 |
| fused projection | 34.0 / 52.5 | 53 |
| 8 bands of 24 lines | 38.3 / 59.6 | 46 |
| 12 bands of 16 lines | 44.5 / 70.1 | 37 |
| 3c estimate, as built | 24.8 / 37.9 | 53 |
| 3c, + perfect reuse, fused projection, transform on 2 multipliers, burst, clear on read | 20.3 / 31.8 | 53 |
| the same, 8 x 24 lines | 21.4 / 34.4 | 46 |

(The high flight, 60 frames: 24.4 / 32.4 as built, 14.2 / 18.4 3c with all four.)

What it says:
- **The engine is the frame.** 18.1 ms of it on the forest route; the raster 3.1 ms busy (~9%),
  and the engine waits on the raster under 0.1 ms a frame: a deeper triangle queue buys nothing,
  and the 26 M9K of band Z and colour serve a unit idle ~90% of the time (they buy the band's
  size, not its speed).
- **Today's frame is mostly the test harness:** ~14 ms is the reader's serial work (~37 clocks a
  call, a missed vertex's 9 bytes at 9 clocks each); the burst port's 5.4 ms is there too. In 3c it
  is 0.8 ms.
- **Vertex reuse is saturated:** the 64-entry cache misses 7,613 corners a frame against 7,286 for a
  vertex projected once a band. Cache 128 (+3 M9K) buys 0.2 ms; a grid row buffer only for speed,
  0.3 ms.
- **Projection is ~3 ms** (7,613 a frame at 40 clocks measured): fused, ~0.7-1.5 ms.
- **The engine's clocks, by the profile** (219 a call-band, 7,945 call-bands, 4,370 triangles a
  frame): the corners' bookkeeping (the entry, the hit path's copies, the flags; not projection)
  ~36%; projection ~17%; the facing test ~9%; a drawn triangle's setup ~150 clocks, ~40% (its
  outputs `s_out` 12%, bounds and box 13%, the haze 5%, the planes 4%).
- **The encode buffer is worth its 6 M9K** (1.9 ms, 0.31 ms an M9K), less with a burst port.
- **Band height is the M9K lever:** 24-line bands free 7 M9K for ~1.1 ms in 3c (0.15 ms an M9K),
  the cheapest block RAM there is; 16-line bands free 16 for ~3.5 ms (today's harness).

Not yet measured (they need a changed program, not a replayed one): corners addressed in the cache
in place (index registers instead of copies; the hit path's ~50 clocks a call-band, ~4 ms
estimated); the planes (Z, blend) worked out in the raster's own setup on its idle multiplier
instead of the engine's (~70 clocks a triangle, ~3 ms estimated).

### Built: the first fixes (2026-11-09, John: "let's do those fixes")

1. **Clear on read** (`hx_3d_rast.v`): the encoder writes 0 behind itself (a clock after each pixel's
   read, to the address it read), so a band's RAMs are clean when the next starts; the full 8,192-clock
   clear runs only for the first band after `on` (or after a band cut short: `on` dropped). The
   cache's tags still take their 64 clocks. With it, the clean-ups: the encoder's dead offsets
   (`o1`, `o3`, `o1_n`, `o3_n`, `shd`, `pk`, `ps`, `p`, `ew`) and `hx_3d_geo.v`'s `rast_done` comment.
2. **Corners in place** (`emu/r3d_geo.h`, `hx_3d_geo.v`): a new operand mode, RF[sa + XQ] (smode 0
   with imm[11], free outside jumps and SETX/LDX; one mux input in the engine's operand address); a
   call with all three corners in front points XQ, XA, XB at their words (the cache entry or the
   call's own slot) and setup() reads them there, so a hit is its flag and a taken jump and nothing
   is copied; a cut call builds its polygon in the Q slots laid out as corners' words. The reader and
   the cache are unchanged. 461 words.
3. **The planes in the raster** (`hx_3d_rast.v` R_PLN, `emu/r3d_geo.h` g_planes): the engine hands
   over the corners' iz and w and rD (`O_IZ1`, `O_IZ2`, `O_MW1`, `O_MW2`, `O_RD`, in place of the four
   slopes) and the raster works out the Z and blend planes' slopes before its setup, on a second 40 x
   28 multiplier (operands, two half-products, the sum; 15 clocks), width for width as the program
   did: N = dy2 dv1 - dy1 dv2 exact (|N| < 2^38), then (N x rD) >> 14, 32 bits kept. The raster was
   idle ~90%; the engine waits on it 0.15 ms a frame after this. 422 words.

`r3d_geocheck` (every call's triangles against r3v_tris, byte for byte, and the records through
the engine): PASS after each, on the bench flight (155,656 calls), the forest route (1.13 M calls),
the high flight (483,173) and both random scenes. `r3d_pipe`, forest route, average / worst:

| | Before | After 1-3 |
|---|---|---|
| Engine clocks a call-band | 219 | 148 |
| Today's core (the call harness) | 34.8 / 53.7 | 30.7 / 46.9 |
| 3c estimate, as built | 24.8 / 37.9 | 19.6 / 28.9 |
| 3c, + fused projection, transform on 2 multipliers, burst port | 20.3 / 31.8 | 15.0 / 23.2 |

Fit with all three (`build-fpga -Core3D`, main.qsf's seed): **12,981 LE (84%, +173), 53/56 M9K
(unchanged), 40 multiplier elements (+14: the plane multiplier), slack +0.106 ns at 96 MHz.**

The RTL bench (`tb/hx_3d_rast_tb.v`, +cart: two forest frames and the two random scenes through the
real arbiter under mixer and mover traffic), every record byte for byte, PASS at each step:

| Frame (ms) | Before | 1 | 1 + 2 | 1 + 2 + 3 |
|---|---|---|---|---|
| Forest frame 0 | 36.4 | | 34.4 | 32.6 |
| Forest frame 1 | 38.2 | | 36.0 | 34.1 |
| Random 0 | 49.8 | 49.4 | 49.1 | 48.9 |
| Random 1 | 39.7 | 39.3 | 39.1 | 38.8 |

(The random scenes are clipping and guard-band stress with no reuse: they barely take the fast path.
The bench's harness reads each call and its vertices from SRAM, which 3c replaces.)

**Not done, and why.** *24-line bands*: they free 7 M9K for ~0.5 ms average and ~1.9 ms worst in 3c
(3.8 ms today); the generic plan's three M9K (the 11-bit pixel, the layout table, the drawable list)
fill the chip exactly, so they're the reserve to draw on when something needs block RAM, not a change
to make ahead (and they'd need the band delivery order re-derived). *The burst bus port*: each access
is the access length plus ~5 clocks (two registered hand-shakes, the client's states); a streaming
port means changing `hx_sram2`, which the mixer, SD DMA and the 2D core share, for ~1.2 ms in 3c
(5.9 ms of today's harness): to be designed with 3c's fetch unit, whose sequential block reads are
what a burst serves.

### Built: the colour families in the model (`-fam`, 2026-11-09)

Step 2 of the order below, behind an option (without it every record and CGRAM is byte-identical).
The model keeps its materials for its checks; a last pass (`fam_resolve`) turns each pixel's
material and light before dithering (`fb_s`, kept by the raster, the sky and its bodies) into a
family and a shade through the material table (`FAM_MAT`: family, shade at no light, at full light;
emissive materials have the two equal), dithered 2 x 2 in quarters (water and the near ring's fine
ground 4 x 4), then BG1 index `2 f + (v >> 2)` and BG3 index `3 - (v & 3)`. The encode and the
preview take those; the preview applies the PPU's subtract (BG1's index 0 the backdrop, BG3's the
fixed colour) and the master brightness, and the layout round trip still checks every pixel.

- **The palette** (`FAM_BASE`): the fitted subtract bases, gray first so its dark base is colour 0
  (the backdrop); gray's raised to 16,16,17 / 31,31,31 so snow and sails are white and its ramp stays
  even (the fit's 25,23,24 top read gray; a white top alone made a hard checker at shade 3-4).
- **The time of day without touching BG1:** `fam_palette` takes the hue of the day's light from the
  model's own day/night grass colour: each channel the light lacks is subtracted more (the wash, on
  all 4 shades), the darkness is the master brightness (16 x sqrt of the grass's brightness, 5-15),
  and the sky's family (blue, violet, red, orange) and how high its shades go come from the model's
  sky colour.
- **The record:** CGRAM as before, plus word 126 = COLDATA (BG3's index 0, the brightest shade: 0 by
  day) and byte 254 = the brightness | $80 (subtract), in palette 7, which nothing uses.
- `-tridump` refuses `-fam` until the back end has the family pixel.
- **After the first look (John, 2026-11-09): "too dithered and shiny white" by day.** The quarter
  dither's sparse dots crossing a family's dark and light bases read as white glitter, and lit
  ground sat on the fit's pastel tops. Now: the light bases saturated (red 31,13,12, orange
  31,17,5, yellow 29,25,6, green 15,26,6, blue 12,19,31, violet 24,14,31, teal 5,24,22; gray stays
  white), the shade dithered only at halves (a checkerboard, as `-dither2`; the near ring's fine
  ground keeps the 4 x 4); the sky's top by day scaled by its brightness to the power 1.5, so the
  night keeps it low. **Water** takes one shade a depth (deep blue 2, shallow 4) with no light and no
  dither, so it no longer shimmers; it goes down two shades by night in half steps (a whole sea at
  once, a few times a dusk) and a shade under a model's shadow. Clip `r3d_fam_v3.hxv`.
- **No sunlight at all: `-fixedlight` (John, 2026-11-09):** "get rid of the dynamic lighting from a sun
  source altogether; shadows just under objects to make their navigation easier (the airship
  especially, landing)", since the moving sun was what kept flipping shades (the shimmer, the pops).
  Every surface lit by one fixed light (the baked one, from the north-west, ~50 degrees up: hills
  and models keep their form); no exposure, no terrain shadow sweep, no cloud shadows on the ground;
  a model's shadow falls straight down, outlined by its upward faces. The sun still sets the time
  of day (the families' tint and brightness, the haze, the sky's bodies); by night a lit surface
  sinks toward its ramp's dark end (a quarter of the shading kept, the daylight in eighths), to
  keep v2's dark nights. Clip `r3d_fam_fixed.hxv`. Without it, the records are unchanged.
- **The sky by colour (John, 2026-11-09: day to night showed "bright off colours"):** the sky had
  switched families (blue, violet, red, orange) by the frame's sky colour, so the dusk jumped
  blue -> a vivid purple band -> deep red. Now for each light the sky takes (0-48), the colour the
  old palette shows there (its day/night sky fades smoothly) is made of the two of the 64 family
  colours, as they come out (BG1 - BG3, then the brightness), whose 4 x 4 dither comes nearest,
  close pairs preferred: the sunset now fades blue -> mauve -> salmon -> dusky purple as the old
  one did. For the core: the background is a per-row table of two entries and a mix (from the
  sky's light a row), not a family and a shade.
- Tried and backed out: dimming the land at dusk harder (the wash x 16, the brightness by the old
  palette's land brightness ^0.8): the water went black at sunset and the sky's pairs went tan.
  INIDISP and COLDATA alone can't do it (John asked, 2026-11-09): both are in use, and a subtract or
  a brightness acts on every colour alike, so it can't turn the greens olive and keep the water blue.
- **The land at dusk (2026-11-09):** while the sunset's warmth lasts (set_palette's w, `sun_warm`:
  peaks with the sun just over the horizon, 0 by full day and full night) each lit material's colour
  (not water, not the sky) moves from its family colour toward the old palette's, by the warmth, and
  is made of the two nearest family colours, dithered 4 x 4, as the sky: the greens go olive and
  warm with the sunset; day and night stay the families' own. For the core: a per-frame table of
  material x light (16 x 49) -> two entries and a mix, used only while the warmth is on (the CPU or
  ARM fills it; ~1 M9K, or SRAM). Clip `r3d_fam_fixed.hxv` (-fam -fixedlight).
- **John on the dusk blend: "looks worse".** Next idea (his): **`-split`**, BG1's 16 colours split,
  7 terrain (deep, shallow, sand, grass, dark green, rock/dirt, snow) and 7 objects (blue, cream,
  green, wood, lantern, white, red; a model's pixels are the ones drawn with `cur_terr` 0), colour 0
  (the backdrop) the sky, 15 the sun, moon and stars; each colour's 4 shades are the 4 gray
  modifiers subtracted (BG3 index j takes 0, 4, 8, 12); shades baked from the fixed light (half
  shades a checkerboard, a bias a material so light and dark grass share one colour); nothing about
  a colour changes with the time. Darkening the night **by the modifiers** (all 4 grayer) turns it
  electric blue and green: a gray taken from every channel zeroes the weak ones first, so colours
  get more saturated as they darken (grass 14,26,7 - 14 = 0,12,0). Darkening **by the master
  brightness** instead (`SPLITB=1`: 15 by day to 4 by night, the modifiers fixed) keeps every hue
  and reads like the old palette's night. Clips `r3d_split.hxv`, `r3d_split_bright.hxv`.
- **The far snow caps under `-split` (John, 2026-11-09):** green in the snow was dark rock (11),
  which the merge had folded into the dark forest's material (8), so `-split` drew it dark green;
  under `-split` dark rock stays 11, rock's slot a shade darker (1,686 green pixels touching snow in
  40 frames -> 26, real trees at the tree line). The brown left in the caps was the snow/rock blend's
  dither: **`-farclean N`** (default 40 cells) draws a triangle with snow in it past N cells with no
  dither (the larger share of the blend, a whole shade); everything else keeps its dither (cutting
  it for all far ground was tried: John found the end "too close" at 40, and at 120 the caps went
  dithered again). For the core: the pixel's depth against a register, and the snow material.
- **A fourth ring: the draw distance 128 -> 256 cells (John, 2026-11-09: "the large mountains pop in
  and out too much from the distance").** They popped because they sat in the fall past 112 cells,
  which drops everything 105 cells in the last 16 to hide the 128-cell edge. Softening the fall
  for free was tried first (from 88, 72 or 56 cells, the same drop at 128): the mountains then
  vanished altogether, nearer. Now level 3 (a vertex every 8 cells, the same baked maps as the other
  levels: material, light, mix, shadow, block bounds) draws ring 3 from 128 to 256 cells; ring 2's
  outer edge goes out to the 8-cell grid (128-135 cells a side) and gets a 2 x 2 band and a morph to
  level 3 (40 cells wide, full 16 cells inside its edge: the edge steps 8); ring 3 is centred on 8
  cells; the fall now starts at 192 cells (K 480: twice the old drop at the edge, for twice the
  distance), so a mountain stands to 192 cells and sinks over 64. `-rings3` is the old layout,
  byte-identical. Measured on the clip's flight (40 frames, `r3d_cost`, encode buffered): 9.4 ->
  11.4 ms average, 12.0 -> 14.4 the worst, all of it ground (+2,000 calls a frame); the rings' pop
  (`pops 60`) 0.31% -> 0.32% of pixels; no holes. For the core: the grid window has to reach 256
  cells round the camera, 512 cells a side, not 256 (4x the terrain's SRAM, and its streaming);
  the model's 256-cell test terrain repeats, so its far ring shows the near land again.
- **The horizon darkened (`-hdark N`, John, 2026-11-09):** under `-split` the terrain (land and
  water, not objects or the sky) loses shade from N cells (96) to 2 whole shades darker at 256, in
  half shades: the far sea a deeper band, the far hills set back. Compared with a fade into the
  sky (the far land dithered with the backdrop from 128 cells): the sky is lighter than the land, so
  its dots read as noise in the snow and grass, as the far snow's dither had. 0: off (byte-identical).
  For the core: the pixel's depth through a small table to a shade subtract.
- **No dither: `-solid` (John, 2026-11-09: "I don't like the dithering"):** with `-fam`, every
  pixel takes one whole shade (rounded). A material blend takes the larger share, a see-through
  cloud is drawn where it is half opaque or more, the levels (clouds, the moon) are rounded, and
  there is no dusk blend. The sky is one family colour a row: the nearest to the old sky's, but
  never darker than the row above. BG1's 16 colours stay fixed day and night, as in all of `-fam`.
  For the core this is a mode bit: a fixed threshold in place of the pattern.
  Clip `r3d_fam_solid.hxv` (`-fam -fixedlight -solid`). The dusk sky becomes two or three flat bands.
  John meant the sky only: `-solidsky` applies just the sky part, and everything else keeps its
  dither. Clip `r3d_fam_solidsky.hxv` (`-fam -fixedlight -solidsky`). The sky's colour stays in the
  blue family, its shade rounded from the light, with the top lowered by night (`fam_skyhi`). The
  nearest of all 64 colours had jumped hue through the change (blue, gray, red, beige: "mangled").
  John found it worse.
- **The sky on the backdrop: `-skybd` (John, 2026-11-09: "go back to not using BG1"):** BG1 leaves
  the sky transparent. The backdrop (CGRAM 0) is set each frame so its brightest band is the old
  palette's horizon sky. BG3's 4 shades subtract from it in bands by the light, darker going up, with
  no dither. So the dusk fades through the old colours (blue, mauve, peach, navy).
  - There is no HDMA for a per-line colour: the siphon uses all 8 channels. The cost is one CGRAM
    word a frame.
  - The stars and the moon are BG1's white.
  - Index 0 had been the gray family's dark base, so gray shades 0-3 are gone. Rock's go to the blue
    family's dark base (slate) and snow's to shade 4. BG1's 1-15 never change.
  - `-nodusk` turns off the land's dusk blend.
  - Clip `r3d_fam_skybd.hxv` (`-fam -fixedlight -skybd -nodusk`). The VLC plugin's frames match the
    model's previews.
  - `-skyflat` (John: "just make the sky one solid color"): no bands. Every sky pixel takes BG3's
    index 0 (COLDATA), and the backdrop is the old sky at half its light. Clip `r3d_fam_skyflat.hxv`.
- **The sky as a per-line gradient: `-skyline` (John, 2026-11-09):** the backdrop gets a colour on
  every line, written by an HDMA channel taken from the siphon.
  - The channel runs in mode 3 to $2121: it writes CGADD 0 twice, then the colour's two bytes. That
    is 4 B a line, all 192 lines, so no mid-frame switch. The siphon drops to 20 B/line, about 2.3 KB
    a game frame of the ~12 KB spare. Use channel 5, because channel 6 is the subtitle/moon band's.
  - A line's colour is the old palette's sky at that row's elevation (`b2_skycol`, which follows the
    pitch), worked back through the brightness and COLDATA. The sky's BG3 is 0.
  - The result is a 15-bit gradient: no dither, no bands, and BG1's 1-15 never change.
  - `<prefix>.bd` holds each frame's 192 backdrop words.
  - Model only so far: the record, `r3d_hxv`, the player and the VLC plugin don't carry the table
    yet. Preview `r3d_fam_skyline_preview.mp4` is made from the model's PNGs.
  - `-farclean` now also applies under `-fam -skybd`/`-skyline`, not only `-split`. Past 40 cells a
    snow pixel takes the larger material and the nearest whole shade: no dither in the far snow caps
    (John: their distant dithering had come back).
- **The gradient on BG2: `-skybg2` (John, 2026-11-09: "its own background", without using colour 0
  "so we don't kill transparency"):**
  - BG2 is one opaque tile everywhere, in BG2's colour 1. The HDMA channel rewrites that colour each
    line (CGADD 17: $2121 twice, then $2122 twice, 4 B a line).
  - BG2 sits below BG1 and is out of the colour math, so the line's colour is final before the
    brightness. BG1's index 0 (transparent) is the sky and shows it.
  - Showing something behind BG1 takes BG1's index 0, so the gray family's dark base (the backdrop
    through index 0 before) needs another slot. It takes red's dark slot (index 2). Red keeps its
    light base, and lava's crust, red's only dark, uses orange's dark. Rock and snow are back to
    their grays.
  - The backdrop (CGRAM 0) stays black for the side columns.
  - BG2 also has room for detail later: a horizon or cloud strip in its other colours, over the
    gradient.
  - Preview `r3d_fam_skybg2_preview.mp4` (`-fam -fixedlight -skybg2 -splitmtn -nodusk`).
  - **On the player it is the backdrop, not BG2** (2026-11-09): BG1's index 0 shows whatever is
    behind it, so the backdrop gives the same pixels. In the core, BG2 is the place labels' band, its
    map is BG1's and BG3's (8 spare rows), and VRAM has no room for a full-screen layer.
  - What frees colour 0 for the sky is moving the gray's dark base off index 0. The gradient's layer
    doesn't matter for that. The model's name `-skybg2` stayed.
- **The gradient on the player (`fmv2.asm`, `hx_fmv2.c`, `r3d_hxv.c`, the VLC plugin):**
  - Header +222 = 1. CGADSUB is `$81`: the backdrop is out of the subtract, so its colour shows as is.
  - HDMA channel 5 leaves the siphon. It runs indirect, mode 3 at `$2121` (CGADD 0 twice, the colour's
    two bytes), from a 768 B table in `$7F` (`hx_fv2_gbuf`, two of them, by parity).
  - Each record carries its table as a run with a new target, 2 (WRAM: WMADD, then a DMA to `$2180`).
    It goes in V1, into the buffer of the record's parity. The flip points channel 5 at it.
  - Channel 5 is armed in the window and enabled at line 16, before its hblank:
    - Its first line is the dummy (the hardware may or may not transfer it) and carries row 0, which
      the CPU also writes before the unblank.
    - Its table carries rows 1-191 on lines 17-207, so all 192 rows are covered, not just the siphon's
      lines from 36.
    - The line-35 priming leaves channel 5 alone (HDMAEN from `f2_hen`). A late burst leaves it
      unarmed (`$DF`), and the sky keeps the last row's colour for that picture.
  - The siphon is 3,416 B a pass. Channel 5's 680 B go in V1 and V2 as runs of their own:
    V1 9,640 B, V2 8,872 B, both under the 9,648 the 192hq clips carry.
  - The loop is 3,040 of its 3,072 B.
  - The standalone loop only: `hx_fmv_start` (under a game) refuses a gradient clip for now.
  - Checks:
    - `r3d_hxv` replays the WRAM buffers and checks the shown one after every flip. A run never
      writes the buffer on screen.
    - The VLC plugin matches the model's previews on all 600 frames (within 1/255).
    - A flight without `.bd` files packs byte-identically to before.
    - ROMs build (r3d_play, fmv_game, fs2_engine, c6).
    - Not yet run in the emulator or on the cart.
  - Clip `r3d_fam_sky.hxv`.
  - **It did not work on the cart** (John, 2026-11-09). Not yet diagnosed; the code is kept.
- **Back to line dither, no HDMA: `-skyld`, `-skyramp` (John: "go back to line dither but even lower
  in contrast"):**
  - The sky is in BG1's colours again, and a whole line is one colour. The backdrop is black. Gray's
    dark base stays in red's slot, for `-splitmtn`'s stone.
  - `-skyld`: each row takes the pair nearest the old sky there, and rows take the upper colour by an
    8-line order. `SKYK` weights the pair's contrast:
    - SKYK 1 matches the old colours but stripes visibly at dusk (red and beige).
    - SKYK 2 and up pick single colours: flat bands. The palette has no dusk mauves or peaches near
      the targets.
  - `-skyramp`: the blue family's ramp, each line between two neighbouring shades by the light. That
    is one BG3 step, the least contrast the palette has. There are no hue jumps, but no sunset colours
    either, and the day sky is a deeper blue.
  - Clips `r3d_sky_lines.hxv` (`-skyld`, SKYK 1) and `r3d_sky_ramp.hxv` (`-skyramp`), both with
    `-fam -fixedlight -splitmtn -nodusk`.
  - `-skyramp`'s lines changed with the time of day (John: "the lines in the ramp are different when
    the palette changes"). The ramp's top shade (`fam_skyhi`) fell with the light, which moved every
    row's place between two shades.
    - Now the range is fixed (the sky material's own, 2-6), so a row's shade depends on its elevation
      only. The pattern moves only with the pitch, and the palette alone darkens it.
    - Over dusk, the row pattern changes about half as often.
    - The night sky is a lighter navy than before.
- **Decided: BG1 stays fixed day and night** (John, 2026-11-09, after a suggested global hue rotation
  of the palette). The time of day comes only from COLDATA, BG3's 3 shades and the brightness, which
  are already per-frame data. A hue rotation would swing every colour round the wheel (grass toward
  teal, water toward violet), where night is darker, greyer and bluer. A per-frame palette needs no
  HDMA in any case: each record already carries its whole CGRAM.
- **Chosen for now: `-skybands` (John, 2026-11-09: "let's just go with banded for now"):**
  - `-skybd`'s 4 bands: the backdrop is the old sky's colour each frame, less BG3's 4 shades by the
    light, with no dither and no HDMA. Gray's dark base stays in red's slot, so `-splitmtn`'s stone
    rock is kept.
  - The player needs nothing new: it is a plain families clip, and the backdrop's CGRAM word rides
    with the frame's CGRAM run.
  - Clip `r3d_sky_bands.hxv` (`-fam -fixedlight -skybands -splitmtn -nodusk`).
  - Only 2 bands showed by day. The 4 spanned the whole sky, zenith to horizon, and a level view sees
    its lower half.
- **The sky's bands on BG2: `-skytiles` (John, 2026-11-09: "use the extra background with a gradient
  colour not linked to colour 0"):** no HDMA.
  - **Layer:** BG2 under BG1 (whose index 0 is the sky), out of the colour math.
  - **Tiles and map:**
    - 15 solid tiles in BG2's palette 1 (colours 1-15, CGRAM 17-31).
    - The map's row R is band clamp(R - 7, 1, 15) in every column.
    - The player makes both once (`hx_fmv2.c`, header +223 with the moon's +219).
  - **Bands:**
    - Band k spans the level camera's rows 8(k-1) to 8k-1, 15 bands from 29 degrees up to the horizon.
    - A level view shows about 12 of them.
    - Each band's colour is the old sky's at its middle, worked back through the brightness, in the
      frame's CGRAM.
  - **Each frame:**
    - BG2VOFS puts the map on the elevations, from the pitch's mean offset over the upper rows.
    - It rides in the moon's 6 bytes: WH2 8, WH3 247, HOFS 0, VOFS.
    - The moon's window and flip path carry it; that path worked on the cart.
  - **Checks:**
    - `r3d_hxv` reads BG2 back through the map, tiles, VOFS and CGRAM on every row of every frame
      against the model (`fNNN.b2r`). `-break 4` (VOFS off by one) fails.
    - VLC plugin = model on all 600 frames (within 1/255).
    - `r3d_sky_bands.hxv` still packs byte-identically.
    - ROMs build.
    - Not yet run in the emulator or on the cart.
  - **For the core:** BG2 is the place labels' band and VRAM has no free 2 KB map. There the bands
    would need the map's spare rows 24-31 and a VOFS change mid-picture, or the labels moved. This is
    the 192hq player's layout only.
  - Clip `r3d_sky_tiles.hxv` (`-fam -fixedlight -skytiles -splitmtn -nodusk`); preview
    `r3d_sky_tiles_preview.mp4`.
- **Videos without the compressed day (2026-11-09).** The test flight packs a whole day into 30 s.
  `fly` now takes two environment variables:
  - `FLY_DAYS`: days over the flight, as a fraction (0: the time held).
  - `FLY_CAM=x,z,alt,yaw,pitch`: the camera held still (alt in cells over the ground; a negative pitch
    looks up), for a time-lapse.
  - `SKYDBG=1` prints the sun's and moon's screen places and headings each frame, to aim one.
  - `r3d_flythrough.mp4`: the flight at a held mid-afternoon (`FLY_DAYS=0`, `-time 100`).
  - `r3d_sun_moon_timelapse.mp4`: a still camera facing the sunset (`FLY_CAM=128,128,12,705,-43`,
    `-time 120`, `FLY_DAYS=0.273`, `-moon 90`, no sprites or clouds). The sun comes down and sets, the
    stars come out, and a waxing crescent about 2 hours behind follows it down. Both use
    `-fam -fixedlight -skytiles -splitmtn -nodusk`.
- **The sun's colour flickered through the fade** (John, 2026-11-09).
  - The sun is orange's light base less COLDATA (BG3's 0), then the brightness. COLDATA's wash came
    from the light's hue as ratios of `PAL1[4]`, the grass already rounded to 5 bits. As one channel
    ticked before another the ratios wobbled: blue went 3, 4, 3, 6, 5, 8, 5 over a sunset.
  - Now the tint and the brightness use set_palette's grass before the rounding. In the time-lapse,
    COLDATA turns back 3 times, down from 31.
  - The sun's colour over the time-lapse:
    - Before: 23 steps, 19 of them reversing.
    - Now: 19 steps, 3 reversing.
    - With `NOCOLDATA=1` (COLDATA held at 0, the brightest shade and the sun by the brightness alone,
      the tint in BG3's 1-3): 6 steps, none reversing.
  - The BG2 sky never used COLDATA: BG2 is out of the colour math, and its colours are its own
    palette, set each frame.
  - Videos: `r3d_sun_moon_timelapse.mp4` (the fix) and `r3d_sun_moon_timelapse_nocoldata.mp4`.
- **The bodies behind the sky: `-skyscreen N` (John, 2026-11-09: "I really want the sun and moon and
  stars to properly fade behind the gradient").** The sky is back in BG1, as a screen over what's
  behind.
  - **BG1's sky pixels:** each is the horizon colour or transparent. The horizon colour is the nearest
    of BG1's colours to the old horizon sky.
  - **Behind BG1:** the backdrop, a free colour each frame, set to the old zenith sky. In front of it,
    the sun, the moon and the stars (BG2's on the cart, out of the colour math).
  - **Pattern:** a row's share of horizon pixels is the old sky's place between the two there, in
    16ths. N = 1 is whole lines in a 16-line order; N = 2 is dashes 16 wide, scattered.
  - **The fade:** the bodies show only through the holes, so they fade as they sink into the denser
    sky low down. The stars thin out the same way.
  - **Gray's dark** stays in red's slot (`-skybg2`'s remap), so colour 0 is free.
  - **Weak spot, the dusk:** BG1's colour nearest the peach horizon is a beige, so the lines show
    against the red zenith. The sun's glow isn't drawn in this mode.
  - **For the cart:** the bodies would move to BG2 (the moon's path does the moon; the sun and the
    stars are not done yet).
  - Videos: `r3d_sky_screen_lines.mp4` and `r3d_sky_screen_dashes.mp4` (the time-lapse camera,
    `NOCOLDATA=1`).
  - John found both bad. A BG2 star field (stars in 8x8 cells, 4 base tiles with flips, band colours
    in palettes) was planned and not built.
- **`-sky3`, world2048's three bands:** the backdrop less one shade above, mixed, then 0. It didn't
  show its bands in the flight (stopped).
- **`-skydith`, `-split`'s sky made true (John, 2026-11-09: "like r3d_split.hxv since that works on our
  new palette, just make sure the gradient is more correct even with the dithering"):**
  - **Mechanism:** the backdrop less BG3's shades, dithered 4x4 in 16ths, as `-split` had it.
  - **Backdrop:** colour 0, free each frame. It is chosen within ±3 of the old horizon sky (through
    the brightness), to the one whose 4 shades best fit the old sky over lights 8-47.
  - **Each light's mix:** the old sky's colour there projected onto the nearest segment of the
    shades, never lighter above than below.
  - **Night:** the old sky's spread narrows, and so does the mix. `-split` stretched every time of day
    over all 4 shades and made night by graying the shades.
  - **Error:** the sky's 4x4 means against the old colours (`-skytiles`' exact bands) are within
    0.58 of 31 on average over the day. It was 1.0 with the backdrop at the horizon's colour, where
    the day's blue came out 2.5 short, because the shades take blue off too.
  - It is a plain families clip: no player change.
  - **The bodies in the sky's dither** (John, 2026-11-09: "bring the sun and moon onto the rendered
    layer"):
    - A sun, moon or star pixel keeps its colour on f/16 of the 4x4 pattern, and the rest are the
      sky's own pixels there.
    - f is 16 above light 20, falling to 6 at the horizon.
    - So they fade into the gradient as they sink and still show down to the hills. Above, they're
      unchanged.
  - Clip `r3d_sky_dith.hxv`; videos `r3d_sky_dith_flight.mp4` and `r3d_sky_dith_timelapse.mp4`.
- **The sky's horizon flush with the globe: `-skyhorizon` (John, 2026-11-09: "the horizon should stay
  flush with the current curvature of the globe, no matter the camera height or orientation"):**
  - **What changed:** the sky's light is by elevation above the visible sea horizon, not above eye
    level.
  - **The dip:** each frame, the horizon's dip from the camera's height over the sea is the least
    grazing angle, min over d of (h + drop(d)) / d. drop is the renderer's own `curve_drop`: the
    curve, and the fall past 192 cells.
  - **The mapping:** a row's elevation e reads as e + dip - 7.7 degrees, where 7.7 degrees is where
    the brightest light used to sit, 23 rows below the centre. At the old flight height the sky is as
    it was. Higher up, the horizon sinks, the brightest band stays on it, and more of the gradient
    opens above. Pitch is still by elevation.
  - **For the core:** the dip is a small table by height (the curve is fixed for a world), and the
    shift adds one to the elevation the sky already computes.
  - **Tests:** `FLY_CAM=x,z,alt,yaw,pitch,alt2,pitch2` swings the height and pitch to the second pair
    and back over the flight.
  - Videos:
    - `r3d_horizon_climb.mp4`: 8 to 110 cells and back, tilting 21 degrees down as it climbs.
    - `r3d_horizon_look.mp4`: 20 cells up, pitch from 14 degrees down to 60 degrees up and back.
    - Both before sunset (`-time 215`).
- **The gradient bent with the globe: `-skycurve` (John, 2026-11-09: "warp the dithered sky gradient
  around the curvature"):**
  - **The light:** taken from each pixel's own ray, not the centre column's. Elevation is
    atan2(up, |level part|), the level part including the ray's sideways component, then
    `-skyhorizon`'s shift.
  - **Why:** a line of one elevation (the sea horizon is one) is a curve on the screen once the camera
    tilts. It bends down at the sides looking down and up looking up, and the bands now bend the same
    way.
  - **Check:** at 110 cells and 21 degrees down, the horizon's line falls 22 rows from the centre to
    the screen's edge, and the rendered land's edge 25.
  - **For the core:** per row, the bend is close to a quadratic in x, so a sky pixel's light is the
    row's plus c(row) x², from a table of x². That is one multiply-add a pixel in the sky fill.
  - Videos `r3d_horizon_climb_curved.mp4` and `r3d_horizon_look_curved.mp4` (as above, with
    `-skycurve`).
- **The globe jumpy on a climb (John, 2026-11-09): the pitch's resolution.**
  - **Cause:** the camera's pitch is in 1024ths of a turn, 0.35 degrees, about a row at focal 170.
    A slow tilt moved the whole picture a row at a time while the height moved it smoothly, and the
    two took turns: the land's edge went 113, 114, 113, 114 (109 reversals in 400 frames).
  - **Fix:** the pitch has a fraction (`cam_pf`, 64ths of a step). The transform, the culling, the
    sky's projection and the sky's elevation take the sine and cosine between the table's entries
    (`sinq`). The edge now moves steadily, with 1 reversal.
  - **Unchanged elsewhere:** the fraction is 0 unless a flight sets it (`FLY_CAM`), so other pictures
    are byte-identical; the full-day flight's 600 records and palettes were checked.
  - **For the core:** the camera angles want finer units than 1024ths, the table read with one
    interpolation, as the sun's already is.
- **The yaw's step too (John, 2026-11-09: "fix the yaw stepping too"):**
  - **The fraction:** the yaw has one as well (`cam_yf`), used in the transform, the culling, the
    sky's projection (sun, moon, stars), the BG2 star field's scroll and the ship's place ahead.
  - **The flight's circle:** it had rounded its angle, so the position and the heading moved in 1 and
    2 unit steps (1,024 / 600 a frame). It now takes the exact angle, with the heading's fraction.
  - **`FLY_CAM`:** takes an 8th value, a second yaw, for a pan. `FLY_NOFRAC=1` rounds the angles
    again, as a check.
  - **Pan check:** a 60-unit pan over 300 frames, rounded, held and then jumped 2 px every 3-5 frames.
    With the fraction, no frame jumps.
  - **Not byte-identical:** the ordinary flight's records change, its camera now moving evenly.
  - Videos `r3d_pan_smooth.mp4`, and `r3d_sky_dith_flight.mp4` / `r3d_sky_dith.hxv` re-made (now also
    with `-skyhorizon -skycurve`).
- **The mountains as `-split` had them: `-splitmtn` (John, 2026-11-09: "the mountains look worse …
  r3d_split.hxv had fixed that"):**
  - The cause: under `-fam`, rock was gray 1-5 and snow gray 3-7. They shared one gray ramp, so the
    rock ran into the snow and the mountains read as one pale mass.
  - `-split` had kept them apart: rock was a warm stone (21,17,12) and the snow white.
  - Now rock takes shades 0-3 of the gray's dark slot, which `-skybg2` makes `-split`'s stone, and
    snow is shades 5-7 (white).
  - Tried first: rock in orange's browns, which came out too rusty.
- **The sky's band darker than the one above it (fixed 2026-11-09):** a sky pixel counted as lifted
  by the glow when its level times 16 was more than its light. A level rounded or dithered up made
  the top half of every step a level brighter, so each band was lighter than the one below it toward
  the horizon. Now only a level past the light's own ceiling counts. This changes every `-fam` clip's
  sky (only there).
- **Tried, not taken (yet):** `-fam -flatground` gives the flat land one exact shade a material
  (`FAM_FLAT`; models' shadows still scale it), and `-dry T` turns a world-fixed noise's share of
  the grass into dry grass (material 13, yellow 4) for variety (clips `r3d_fam_flat.hxv`,
  `r3d_fam_flatdry.hxv`). John preferred the lit terrain.
  Later the same day, with the mountains' shading whole again, flat is the emulator demo's default.
- **Gray mountains: `-graymtn` (John, 2026-11-09: "some gray mountains"):**
  - A slow world noise (256 cells) picks some ranges; their rock cells become material 14, on the
    land only. A mesh's 14 is still dirt, and in the sky 14 is still the stars' colour (the palette
    step tells them apart by the sky-body flag).
  - Gray rock takes BG1 index 12, violet's dark base. Nothing draws violet with `-skydith` (only
    the old sky pairs did; they now skip it), so it becomes a gray stone (20,19,19) with four
    shades like the tan stone.
  - On the core: the material table needs a land/sky split for 14, or a material of its own.
- **Taller mountains: `-tall` (John: "taller mountains"):**
  - The height unit goes from 24 to 40 (1/256 cells). Heights above the sea are remapped:
    g(u) = u x 24/40 + a u^2, with g(185) = 185.
  - The lowlands stand where they were. The snow line rises about 1.45x and the peaks 1.67x
    (17 cells over the sea become 29).
  - The materials are decided on the old heights, so it is the same world stretched upward.
  - The forests' canopies and the clouds stay at the same heights in cells. The airship's heights
    are in units, so it flies proportionally higher.
  - On the core: the height unit becomes a world constant (it was the spec's fixed 24).
- **The grass's light baked: `-grassbake` (John, 2026-11-09: "brown pops in and out as I walk past grass.
  It might be LOD changing too close to the character"):**
  - The cause: past ring 0 a triangle takes one material pair, its level's. The grass speckled light,
    mid and dark (shades 6, 4, 3; green's 3 reads olive brown) cell by cell, so a triangle flipped
    whole as the rings moved. The rings are centred on the camera, 14 cells behind the hero, so ring
    0's 20-cell edge passes about 14 cells to each side of the hero.
  - Now the grass is one pair everywhere and at every level: light grass (4) and grass (5).
  - Its variety is the material blend's per-vertex share of 5, baked from three things: the slope
    under the bake's fixed sun, a 16-cell noise (meadows), and +3/16 above height 95 (where dark
    grass was). A coarse vertex takes its block's mean share, and the morph slides the shares
    between levels.
  - Measured on a 60-frame walk at the game's camera (`FLY_WALK=180,20,384,9,70`, a straight walk
    at 0.47 cells a frame): the 8 x 8 blocks that change by more than 12 between frames fell from
    14% to 8%. What's left is hard edges (shores, treelines) moving.
  - Video `r3d_grassbake_walk.mp4` (left as before, right baked).
  - On the core: nothing new; it is the material blend.
- **The rings on the hero, and a forest's edge (John, 2026-11-09):**
  - A one-cell sand dip popped in beside the hero: the rings were on the camera, and with the walking
    camera 18 cells back ring 0's 20-cell edge ran 2 cells in front of the hero. The terrain's rings and
    the forest's detail are now centred on what the camera follows (`ring_on`, set by `emu/r3d.c`).
  - Grass popped at a forest's edge: a triangle touching forest ground took the pair (forest, light grass),
    so it showed plain light grass, lighter than the baked blend around it, and which triangles touch the
    forest changes with the level. Now in rings 0 and 1 (to 56 cells) a forest's floor is grass too (share
    12/16, darker), so the pines stand on grass and the edge triangles blend as the rest. Past 56 cells it
    is the forest's teal as before. A grass vertex's first material is the nearer of 4 and 5 to its share.
  - Measured with the camera still and only the rings moving (`FLY_HERO=16,0.47`, a test option: then
    any change is the LOD's): the changes at the forest's foot fell from 692 to 575 pixels over 15 steps;
    what's left is the pines' trunks easing with distance (`PINE_TRUNK_R`), which is smooth.
- **A forest's edge keeps its trunks (John, 2026-11-09: "the trees rise up slightly when getting closer ...
  the perimeter of trees in a swath having their trunks visible farther out"):**
  - The rise was the trunk level of detail: within 28 cells a pine stands on its trunk; past 36 it has
    none and is sunk, so it rose about a cell as you came near.
  - Pines within 3 cells of the forest's edge (`fdist`, `PINE_EDGE_W`) now keep their trunks to 80 cells
    (`PINE_EDGE_R`): the trees a forest shows from outside. Inside, the crowns hide them past 32 as before.
    Costs 10% more triangles with a forest's edge 40-60 cells off.
  - Tried: no trunks on the inner pines at all. 12% fewer triangles beside a forest, none further out
    (the inner ones had none past 36 anyway), so not kept.
  - The change is spread over 16 cells (`PINE_TRUNK_BAND`, was 8).
  - A far trunk's foot reaches as far down as the crown would have sunk, so it stands on the coarse
    rings' lower ground instead of over a gap.
- **Soft material borders: `-mbsoft W` (John, 2026-11-09: "popping around the coast to grass ... a sawtooth
  border"):**
  - At the finest level each vertex was all one material: a hard edge, the blend's ramp a cell wide, a
    sawtooth on a diagonal coast. Each coarser level counted its own block, so its border was softer and
    elsewhere, and it jumped as the ground changed level.
  - Now every vertex's pair and share come from at least a W x W window centred on it, at every level. With
    W 4 a border is the same dithered gradient, about 4 cells wide, up to ring 2. It applies to every
    border (coast, forest, rock, the snow line). With `-grassbake` the grass counts as one material there.
  - At a lake's shore, camera still, rings moving: changed pixels 1,569 -> 1,434, and the sand/grass border
    no longer among them. The emulator bakes with `-mbsoft 4`.
- **Triangles that agree at a corner: `-mbfam` (John, 2026-11-10: "two triangles in a quad area are not textured
  the same in places ... a sawtooth pattern of beach and grass"):**
  - A triangle carries two materials (its pair) and each corner's share of the second. A corner whose own
    mix holds a material outside the pair shows it as the first, so where three meet, each triangle drops a
    different one and a vertex can be sand in one triangle and grass in the next.
  - Measured over the whole map at level 0 (with `-mbsoft 4`): 5% of the vertices had triangles that disagree.
    Most were at grass/grass-shade/sand corners: `-grassbake` made the grass two materials (4, 5), so every
    grass border had three.
  - In `mb_pair`: a triangle with grass and something else takes the grass as one material, in the shade
    most of its corners' grass is. In `mb_share`, a corner's share of it is all its grass. What's left
    between two triangles is a grass shade, not grass against sand.
  - In `mix_maps`: a vertex above the sea counts water in its window as sand (it is drawn only as ground,
    where water shows as sand anyway). One below counts land as shallow water. A coast corner then carries
    two materials, not three.
  - Vertices whose triangles show different materials at level 0, ignoring the grass shade: 120,600 ->
    42,700; level 1: 57,000 -> 24,600. What's left is mostly forest/grass/rock and snow corners on the
    mountains.
  - The same in `mb_pair` for the water and the sand (1, 2, 3), with land in the triangle: one material,
    sand. The ground draws all three as sand and the sea all as shallow water, but the pair told them apart.
    Below a steep shore one triangle of a quad took (rock, water), the next (rock, sand), and a rock corner's
    sand share showed in one and not the other: teeth of sand up the volcano's foot (John, 2026-11-10,
    coast1.png, "I moved and still see it"). After: an even dithered band. The solid sand at the waterline is
    a little narrower: the old pairs turned those corners' grass share into sand.
  - Hardware: the merges are compares in the triangle's pair and share set-up. No new vertex data.
  - The emulator bakes with `-mbfam`.

**Cliff lines (the mesh, -tin; John, 2026-11-11: "Let's talk about being able to add cliffs", "Straight down is
fine, do the cliff lines first", "I think overhangs would be useful, but both should be optional"):**
- A cliff is a polyline (cells) the heights don't blend across. The cells stay the ground's truth; a point within
  2 cells of the line takes its height from its own side's cells (a cell on the line is its left side's).
- The mesh puts pairs of points 0.1 cells either side of the line, 0.5 apart along it, at every level (the same
  places: the slide's end of one is its own height, no crack); where it crosses a tile's edge, a pair on the
  edge (the edge's own). No other point within 0.75. The thin strip between is the face: its triangles gray
  rock (`-cliffmat M`), lit by their slope; back-facing from the top side. (Pairs 0.02 apart failed: the
  Delaunay bridged the strip, a low point's circle through two bottom ones holding the top one, grass teeth up
  the face.)
- Measured with a test cliff (-cliff "0 165 22 185 26 205 24 225 30" -cliffraise 40 12): no holes still, near or
  far; walking in from 160 cells through every level, the same 2 one-pixel holes the walk has without it.
- The edits file: `c <overhang> x z x z ...` (the overhang 0, straight down; kept for the overhangs, to come as a
  lip strip from the top edge: the height map can't hold two surfaces at one place).
- The editor: Tab to CLIFF mode; click points on the ground (where the mouse is in its triangle), Enter ends it,
  Backspace a point back, Esc drops it, Del removes the cliff by the mouse. The left side (from the first point)
  is the top: a sculpt stroke begun by a cliff keeps to its own side, so raising it makes the step. The lines
  drawn over the view (cyan; the one being drawn yellow).
- Overhangs (John, 2026-11-11: "do the overhangs"): a cliff of overhang d (cells, the `c` line's first number)
  has a lip along its top edge, its own strip (the height map holds one surface at a place): its top the top's
  ground carried out d past the line at the top's height (its inner edge the top's edge row: no seam; the top's
  material), its front a half-cell drop (rock), its underside back up into the face (rock, dark), its inner edge
  behind the face (at the foot's side a hairline opened, seen edge on). Tapering over 1.5 d at the ends (2 at
  least; smooth). Its triangles both ways round. A 65-cell cliff with 4: no new holes walking in, culling check
  passes. The editor: [ ] in cliff mode, the cliff by the mouse's overhang (0 to 6, half cells), and the next
  one's.
- Each cliff its own material and a slope (John, 2026-11-11: "Could I get the cliff to be made using different
  materials? And also, a gentle and rolling slope up it if I wanted?"): `c <overhang> m<material> s<slope> x z
  ...` (both optional: the day's first lines still load). Slope W cells: across W centred on the line the height
  goes from the foot's to the top's as an S (smootherstep: eased at the foot, rolled over at the top; the top's
  and foot's heights from their own sides' cells at the slope's edges), all of it the cliff's material; the
  mesh's rows across it 0.5 x 2^L cells apart, along it too (0.5 at every level, as a straight one's pair, made
  a far slope's many tiny triangles, dropped by the set-up: one-pixel holes in 12 frames of a walk with 6 cells'
  slope; now 2, on the volcano's skyline, not at the cliff). An overhang only on a straight one. The editor, in
  cliff mode: 1-9, 0 the material, - = the slope (half cells, 0 to 12), [ ] the overhang, the cliff by the
  mouse's (and the next one's).
- The lift (the editor's sculpt tool 5; John, 2026-11-11: "a slope ... going up to the top of the cliff from the
  grass side ... like in a city build game where lifting also isometrically ramps the non cliff side up"): a
  stroke raises what the brush covers to one level (the ground where it began + 16 height units x the strength),
  and round all it has lifted the ground ramps down at 45 degrees (a cell up a cell across) to meet the ground,
  only ever up. Never across a cliff: each cliff's side for the stroke is its first point's by it (a stroke along
  a line has points either side of it: per point, both sides were lifted), so there the step is a face, and past
  a cliff's end the ramp goes round it, a way up from the low side. (The cliff's own slope, s above, is a
  different thing: a rolled bank across the line.)
- Not yet: the grid's rings (the emulator) blend across cliffs, so only the mesh shows them; the hero's walking
  doesn't stop at them; under a lip, the ground's shadow; a lift down (a pit).

**What the mesh's triangles are for: the polygon reduction a packer could do (John, 2026-11-11: "will the final
level packer allow for poly reduction? Things like that volcano could probably take strain off the geometry
engine", then "measure the dither option on the volcano first"):**
- The mesh is already reduced (a point only where the surface misses by more than the level's error). The
  volcano's 25 tiles: 1.7 x the world's mean tile at levels 0 and 1, 1.6 and 1.4 at 2 and 3.
- What makes them, measured by taking each part away (triangles, the volcano's 25 tiles / the whole world):

  | Taken away | Volcano L0 | Volcano L1 | World L0 | World L1 |
  |---|---|---|---|---|
  | The lava's two one class, dithered (`-lavadither`) | -6% | -8% | 0 | 0 |
  | The lava and the rock one class | -12% | -16% | 0 | 0 |
  | Every material border (the shape alone) | -33% | -46% | -25% | -37% |
  | The grass, sand and forest floor one class | | | -13% | -23% (L2 -28%, L3 -24%) |

- So the volcano's own strain is mostly its shape (alone 1.1 x a mean tile), and the lava dither isn't worth it:
  6-8% on the volcano, its hot core and crust a mottle (`-lavadither`, kept, off). The borders are a quarter to
  a third of the world's near triangles; the low ground's (already blended by dither bands on the screen) are
  half of those: merged for the mesh, frames 13.72 -> 13.41 ms walking, 15.17 -> 14.62 at the coast, the walk
  the same to the eye, but the beach's solid sand band narrower, more of it dither (tone error 2.37 there).
- For the packer: the low ground's merge with the beach kept (sand against the sea, its solid band), per-area
  error budgets (bare rock looser), an offline edge-collapse simplifier, a triangle budget a tile.
- `-tinlowmerge` (John, 2026-11-11: "add the low ground merge option"): the borders between the grass (its shades),
  the sand and the forest floor make no edges, but sand within 2 cells of the water stays its own (the sea's
  edge and the beach's solid band keep their lines); only the edges: a triangle's material is its true classes'
  vote, so the forest keeps its own dither and the grass its baked shade, the blend's bands softening where they
  meet. The world's triangles 8% fewer at level 0, 12% at 1, 19% at 2 and 3; frames walking 13.72 -> 13.30 ms,
  the coast 15.17 -> 14.76, flying low 16.63 -> 16.03; the tone error against it off 0.17 / 0.58 / 0.31 (the
  merge without the beach kept: 2.37 at the coast). No holes; the shore's still-camera walk 3 -> 9 changed pixels
  in 64 frames; the culling check passes. Off by default.

**Falls, foam, curtains and the flow (John, 2026-11-11: "I would like to explore lavafalls and waterfalls over cliffs,
overhangs, and steep slopes", "do all four. Also, would we be able to get some sort of dynamic flow for the lava and
water?"):**
- The flow: a flowing triangle's two materials dithered by streaks (FLOWPAT: 8 x 8, a short run a column, its
  phase its own, irregular: a steady step made a slant) laid along its flow on the screen (one of 8 ways) and
  stepped along it every frame (anim_t; fsp quarter pixels a frame). A fall's and a curtain's down the screen
  (fast), its foam's (slow); a river's (inland water) and a lava flow's down their slope on the screen, faster the
  steeper (flow_surface); a lake's and the sea's not at all (too flat). Both terrains (the grid's rivers and lava
  too). The core: a flag, the way and the speed a triangle; the pattern's lookup turned (adders) and offset by the
  frame's count: no more pixels, no more triangles.
- The falls: a straight cliff's face triangles under a stream (inland water, or lava, the top side's cell just
  past the edge: tin_fall_at) take the fall's material (white water: shallow water, white streaks; lava: the
  glow, crust streaks), as wide as the stream; the rest of the face its own. Foam: the pool's triangles at a
  fall's foot (2 cells, the foot's side) sparse white, slow (lava: its spatter).
- The curtains: an overhang's stream leaves its lip's edge: the lip's top carries it (streaked toward the edge),
  and a see-through sheet (11/16, as the clouds') hangs from the lip's edge to the ground under it, streaked down.
- Measured, three falls (white water, lava, a curtain) over a 60-cell test cliff: no holes in 60 frames each;
  the culling check passes. Clip: falls.mp4 (model renders).
- The editor: Y, the flows run (the picture made again every tick).
- More random, and the shadow shades (John: "Could I get the flow to be more random and maybe use some shadow
  palette colors to help give a varying pattern?"): each column across the flow its own streak, its phase, run
  (3/4 to 1 5/8 of the blend's share, out of 16) and speed (3/4 to 1 5/16) from a hash of the column, so they slip
  past each other; and a second field, coarser and slower (2-pixel columns, 4-pixel steps), moves a flowing pixel's
  shade -1 to +1 (half steps dithered): the water through the blues next to its own, the lava through darker
  oranges and reds, the falls' white through the grays (fb_fsh, at the colours). The core: a 16-entry hash, a few
  adders a pixel. Clip: falls3.mp4.
- A fall's sides frayed, not a line (John: "Could I get something done about the edge of a water or lavafall
  changing its texture so harshly?"): a face point's cover (of 5 places a cell either way along the line, the part
  with the stream above: tin_fall_cov); a face triangle wholly covered the fall, one partly covered its edge (fl 4):
  the rock and the stream blended by the corners' cover, by the flow's streaks (the threshold now graded: a run's
  place along its column, so a share across a triangle thins them smoothly), the rock first (its light; the stream
  unlit). The fray inside the stream's width, not past it (John: "The blending is wider than the river or waterfall
  source"): a face point with no stream right above it is rock, its cover 0. Clip: falls4.mp4.
- Still pools, and rivers that follow their course (John, 2026-11-11: "I would not want dynamic water in standing
  pools, but rivers and winding water sources should follow a path. Same with lava"): a triangle's own slope gave
  each its own way: a pool a patchwork of streaks, a river turning about on rolling ground (its way 135, 225, 45
  degrees along one course). Now a flow a liquid cell (flowmap, a byte: the way in 16ths of a turn, the speed, 0
  still), made a connected body at a time (flow_bake; a cliff's line parts two bodies: the stream above a fall, the
  water under it): the body's mouth is where it comes to a cliff's top edge, else its lowest cells; every cell's
  distance to the mouth through the liquid; then a cell is a cascade (its plane steeper than 0.35: straight
  downhill), a channel (the liquid within 5 cells long one way, 1.7 x the other, not filling the window: toward
  the less distance, so along its course to its mouth), or a pool (still, however uneven its bed). A triangle takes
  its middle's cell's, turned onto the screen. Both terrains. Measured on a test river with a descending bed: one
  way all along it (248 to 315 degrees with its bends), the stream above the fall to the edge, both pools 0. The
  editor makes the bodies an edit touches again. Clip: rivers.mp4. (A one-pixel hole in that clip is the test's
  own 10-unit step in the ground at the pool's rim: slivers under a pixel, dropped; there without any flow.)
- The look, at the game's pixels (2026-11-11; John: "sure" to the list). A triangle's flow has a kind: 1 water
  (streaks), 2 a waterfall, 3 lava (plates).
  - The column hash a proper integer mix (it was a multiply: even steps column to column, the streaks leaned); the
    shade's move held 2 pixels across, 32 along: ribbons, not confetti.
  - A waterfall: its white's share a plane down the face, FALL_TOP 3/16 at the lip to FALL_FOOT 10/16 at the foot
    (bluer above, whiter below); the plane's first 6% all white: the lip's crest.
  - Its foot: an apron, a corner's share = the stream's cover above it x (1 - distance / FOAM_R 2.6 cells); three
    mesh points out from each foot point so it is round whatever the pool's mesh (it was any whole triangle near:
    two spikes). Water under water: foam. Lava under lava: more glow. Lava into water: a rim of crust, still.
  - Mist (cliff_mist): a see-through white sheet along a waterfall's foot, 1.3 high, thinning to nothing at its
    top, its dither stepping every 2 frames; lava into water: steam, 3 high, slower. 4 triangles a cell of the
    fall's width.
  - Lava (lava_plate): slabs about 4 across with wobbling sides, 6 to 13 long by column, cracks between always the
    glow; a slab is glow where the blend's share beats its hash, else crust: a flow's crust dark slabs with glowing
    cracks, its core glow with a few slabs. A lavafall: 13/16 glow at the lip, 8/16 at the foot.
  - Lava has no apron, rim, mist or steam (John, 2026-11-11: "The lava has foam and mist and it doesn't look
    right. The lava should just flow without splatter"): those are a waterfall's only; the lava-under-lava glow,
    the crust rim and the steam above are off (their code stays for the water's case).
  - No holes in 60 frames of six test views; the culling test passes. Clip: look.mp4.
- The cliff tool's usability pass (the editor, 2026-11-11; John: "yes, do 1, 2, 3 and 4 first" of the analysis):
  - A cliff in one gesture: the next cliff's height ( , . in 4s, -80 to 120 units); Enter makes the line and raises
    its top side by it, fading to none over the ramp's width behind ( ; ' , 16 cells); under 0 its foot's side
    goes down. With a cliff by the mouse , . move that cliff's top side.
  - Edited after: drag a point (the step goes with the line: a cell the line passed over takes the height of the
    nearest cell that kept its side, cliff_reside), I a point in at the mouse, X the point out, P the cliff
    flipped (its top the other side; F is the camera's).
  - Undo: the cliffs' list as it was before every change (drawn, deleted, a point moved, added or removed, flipped,
    its overhang, slope, material, height; a ravine's two walls with its trench), a record in the undo's stream
    with the heights the change moved; Ctrl+Z, or U in cliff mode.
  - The top side shown: ticks on the line's left every 2 cells, on the line being drawn too, and a pale line from
    the last point to the mouse; the points of the cliff by the mouse marked (to drag).
  - A cliff's change makes the flows there again (a cliff parts a stream's bodies).
  Driven in the editor by the test harness: made raised 20, a point dragged, one added, one removed, raised 8,
  flipped, then undone step by step back to the bare ground ("nothing to undo"). Not driven: Ctrl+Z itself (the
  harness can't hold Ctrl; U is the same call), the foot's side down, a ravine's undo.
- Closed cliffs and the face's look (2026-11-11; John: "do 5 and 7"):
  - A loop: a cliff whose last point is its first (cl_closed; the edits' line as before, the point twice). No
    "past its ends" for it, no taper of its lip, its last joint as any other. cliff_near at a corner (two segments
    as near): the one the point is more squarely off decides its side (it was the first found: wrong in a
    corner's outer wedge).
  - The editor: a click on the line's first point (3 points or more; the line to the mouse snaps to it) ends it
    as a loop. With a height it is a mesa (over 0) or a pit (under), whichever way round it was drawn (turned
    round if need be); its inside moves level, all of it, not a ramp. A loop's first point drags its last; its
    first point can't be taken out. Driven by the harness: a 5-point mesa raised 20, a pit lowered 16 (it floods:
    under the sea's level), a pit's corner dragged (its step with it), undone to the bare ground.
  - The face (it was one flat colour): a face triangle of a straight cliff (tintri fl 6) carries its corners'
    heights as the blend's plane (64ths of a unit), its top's and foot's heights with it. A pixel within 1.5 units
    of the top takes the top's ground (the class a cell in from the edge): the grass folds over the edge. Below,
    the rock's shade moves by level: strata, 4-unit bands (FACE_STRATA: two dark, two pale in 64 units), level
    lines whatever the cliff's height; a shade darker in the 2 units over its foot, half a shade to 4. Nothing by
    the screen's x: no shimmer as the camera turns. No more triangles. Still: a rolled slope's bank, a lip's
    front and underside are as they were.
  - No holes in the six fall views or three loop views; the culling test passes on the loops' edits.
- Falls off overhangs, the lip's look (2026-11-11; John: "Could we do overhangs now? I would also like for water
  and lava to fall off of overhangs"). With -fallvol a fall off an overhanging cliff is the sheet too (it was a
  flat see-through curtain, kept without -fallvol): it leaves the lip's edge (lip_reach out from the line: the
  overhang, tapered at an open line's ends), falls free to the ground under it, and has a back (the face is not
  behind it): the same rows 0.4 of its thickness behind the edge, darker: a lens across. Water thrown and
  necking, lava a thick column, as off a straight cliff. Its foam's apron is a ring round where it lands (the
  overhang + 0.6 out from the line, 1.9 cells; mesh points there), its mist in front of the sheet's foot.
  The lip's front has the face's look (the top's ground over its edge, the rock under). A face whose top's
  ground is its own rock has its strata too (the height's plane was made only for two materials).
  No holes in five of six views of a 3-cell overhang, 12 frames; the sixth has one pixel a frame on the far
  skyline at the cliff's tapered end: there before this change (the committed build, with and without -fallvol),
  not there with no overhang: the lip's taper, to look at. The culling test passes. Clip: overhang.mp4.
- A contoured top, tested (2026-11-11; John: "are the terrains at the top of cliffs and overhangs capable of
  having concave or convex tops? ... can water flow around a contoured top"): an 8-cornered looped mesa, a
  2.5-cell overhang all round, its top 26 units up with a 10-unit dome; a river in a 2-to-4-unit channel from a
  spring behind the dome, round its west side, out to the rim; a pool under it. The flow along the channel's
  middle, spring to rim: 180, 202, 225, 247, 270, 292, 315, 337 degrees in order (one way round the dome); the
  spring's own pond flows (it is the channel's head, not a pool: it is as narrow); the pool under the fall is
  still. The fall leaves the lip in the channel's notch. The lip is whole round the loop's 45-degree corners. No
  holes in 60 frames of four views; the culling test passes. Not made by the tools yet: this scene is a script's
  edits (mk_mesa.py in the test folder), not drawn in the editor. Clip: mesa.mp4.
- Roofs: land bridges and tunnels (a prototype in the model and the editor; John, 2026-11-11: "land bridges that
  you can walk over and under, as well as tunnels. The camera would need to be more intuitive for both").
  One object for both. The height map holds one surface at a place; a roof is a second one over a passage the
  ground already has (a ravine, a cut through a hill, a valley). The mesh isn't cut.
  - Its line runs along the passage (the way under it), with a half width to the passage's banks. Its top is the
    banks' ground carried straight across (each bank's height at its edge; `k`: a crown at the middle), so it
    follows a hill's profile. Its underside is a round arch over the floor: its crown the top less a thickness
    (`t`, a bridge) or the floor plus a clearance (`h`, a tunnel), down toward the banks by 0.55 of the way to the
    floor (a half circle of its width at most). Its two ends are closed with the cliffs' face look. A bridge's
    ends are waisted. Edits line: `r <half width> [m<material>] [t<thickness> | h<clearance>] [k<crown>] x z x z ...`.
  - A short roof over a ravine is a land bridge; a long one over a cut is a tunnel. A tunnel through a hill is
    made as a ravine through it (the editor's trench: a ravine, cliff-walled), then roofed.
  - Drawn as the lips are (roofs_draw, tin.c): a station a cell along the line, 6 pieces across the underside
    and the ends, the top one piece (two where its banks' grounds differ). The top's grass takes the banks' baked
    shade (it matched nothing as a flat material).
  - The shade under it: the mesh's triangles under a roof (the floor, the walls) are baked darker (x 0.38; half
    that in the first cell from an end). The mesh gets points under a roof (5 across at each station) so the
    bands' edges are straight: by a triangle's middle alone the two halves of a band differed, a sawtooth.
  - The walk over two surfaces: where a roof is over the ground, what walks is on the one nearer its own height
    (roof_at). No stored layer: coming along the top it stays on the top; coming along the floor it stays under.
  - The camera (roof_boom; the test's walk, FLY_PATH): a roof 8 cells long or more is a tunnel to it; a shorter
    one (a bridge) it ignores (the hero's silhouette covers that). The camera is on a boom from the hero. The
    open pose (18 cells, 36 degrees) is used when its whole boom is clear of tunnel roofs and no mouth is within
    5 cells ahead; else the tunnel's (5.5 cells, 12 degrees: low behind). The pose eases (0.14 a frame); the
    boom is never longer than is clear. So: it comes down behind the hero before the mouth, follows through, waits
    at the far mouth until it is over the roof, then draws back up. The boom checks roofs only: a bent tunnel's
    walls aren't seen yet.
  - The editor (cliff mode): draw the way under it and press B, or two points bank to bank across the gap and B
    (a bridge there, 3 cells of the passage). The half width is found from the banks (the line's middle out to
    where the ground has risen 6 units: a ravine's cliffs exactly), the line centred between them. On a roof (the
    mouse on its top): `[ ]` its half width, `, .` its thickness or clearance, `- =` its length (a straight one),
    B thickness <-> clearance, Del removes it. Outlines orange (the one under the mouse yellow). Saved as `r`
    lines. Not in the undo.
  - The test (mk_roof.py: two box mesas 26 units up, a 4-cell canyon between; a tunnel roof over its front 14
    cells, clearance 18; a bridge 3 cells long, 5 thick, behind): three walks, 110 to 150 frames each: through
    the tunnel and under the bridge both ways, and over the bridge and the tunnel's roof on top. The hero took the
    right surface every frame. The hole check counts the sky seen through an arch (its signature: sky with ground
    over it): 99 and 128 in the two tunnel walks, all at the arches; on top, 3 single pixels that are there
    without the roofs too (the box mesas' square corners).
  - Cost, the tunnel and the bridge in view: +0.75 to +0.9 ms a frame (12.4 against 11.5 ms; 13.2 against
    12.4), the roofs' own triangles and the shade's mesh points.
  - Not done: the game. The emulator draws no cliffs or roofs yet, and the world engine's ground is one surface:
    the two-surface rule and the camera's rule are the model's test only. A tunnel's walls and the camera (a bent
    one). A sprite's shadow on a roof (it falls on the ground under it). Light at a tunnel's far end is the
    ground's own, not a glow. Saving roofs from the editor's window (Ctrl+S) wasn't exercised (the line's format
    is the loader's). Clips: rwu.mp4, rws.mp4, rwo.mp4 in the test folder.
- Roofs, the game side (John, 2026-11-11: "do the game side"): the world engine (w3d.c) and the emulator.
  - The emulator's world is the triangle mesh now (`-tin -tinlowmerge -fallvol` in emu/r3d.c's bake): cliffs,
    falls and roofs are drawn there. The bake is ~8.5 s (was ~3); the demo ran at 1.00x real time, 7.5 to 10 ms
    a frame on the PC.
  - The ground under what sits or walks (w_ground): by a cliff its own side's height (a step at the line, as
    drawn; it was the height map's blend); under or on a roof, the roof's top or the ground, the one nearer the
    height it has. A slot's reference is its last pose; dropped when the game moves it 2 cells at once.
  - A walker's rules: the step up as before, on that ground. New: no step down of more than 6 units (or its
    clearance) at once: a cliff's top, a deck's side. The pass grid's 2-cell blocks are no footing where a cliff
    runs through them (the height map blends across it: a 4-cell ravine had 2 cells of floor); a point by a cliff
    on dry ground at the walker's own level is footing now, and so is a roof's top and its banks within 2 cells
    at the top's level (the way onto a bridge).
  - The camera (w_cam_roof, after the core's floor rule; follow and orbit modes): as the model's walk had it, on
    the game's own pose. The game's pose stands while the line from the sprite to the camera is clear of tunnel
    rock, the sprite isn't under a tunnel's roof and no mouth is 6 cells ahead of it; else 7 cells behind it, 12
    degrees up. Eased; the line never longer than is clear. A bridge is gone by.
  - The results' ground word is what the slot stands on (a roof's top on one).
  - Tested in the model (`roofgame dir "x,z x,z ..." expect`: the engine's hero, 2x as r3d_game's, the pad's Y
    held, the orbit camera 18 back, 11 up, pitch 59, the 16-cell floor): through the tunnel both ways (reached;
    72 and 73 pictures under a roof; the camera down for 147 and 125), over the bridge and the tunnel's roof
    (reached; 34 pictures on a roof), off the bridge's side (stopped on the deck), into a cliff's foot (stopped),
    off a cliff's top (stopped): 6 of 6. The scene: mk_roofg.py (the mesas 36 units up, the tunnel's clearance
    28: the 2x hero is 2.8 cells tall).
  - Not done: seen in the emulator with a roof (tools/r3d_edits.txt, the game's world file, isn't in the repo:
    the emulator's world has no cliffs or roofs until the editor saves one there; the demo ran, on the mesh).
    Flyers ignore roofs. A walker's head isn't tested against a roof's underside. The hero under a bridge isn't
    shown through it in the emulator (its sprites are BG1's: no silhouette). The cart: none of this is RTL.
- The volcano on the mesh in the emulator (John, 2026-11-11: "The volcano made before changes is nerfed"; "The
  lava in the emulator flows in non downward directions and changes direction with either LOD or going higher in
  the airship"). The emulator had drawn the grid until the game side of the roofs; the mesh's lava was hard-edged,
  two flat tones.
  - The emulator bakes with `-lavadither` (the crust and the glow by the corners' hot shares) and `-lavafringe`
    (new: the ground by the lava scorched: the lava's part of the 5 x 5 cells round a cell; a ground triangle with
    a corner in it is the crust dithered over its own material, thinning out over ~2 cells; the mesh gets points
    in the band; a triangle longer than 3 cells takes less of it: it carried it out as a streak).
  - A flowing lava triangle keeps its corners' hot shares under -lavadither (it took the flow's flat 4/16: the core
    was lost under the plates).
  - The bake: lava on ground sloping 0.05 or more runs down it, by the ground's own slope (a plane through all
    49 cells round it). Before, the volcano's 358 lava cells on a slope: 178 still (the flow's wide foot is a pool
    by its shape), 146 down the slope, 4 across, 1 against. Now 329 of 329 down it (FLOWDBG prints this).
  - The draw: a triangle's flow was its middle's one cell's, turned onto the screen and snapped to one of 8: two
    triangles side by side, or the same ground at another level, took different cells' ways, and still and
    flowing triangles lay mixed. Now it is its 4 x 4-cell patch's (the flowing cells' ways summed), turned onto
    the screen at the patch's middle: every triangle of a patch has one way at any level. It still turns with the
    view (it is a screen direction, one of 8): a patch's changes when its true direction on the screen crosses a
    22.5-degree line. The core: a way a patch, baked.
  - "It's still flowing wrong, some of it flows upwards" (John, the same day). Two causes.
    The way was turned onto the screen as a level step. Ground above the camera's eye (the cone's upper slopes
    from its foot) then runs up the screen: a level step toward the camera rises there; and it turned over as
    the airship climbed past it. Now the step's two ends are at the ground's own heights. Lava triangles from a
    camera 3 cells up at the foot: 333 up the screen, 72 down before; 3 up, 420 down after.
    And the ground's own slope is not the lava's course: at the flow's foot the ground dips back toward the cone,
    and the lava there ran back up its course. Lava now runs away from its source (the body's highest cells), by
    each cell's distance from it through the lava; its speed by the slope, 3 at least. A cell whose course
    climbs steep ground (a crater's rim) is still, and a triangle whose way climbs 4 units in 2 cells.
    A patch whose cells' ways cancel (over a crest) takes its middle's own cell's.
    The old volcano was not flattened and carved again: the cause was the draw's and the bake's rule, which a new
    one would have had too.
  - Not seen in the emulator by me (it builds; the model's pictures with the emulator's options: volc.png,
    volcano.mp4 in the test folder).
- The mesh's reach, and its light in the emulator (John, 2026-11-11: "The draw distance in the rom was larger
  before"; "The draw distance is too short").
  - `-tinfar R`: the mesh out to R cells (256 was the rings' reach), the world's fall from R - 64 (it took
    everything away from 192). The emulator bakes with 512. On foot the world is 4 x flatter (k / 4): the ground's
    horizon ~200 to 280 cells off, a peak's ~400; flying, peaks past 192 were cut. The tiles past 244 cells are the
    last level's (~5 triangles each). The model, one pass: +2.1 to +2.5 ms a frame (5.2 -> 7.3 on foot, 7.3 -> 9.8
    at the volcano); the emulator's start view 11.4 ms against the grid's 10.1.
    Measured, not seen to be the cause: at the same camera the grid and the mesh ended the land at the same place
    (the model, three headings; the emulator's start view), and from 30 cells up at k 25 the 512 reach changed 0
    to 50 pixels of four views. What John saw shorter in the ROM wasn't reproduced.
  - The emulator's mesh was baked before the ROM sets the flat ground ($3C2F bit 0), so it drew lit facets (found
    in the emulator's own frames). A mesh triangle's baked light is the lit one now, and the flat level is taken
    at the draw (tin_s); a roof's shade is its own byte (dk).
  - The emulator, for tests: `HX422_R3DSHOT=<folder>` writes every 20th frame's picture and its camera there;
    `HX422_R3DGRID=1` bakes the world as before the mesh.
- Far trees on the mesh (John, 2026-11-11: "the trees in the distance, that might be stamps, rise from the ground
  when getting closer. I believe it has to do with the trunks and we've run into this before"). Three things rose:
  - The pines' reach was 104 cells (`-piner`, from when the ground fell away past 112), each growing from nothing
    over its last 12: a forest 100 cells off came up out of the ground as you walked to it, and past 104 a forest
    was bare floor (the short draw distance, at least in part). The emulator bakes with `-piner 256`: the growing
    is 244 to 256 cells off. +0.9 to +1.0 ms a frame (the model: a forest walk 12.5 -> 13.4, a far view 7.8 ->
    8.8; they are stamps past 32 cells, thinned by (40 / r)^2).
  - A far pine was sunk 2 to 10 units by its distance (for the rings' coarse ground, under the fine ground). With
    the mesh a tree stands on the mesh as drawn there (tree_ground: its tile's level, slid as its vertices are;
    measured over a forest walk: the drawn ground 1.0 unit from the fine ground on average, 3.7 at most, 64 to
    144 cells off), sunk 2 units at any distance.
  - A forest's edge pines kept their trunks to 80 cells (the 2026-11-09 fix); past it the crown came down to the
    ground, so it lifted a cell as you came within 80. `-pineedge R` (new; the emulator: 400): they keep them as
    far as they are drawn. The inner pines still drop theirs past 32 (hidden by the crowns round them).
  - `-pinedense R` (new, 40 as before): every cell a pine within R. Not changed: past it a pine going shrinks away,
    one coming grows, as the density passes its rank; that is still a tree rising, a few at a time.
  - "Could I get the trees to draw out further? Also, the trunks can draw in the distance with no trees" (John,
    the same day). The emulator: `-piner 480` (the mesh's reach is 512), `-pineedge 600`. The model: 256 -> 480
    is +0.6 to +0.8 ms a frame (a far view 8.8 -> 9.6, a forest walk 13.2 -> 13.8).
    The bare trunks: a far pine's stamp is a crown a pixel or two tall, some of its pixels clear, over a trunk
    that is a whole brown column: brown specks with no tree. A stamp whose crown is under 5 pixels tall
    (ST_TRUNKH) has no trunk now.
  - "raise the density of the far forests" (John, 2026-11-11): the emulator bakes with `-pinedense 80` (every
    cell a pine within 80 cells; past it (80 / r)^2 of them: 4 x the pines at any distance past 80). Measured,
    the model, one pass, reach 480 (a forest from 40 cells up / a walk into one): 40: 10.4 / 13.8 ms; 80: 13.9 /
    17.7; 120: 17.7 / 21.7; 160: 22.4 / 26.7. 80 closes the gaps seen from above; 120 and 160 look the same as
    80 there for twice the cost.
    The emulator on the PC, its start view: 17 ms a frame. (It read 40: the tests' switches were read with getenv
    a tree and a flowing triangle, which was most of the frame, and of the 18 and 22.5 ms read before with fewer
    trees; read once now. A tree's ground at each level is also kept once found.)
  - Checked in the model only (a far view: no trees at 104, trees at 256: trees.png in the test folder).
- Boundaries: where a walker may not go (a prototype in the model, the world engine and the editor; John,
  2026-11-11: "better collision boundaries. You can partially walk up rocks and hills and mountains and on the
  snow, which is fine, but it is not clean bounded areas. The editor would need to be able to create and edit
  them for large areas, and possibly even try to auto guess the initial boundaries"; asked whether a boundary
  should show: "invisible").
  - The pass map's WALK is each 2 x 2-cell block's slope: a ragged edge a little way up every hill. A boundary is
    a line on the map (as a cliff's, with no height, nothing drawn): `b x z x z ...` in the edits (128 points a
    line; a longer outline is several, end to end; a loop ends on its first point).
  - The rule (w3d.c, move_ok): a walker, a circle of its shape's radius, may not cross a segment, nor end within
    its radius of one nearer than it began. Standing by a line, along it and away are free. Refused, the step
    tries the move's part along that segment (it slides), then x alone, z alone as before. Two-sided.
  - With any boundary in the world the lines are the rule: WALK is then dry ground under 170 alone (pdry), not
    the slope. With none, as before.
  - The guess (bound_guess): a cell is refused if dry and the ground's range over its 3 x 3 vertices is over the
    slope (12: the pass map's own) or it is 170 or higher; a 3 x 3 majority twice; refused patches and free holes
    under 48 cells go; the outline's unit edges joined corner to corner and thinned to 0.9 cells
    (Douglas-Peucker), so runs at any angle. In a box: the lines wholly in it are made again, the rest kept.
  - The editor: a fifth mode (Tab), BOUNDARY. N the guess (its box `[ ]`, 32 cells to the whole world; its slope
    `- =`); click a point, Enter ends the line, on its first point a loop, Backspace, Esc; drag a point (a
    line's end takes the next line's with it), I a point in, X the point out, Del the line. Lines magenta within
    240 cells, the one by the mouse yellow with its points. Saved as `b` lines. Not in the undo.
  - Measured (`r3d_ref boundtest dir`; the generator's world, 2,048 cells): the whole world's guess 94 lines,
    2,900 segments; a tile's list (8-cell tiles: the segments within a cell of it) 10 at most, 2.9 mean over
    the 2,573 tiles with any. 60 walkers, 3,000 frames, 179,357 moves: none crossed a line, none ended on refused
    ground; 643 steps refused outright (no way along). A map: bounds.ppm.
    In the editor's window: the guess, a point put in and dragged: seen. Ctrl+S and the others' keys not pressed.
  - The core (not built): a directory word a tile (the list's start, its count) and 8 B a segment (its ends,
    12.4 each) in SRAM by the pass map: this world 23 KB of segments, 8 KB of directory at 2 B a tile. A walker's
    move reads the lists of the tiles its circle touches (4 at most): a segment 6 multiplies and compares on the
    core's multiplier; 64 slots x ~12 segments a frame at the worst. The slide is one more try. With boundaries
    the cart's pass map carries WALK as dry ground (the packer's job).
  - One-way lines (John, 2026-11-11: "commit and add"): `b o x z ...`. From its left (a cliff's top side, walking
    along it) it is no boundary; from its right it is one. Crossing it its way the walker may step down any
    height (the drop's rule would hold it at a cliff's top): a ledge to drop off. The editor: O on the line by
    the mouse (orange, ticks toward the side it lets through to), P turns it round. A long outline's pieces are
    set one by one. The test: a walker over one from its left, stopped coming back: passes.
  - The guess by material: 1-9, 0 in boundary mode mark a material off limits whatever its slope (the panel says
    so); N guesses again. The generator's world: the rocks (10, 14) off limits: 174 lines, 7,570 segments (61 KB),
    a tile's list 11 at most; the snow (12) alone changes nothing: its 99,960 cells are all refused already (170
    or higher, or steep). Seen in the editor's window: the rocks marked, the guess, a line made one-way.
  - Not done: the emulator's world has none (no world file); the undo; a one-way line's drop is at once (no fall).
- The constellations (a prototype in the model and the editor; John, 2026-11-11: "a sky of constellations that
  changed depending on your position on the globe. This could open up an idea to be pursued later for a
  constellation viewing minigame"; invented, clearly different skies north and south, a mode in the editor).
  - The stars were 400 scattered by a hash. Now a catalogue in the world's edits: `* ra dec level` a star (on the
    celestial sphere, 1024ths of a turn; its brightness 1-3; 512 at most), `K name a-b a-b ...` a constellation
    (its lines between stars by their numbers; 64 of 48 lines at most). With no star in the edits, the 400 as
    before. The game draws the stars; the lines and names are the editor's and a viewing game's later.
  - Where you stand: `-skylat K`, the stars' answer to the latitude (new; the emulator and the editor: 1, the
    true rate; unset: -skyk's, as before: 1/32, two degrees over the world). The world's latitude is a sine band
    by z to 60 degrees (-flatmap 60), so at the far north the sky's north pole stands 60 degrees up and the cap
    within 30 degrees of its south pole never rises, and the reverse at the far south. East and west stay
    -skyk's (the hour's shift only).
    Measured (`r3d_ref skytest`, a test sky of three figures): a figure at 70 north: all up from the far north
    (74 degrees), from the equator (14), never all up from the far south; one at 70 south the reverse; one on
    the sky's equator from all three. With the old rate all three from everywhere.
  - The editor: a sixth mode (Tab), SKY: the night from where the camera stands (the sun's clock on, midnight;
    `- =` the hour; `[ ]` the latitude seen from, 60 north to 60 south, or here). Click in the sky: a star there
    (1 2 3 its brightness). Click a star: picked; with one picked and a constellation worked on, a click on
    another puts a line between them (again: out) and picks it: a figure star to star. C a new constellation,
    `, .` the others, N its name (typed), X it out, Del a star out (its lines too), G 150 faint stars more.
    Seen in the window: the test sky's figure, a new constellation, two stars and a line. The rest of its keys
    and the save not pressed there.
  - The core (not built): the cart's planned sky is BG2's fixed field of star tiles, scrolled: it can't show a
    sky by latitude. This needs the stars plotted as points a frame (512 x a direction turned by the hour and
    the latitude and projected: ~10 multiplies each, the night only), in the sky's pixels as the model does. The
    star rate's register ($3CF7) is the travel east and west; the latitude's rate has no register yet (the
    emulator's is fixed at 1).
  - Not done: the names and lines shown in the game (the viewing game); the undo; a chart of the whole sphere at
    once (the view is the dome, turned by the hour and the latitude).
- A fall with volume (-fallvol, a prototype; John, 2026-11-11: "give the lava and water some volume down the flow
  ... a trenched (but not beach showing) water so when it falls it falls with volume"). cliff_fallvol (tin.c): a
  sheet standing off the face over the painted fall: a cap from the top's edge over the lip, 3 rows down. Water is
  thrown: its distance from the face 0.35 + 0.9 x sqrt(the drop's part) cells; lava hugs the face, 0.55 thick, a
  bulge at its middle (-fvdim water throw lava). The distance scaled by the stream's cover, so the sheet closes
  onto the face at the stream's sides; those turned quads darker (water: a third of the white; lava: more crust):
  the thickness seen. The mist stands in front of the sheet's foot. The stream in a channel (the test: 2 to 4
  units under its banks) leaves a notch in the lip the sheet comes out of. The editor's trench has a water bed
  (L: "water (a river: no beach)"): inland water down the channel as it is cut.
  Cost, the fall filling the view: +1,056 triangles submitted (both ways round, half culled), +504 drawn,
  13.07 -> 13.25 ms (+1.4%). The face's painted fall behind it is still drawn (to do: drop it where hidden; a
  thickness from the channel's depth). No holes in 40 frames of six views; the culling test passes. On in the
  editor. Clip: fallvol.mp4.
  Reworked the same day (John: "The lava does not align on the right side ... do depth driven thickness. The
  falls are also very boxy", "It should also be narrower"): the sheet was the stream's width and a cell more each
  side, its top at the banks' height there, flat-fronted with side walls. Now a run of the line with the stream
  above is one fall (fv_run): 0.8 of the run's width about its middle (inside the notch, its top the stream's);
  its section round (distance from the face x sqrt(1 - e^2) across it: no side walls, its edges on the face and
  darker); water necks in to 0.8 of that at its foot, lava spreads to 1.12; lava rounds over the lip; the
  thickness x (0.6 + 1.6 x the channel's depth in cells), to 2.2 (the test's channel: 0.87 cells deep, x 1.99).
  The painted fall on the face is not made with -fallvol (the rock behind the sheet).
  Its outline uneven (John: "make the fall less straight-sided"): 5 rows down (it was 3); each side moves in and
  out down the drop by two waves of its own (0.13 cells water, 0.15 lava; 0.22 and 0.26 were too much: John, x the square of the place across: the
  middle still), none at the lip, running down with the flow. Lava's sides do not move (John: "The waver works
  for water but not the lava"): its outline uneven (0.12 cells) but fixed, a heavy body; only its slabs drift.
- Lava runs at a third of water's speed (John: "The lava should flow slower than water"): its flows, falls,
  curtains, its spatter (LAVA_SLOW); a lava stream on a lip, and its curtain, drawn as lava (unlit), not water.
- Found on the way: a cliff by the world's seam (its points' cells negative) was a world off to the mesh (its
  tiles made where they wrap to): no cliff at all. Now each cliff calculation takes the line's copy nearest it
  (wnear).

**Inland water: rivers and lakes with no beach (John, 2026-11-11: "I would like to be able to draw water for things
like rivers and lakes without beach around it"):**
- The sea's rule drew water above the sea's level as sand (the classes: nu_cls0; the grid's sandify; the family
  blend's "water and sand with land: one material, sand", which put a ring of sand round any water). A cell
  marked inland water keeps its water at any height: the edits file's `w x z`, the editor's water painted by hand
  above the sea. Drawn on the ground there, lit as the sea (flat): a lake on flattened ground is flat, a river
  follows its bed. No sand round it but what's painted: the grid's blend leaves inland water out of a land
  vertex's mix and doesn't merge it with sand (its edge dithered into the grass), the mesh's edge a line.
- Both terrains (the emulator's grid too). Del clears it; painting anything else over it does.
- With a cliff of a water material (m2): a waterfall.

**Lava and volcanoes in the editor (John, 2026-11-11: "How is lava drawn. Is there a special trenching tool or can
we apply a lava mat? I'd like to be able to carve my own volcanos"):**
- Lava is two materials, 13 (the crust) and 11 (the hot glow, the sun's colour), drawn with no light (the same
  day and night); only with -volcano (otherwise 13 is dry grass, 11 dark rock). The generator's one volcano is a
  formula at the bake (vo_height, vo_mat).
- The palette: Shift + 1-6 a second set: the lava brush, lava glow, lava crust, grass 2, dark grass, dark
  forest; 13 named lava crust with the volcano.
- The lava brush: a cell's lava by where it lies in the dab, as the generator's flow (the hot core in the middle,
  its edge wavering by a 4-cell noise; crust round it; a crack glowing by another noise); a cell a stroke made hot
  isn't made crust by its next dab's rim, so a drag leaves an unbroken core.
- Sculpt 6, the trench: a channel along the stroke ([ ] its half width, 8 height units x the strength its depth),
  each cell lowered once from where it was. Its shape (P; John: "Could we also trench more than just lava (to make
  gorges and ravines?)"): round, a V gorge, a box canyon (a flat floor, steep walls), a ravine (a flat floor, and
  on letting go a cliff line along each edge, its top outside: straight-down faces). Its bed (L): bare (the
  generator's rules' materials: rock on its steep walls), lava (the brush's, the core down the middle), rock,
  dirt. Water shows only at the sea's level: one cut below it floods, an inlet.
- Sculpt 7, the crater: the generator's volcano scaled, made where the press was and spilling toward where it was
  let go: its foot 3 x the radius out (8 to 60), its rim 3.3 x the strength x that in height units over the ground,
  a notched rim, the lava lake, the flow down the flank winding and widening, carved, lava in it, the cone rock.
  One undo.

**The clouds as one scaled stamp (`-cloudstamp`, a prototype, off by default; John, 2026-11-11: "make the clouds
stamps. If we have savings, we can make them start out farther away as well", then "Could we just scale the
clouds with one stamp?"):**
- The clouds cost 3.1 / 1.8 / 3.3 ms (walking / low / high), the mist sheet 1.2 / 1.1 / 1.75 of it.
- A puff (a lumpy ball, 48 see-through triangles) past PUFF_NEAR1 + its size is one stamp scaled to it: one
  point, a rectangle, each pixel the texel under it (nearest). One stamp, 64 x 40 texels, 2,560 bytes (-cstampe 3:
  also from under and above, 8,832; better only from high up: tone error 2.78 -> 2.05). Made once by casting
  rays through the ball's shape (flattened 0.6, flat a quarter under its middle, lumpy round its outline). A
  texel is the surface's direction across the view (2 x 4 bits, 0 clear): at the draw the light is the sun on it
  (3 multiplies), its thinness the edge-on part (a table), drawn where that beats the pattern as before; haze at
  its middle's depth; flipped by its hash. Near puffs stay 3D (flying into one still thins it away).
- The mist sheet's triangles: one kept only with a corner's opacity over 640 (`-mistmin`; was 128): in the
  walking and low views none of them drew a pixel (1,092 triangles, 1.1 ms); the high view's mist unchanged.
- Farther out: the puffs as stamps take the world's curve but not its fall (they have no edge to hide), and one
  past the land's edge (192) is cut at the edge's line on the screen, sinking behind the horizon instead of
  showing in the gap the fall leaves. `-cloudr 280 -cloudfade 100`: +0.1 to 0.15 ms; 380 / 130: +0.2 to 0.25.
  The mist stays within 186.
- Measured: walking 15.59 -> 14.02 (stamps) -> 13.72 (and the mist) ms, low 17.55 -> 16.96 -> 16.63, high 20.65
  -> 19.31 -> 18.91. Everything on (-treestamp 32 -trunkcol -clusters -cloudstamp -cloudr 280 -cloudfade 100):
  walking 18.98 -> 14.06 ms over 64 frames (26%), low 22.62 -> 16.77 (26%), high 25.62 -> 19.08 (26%). Tone
  error against the 3D puffs: walking 0.62, low 0.34, high 2.78 (the stamps a touch lower and flatter).
  Culling check passes.

**The pines in clusters (`-clusters`, step 1: the scan; John, 2026-11-11: "start on tree clusters"):**
- Measured first (-tin -treestamp 32 -trunkcol), what each part costs a frame (walking / flying low / high):
  the forests' scan 2.1 / 2.9 / 3.2 ms (every cell of a visible forest block read, 4 B, on each of the 6 band
  passes), the trees drawn 2.0 / 4.4 / 3.3, the clouds 3.1 / 1.8 / 3.3. The near crowns are now 475-1,421
  triangles drawn; the scan was the forests' biggest part.
- Each 8 x 8 block's pines baked into a cluster: a header (the box from the ground to the tallest tip, the
  count: 4 B) and 2 B a pine (its cell, its ground, its edge), sorted by the pine's thinning rank. A pass reads a
  visible cluster's header, then only the head of its list: all of it within 40 cells, past that the first
  (40 / r)^2 (a pine stays while its rank is under the density). The low woods' blocks keep the cells' read.
  Far (past 64 cells), 32 x 32-cell clusters with just the pines that can show there (39%), 3 B a pine: one
  header for 16 blocks.
- The data: 599,769 pines in 14,305 clusters, 1.26 MB; the far level 234,597 pines, 0.71 MB.
- Measured: walking 17.28 -> 16.15 ms (64 frames), one frame walking 16.87 -> 15.59, flying low 19.14 -> 17.55,
  high 22.60 -> 20.65; the forest flight 12.69 -> 12.28. Against all 3D, no clusters (the start of the day):
  walking 18.98 -> 16.15 (15%), low 22.62 -> 17.55 (22%), high 25.62 -> 20.65 (19%).
- The same pines drawn (one off the screen now culled with its cluster); 4 pixels differ where two pines meet
  at the same depth (the order they're drawn in). Culling check passes.
- -piner 160 with them: +0.85 to 1.1 ms (was +1.1 to 1.3): the far pines read and then dropped by a band pass,
  6 passes a frame. Further pines want fewer, bigger far objects (clumps) or the band passes sharing one read.
- Next (step 2): the pines as plain objects, each its numbers baked (no forest hashing in the core), and near
  clumps as one object.

**Pines' trunks as columns (`-trunkcol`, a prototype, off by default; John, 2026-11-11: "Would it make sense to also
stamp for the near trunks. The stamps could have two color columns"):**
- The trunk was a square post, 8 triangles (about 4 drawn): 13% of the triangles drawn walking, 38% flying low,
  23% high, for a few pixels each (a triangle's set-up and transform, not its pixels).
- As a column: two points (its top and its foot), a width from the depth, and the split between the one or two
  faces seen (each |ux|, |uz| of the width, the camera's bearing from the post), each its own face's light (the
  sun's as the post's faces had, the haze). Drawn into the tile at one depth. Nothing stored (no BRAM). A near
  trunk's lean seen from high up is left out.
- Measured (-tin -treestamp 32, without -> with): walking 18.20 -> 17.28 ms (64 frames), flying low 20.40 ->
  19.14, high 23.46 -> 22.60. With the stamps, against all 3D: walking 18.98 -> 17.28 (9%), low 22.62 -> 19.14
  (15%), high 25.62 -> 22.60 (12%). Tone error against the 3D trunks: walking 0.16, low 0.40, high 0.04; the
  switch's changed pixels unchanged (4,609 -> 4,594). Culling check passes.

**Far pines as stamps (`-treestamp D`, a prototype, off by default; John, 2026-11-11: "In the distance rather than
a 3d model, could we use some small cached scaled stamps ... store a series of already scaled stamps in a small
amount bram memory. 2d would be fine for the distance"):**
- Past D cells (each pine at its own distance within 8 of it, by its hash) a pine is a stamp: a rectangle from a
  fixed set made once (the core's in BRAM), drawn into the tile at the tree's one depth, tested at each pixel (the
  ground in front still hides it). One vertex a pine, a set-up, a bin entry a tile, instead of 5+ vertices and 4-12
  triangles.
- A stamp's pixel is which face it shows (clear, one of the crown's 4, 4 bits), not a light: the light is the
  pine's own faces' (the sun's, its offset, the haze at its depth), put on at the draw, so one set serves every
  sun and every camera turn. The trunk isn't in it: a column under the crown, drawn where the crown's clear.
- The set: crowns 1-16 pixels tall, 4 widths (the wide ones only up to 12 and 9 pixels: far, thinned pines),
  1 view round the tree (faces relabelled by the quarter turn), 2 views down: 106 stamps, 3,564 bytes (about 4
  M9K at 4 bits). 2 views round: 8,058 bytes, a little closer looking down. Far pines measured 1-20 pixels tall
  (16-32 cells: up to 20, so a pine taller than 16 stays 3D).
- Measured (-tin): frame times, 3D / D 32 / D 40: walking 18.98 / 18.20 / 18.58 ms (mean of 64), flying low
  22.62 / 20.40 / 21.35, flying high 25.62 / 23.46 / 24.26. The switch (still camera, hero walking): changed
  pixels 3,578 / 4,609 / 4,091. Tone error against 3D (4x4 averages): walking 0.34, low 0.46, high 1.88 (from
  above the stamps a little lighter and flatter; trunk specks between crowns).
- Tried and dropped: making each frame's stamps from the 3D trees (exact, but the bake cost 1.6-2.2 ms a frame,
  more than the stamps save); keying them by their exact size (hundreds a frame, up to 276 KB for a full set).
- `-piner R`: the pines further (160: +3 ms, nearly all the forests' cell scan, not the stamps): a far tree list
  (the clustered objects) would be needed first.
- Options: -stamprot N, -stampelev N, -stampband W. Not in the emulator or the editor yet; the .vtx dump doesn't
  carry stamps.

**The grass and the coast's sand blended again, on the mesh (John, 2026-11-11: "Lets add blending between the
grass and coastal sand back ... our new approach handles that"):** a vertex's sand share from the sand and grass
cells within 3 (tin_sblur; the water and the rest not counted, so the waterline and the other borders stay
lines). The sand's cells are all sand (a narrow beach stays solid to the water); the grass thins toward it over
~3 cells. A grass or sand triangle with a share between at a corner is drawn as the two, dithered by the shares,
slid between levels with the heights. `-tinsandblend R` (0 off).
Then the forest floor too (2026-11-11: "forest floor to grass, forest floor to sand. The goal is to reuse colors
even for wrong materials to make things use more negative space"): the three's shares per cell (the sand's
cells all sand, the others' sand x 1.6; the grass and the forest floor split the rest by their counts, a band
on both sides of their border); a triangle blends its material with the other of the three most at its corners.
The forest floor's band uses its main shade (7). Small islets of one inside another dissolve into the band.

**The editor: two views (2026-11-11, "I like using the squares to edit and the new approach for final model
output. We don't need the other approaches"):** it starts on the mesh (the final look); C the squares (the
cells, flat, to edit) and back. The grid's blend views, the nudge, the flat triangles, the levels' layouts and
toggle, and the quad flip left the editor (the model keeps the options).

**Far snow keeps its shading (John, 2026-11-10: "When traveling across the snow caps, I can see in a ring
distance the shading stop"):** -farclean (2026-11-09, the far caps' brown and green pixels) took far snow's
dither away for its materials' blend and its light alike, rounding the light to a whole shade: the shading
stopped at that depth, a ring travelling with the camera. Now only the blend goes (the snow line clean); the
light keeps its dither. `-farlight`: the old way.

**The clouds higher and farther (John, 2026-11-10: "could the clouds be moved higher? Also could they appear
farther away so they don't look like they suddenly inflate into existence?"):** the puffs at 44 cells (over
-tall's peaks, ~40; they were at ~31, among them), the mist at 52 (was ~40); drawn to 186 cells (the world's fall
starts at 192 now; they stopped at 106, clear of the old fall at 112), thinning over the last 66 cells (was 26).
`-cloudy C` (cells; the mist 8 over), `-cloudr R`. Triangles drawn, walking 23,017 -> 23,918, flying high 6,841 ->
8,094 (more puffs in reach).

**A triangle-first terrain: `-tin`, a prototype (`fpga/hx422_3d/ref/tin.c`; John, 2026-11-10: "get rid of the tiny
square cells and go with something that starts out using triangles ... That would make the fpga work better"):**
- Tiles of 32 cells, 4 levels, built at the bake (~7 s for the 2,048-cell world). A level is a Delaunay
  triangulation by insertion of: its edges' points (each edge's own: its ends, a 1D simplification of its
  height to the level's error, the borders crossing it: the same for the two tiles sharing it); the material
  borders inside (where two classes' votes tie on the level's grid lines: the nudge's field); then greedily the
  grid point the surface misses most, to the level's error (1, 2.5, 6, 14 height units), and at levels 0-1 any
  point of another class than its triangle's. Neighbours found through an edge hash, the worst points in a heap.
- The surface is the drawn ground (the sea's level under the sea): open water is flat, a few big triangles;
  the coast is a border like any other. A triangle's material is the class with the most votes at its centroid
  (the grass a dither of its baked shades, as the blend's plane); light: flat land as -flatground, rock by its
  face, the sea and the lava as now. No blend, no nudge needed: the borders are the triangles' edges.
- Stored by 8-cell block (its vertices, triangles, box): culled and read by the block, as the grid's 8 x 8 quads.
  Counted as the hardware's: 3 B a vertex (x, z in 1/8 cell, the height), 4 B a triangle (three indices, the
  material and light). Triangles over the world: 1.17 M at level 0 (the grid's 8.39 M), 421 K, 171 K, 69 K.
- A tile's level by its centre's distance from the rings' centre (28, 64, 128 cells). Where a neighbour is at
  another level, skirts (its edge's segments hung down by both levels' errors, both ways) close the gap: holes
  0 (21-33 a frame without). No geomorph yet: a tile changes level at once.
- Measured, the walking view, the ground alone (trees off), grid -> tin: triangles drawn 8,643 -> 3,789 (the
  start), 10,625 -> 4,179 (the east shore), 7,924 -> 3,836 (inland), 10,270 -> 1,970 (the big lake); generated
  30,591 -> 14,014 (the shore); bytes read 67-72 KB -> 50-73 KB. Pixels tested go up (203 K against 109 K at the
  shore: bigger triangles' boxes), but the raster is ~9% busy (r3d_pipe); the engine is the frame.
- The rings moving 30 cells (64 frames, camera still): the grid's slide changes 6,320 pixels (8 frames over 200),
  the tiles' switches 835 (1 frame over 200, the worst 429: a tile changing level).
- The editor shows it with J (no picking or editing on it yet).
- Smooth level switches (John, 2026-11-10, "start on smooth level switches"): each vertex of level L keeps the
  height level L + 1's surface has under it (`hm`, found at the bake by locating it in the next level's tile),
  and slides there by its own distance from the hero (unsnapped), all the way by TIN_R[L] - T/2 (a tile's
  corners are T/2 from its centre, so when the tile changes level every vertex of it is already on the coarser
  surface), over TIN_W[L] cells before that. Tiles of 16 cells now (8 from centre to corner), TIN_R 40, 104, 212
  (full detail to 20 cells, sliding 20-32, 72-96, 164-204). A finer tile's edge then lies on the coarser one's
  but for the world's curve (a vertex drops by its own distance) and the rounding: the coarser tile hangs a
  skirt from its edge, its error + 1 deep (the finer tile's skirts left 110 one-pixel holes in a 64-frame shore
  walk; the coarser's, 0). `-tinnomorph`: switches at once; `-tinnoskirt`.
- Measured, the rings moving 30 cells (camera still), changed pixels / the worst frame, grid -> tin: the start
  6,320 / 1,052 -> 505 / 31; the east shore 2,241 / 324 -> 52 / 41; the big lake 184 / 19 -> 94 / 28; the volcano
  lake 2,814 / 410 -> 1,355 / 190 (there the materials' borders change with the level). Holes 0 everywhere;
  `cull 100` with -tin: every picture identical.
- The ground alone, walking view: drawn 3,692 / 4,191 / 3,570 / 2,355 (the grid's 8,643 / 10,625 / 7,924 /
  10,270), generated about 13-16 K (the grid's ~30 K); bytes read 78-98 KB (the grid's 67-72: the slide needs
  the finer levels farther out). The bus at 5 clocks a byte: ~2.5 ms of the 50.
- The materials at a switch (John, 2026-11-10, "do the material dither"), the ground alone, 64-frame walks:
  - Tried: each triangle dithering, in the slide, to the next level's material at its corners (`-tindither`,
    3 nibbles a triangle). No better: the worst frame 158 -> 182 (the volcano), 303 -> 308 (the start), 41 -> 55
    (the shore), the changes more. Off.
  - What the start's pops were: the forest floor's two shades, a triangle's own by the cell at its centroid:
    blotches, reshuffled at each switch. Now one material with its dark shade a quarter's dither, the same at
    every level: the worst frame 303 -> 39.
  - The grass's shade: was a triangle's own (the cell at its centroid); now per vertex (the cells' baked share,
    as the blend's plane) and slid with the heights to the next level's (g, gm): the grass looks as the grid's
    (gradients, not a shade a triangle), and the volcano's worst frame 129 -> 91.
  - Now: the worst frame 91 (the volcano: a far snow cap changing with the level), 60 (the start), 41 (the shore),
    24 (inland); the grid's, the ground alone, 363, 1,165, 324 (inland not measured). `cull 100` with -tin:
    identical.
- The grass shade's creep (John, 2026-11-10, flying: "the ground seems to change shape like an amoeba"): the
  shade per vertex slides to the next level's, and the baked share is speckled cell to cell (the slope's light,
  a noise), so the levels differed much and the patches' edges crept through the slide zone (20-32 cells out:
  in front of the camera with the rings on it). The field is now averaged over the grass cells within 3 cells
  (`-tingblur R`): the start's walk 1,083 -> 469 changed pixels (586 at 2, 327 at 5); it looks the same.
- The switches farther out (John, 2026-11-10, "It still happens. Could we move the LOD change farther back?"):
  TIN_R 64, 144, 244, TIN_W 16, 32, 40 (full detail to 40 cells, sliding 40-56, 112-136, 196-236; was to 20,
  sliding 20-32, 72-96, 164-204). The ground alone: the start's walk's creep 469 -> 29 changed pixels (the
  worst frame 38 -> 10); triangles drawn 3,146 / 3,691 / 3,213 -> 4,152 / 5,332 / 3,814 (the grid's 8,643 /
  10,625 / 7,924); bytes 80-87 -> 99-109 KB (~2.7 ms of the bus's 50). Farther still (88, 176): 19 for more.
  `-tinr R0,R1,R2,W0,W1,W2` sets them. `cull 60` with -tin: identical; holes 0.
- Editing on the mesh (John, 2026-11-10: "start on editing the mesh"; the editor's J): the ground's truth stays
  the cells (materials, heights, the grass's shade, the edits file); the mesh is made from them, and an edit
  makes the tiles it touches and their neighbours again (`tin_rebuild`: every level, then their slides' ends; a
  shared edge's points are the edge's own, so both sides are made again). A painted patch's border is a border
  like any other: the triangles form round what was painted. In the editor on the mesh: a click picks a mesh
  triangle (tsrc's r is TIN_SRC | its level, its corners in 16ths of a cell); vertex mode paints the cells within
  the brush of the corner; triangle mode (Enter, Ctrl+drag) the cells inside the triangles; sculpting works on
  the cells as before. Undo and save are the cells', so the file is the same.
- Next: the trees as clustered objects (later, John); the mesh in the emulator and the cart's data format.

**Vertices onto the borders: `-nudge`, every level (John, 2026-11-10: "nudge the vertices of the mesh triangles
so we could create clean contours around things"):**
- The idea: a border on the grid is a staircase, because the triangles' edges run along the grid. Move the
  vertices next to a border onto it, and the edges run along the border. A triangle with corners of two
  materials then lies on one side, so it's drawn solid: no blend, no dither, a line.
- The border, at each level: each vertex votes for its class (its own 6, its 4 neighbours a step away 1
  each); the votes are bilinear between vertices, and a border is where two classes' votes tie. Classes are
  the level's materials as drawn: the grass shades one, a forest's floor grass, water above the sea sand and
  land below it water.
- The snap (`nudge_bake`): every mesh edge whose ends are two classes crosses the border where the votes tie,
  linearly between its ends. The end nearer the crossing goes onto it (at half way, the lower class's end),
  and a vertex taking several crossings goes to their mean, within half a step. Every edge across a border
  then has an end on it. A first try moved each vertex by Newton steps to its nearest border; it left teeth
  where a quad's diagonal crossed a border with neither end close, and a 1-cell sand strip has two borders.
- A quad's diagonal (`nu_ad`, also what `diag_ad` gives under `-nudge`): one whose ends are one class, where
  there is one. A rule on the classes: no bit to store.
- A border triangle's material (`nu_label`): the class with the most votes at its centroid.
- The slide: a vertex goes from its level's moved point to where the next level puts it (a coarse vertex's
  moved point, the mean of a coarse side's ends or of a coarse quad's diagonal's), its heights the ground's at
  both ends, as the heights slide now. A border triangle's votes slide from its level's to the next level's by
  the same k, its candidates its corners' classes and the coarse triangle's under it. Nothing switches as the
  rings move.
- The vertices' blend is their own material at every level (the borders are lines; the grass keeps its baked
  shade).
- Culling (`nudge_bounds`): a block's box widened to hold its vertices where they're moved and where the next
  level puts them, and those heights, baked. `cull 300` with `-nudge`: every picture identical.
- Measured at the shore, rings moving, camera still (`FLY_HERO=18,0.47`), changed pixels: 450 without, 2,450
  with the finest level alone, 887 with every level. What's left is the borders creeping a little as they slide
  between the levels' shapes: thin lines, no blocks.
- Cost, that view: triangles generated 46,995 -> 50,220 (+7%, the widened boxes), drawn 17,331 -> 17,759
  (+2.5%), SRAM reads 147 -> 154 KB a frame; clocks 1.42 M -> 1.47 M (+3%). Hardware: a byte a vertex a level for
  the offsets (signed 16ths of the step, x and z), two adds a vertex before the transform, and in the slide the
  coarse ends' offsets as the heights; the moved points' heights baked.
- 316,506 vertices move over the four levels.
- Holes at the shore (one pixel, the sky through; John, 2026-11-10, light blue specks on the shoreline): three
  places a moved vertex had two grounds. By the sea the bilinear of the true ground (hraw) dips under the sea
  where a cell round it does, and the drawn ground (hgt) doesn't, so its land triangles (hg) and its coast's
  (hr) met apart: a vertex over the sea now has one (hr = hg). The open sea (all three under) was drawn at hg,
  over the sea by a shore: flat at the sea's level now, as the coast's sea. And a triangle was land, coast or
  open sea by the grid's heights while a moved vertex can cross the sea's level: by the moved heights now,
  and land drawn at hr. Holes in 16 frames, before -> now: the volcano lake walking 26 -> 0, the big lake
  0 -> 0, the lake at (200, 0) 60 -> 2 (2 without -nudge too), the east shore, camera still, 2 -> 0.
- The forest's floor (John, 2026-11-10, "the forest floor does not nudge"): `-grassbake` draws it as grass in
  rings 0-1 (`fgr`), so the nudge had no border there. With `-nudge` it is its own class (its two shades one;
  8 is dark rock too, so only in a forest's mask), `fgr` is off, and its edge is a line like the rest.
- The editor shows it with N; the emulator doesn't use it yet.

**The lava's pattern (John, 2026-11-10, "Could I get the lava cleaned up"):** `vo_mat` chose hot (11) or crust
(13) by each cell's hash, so neighbours flipped at random and the flow was spikes (worse nudged: a border at
every flip). Now shapes a few cells across: the hot core a band down the flow's middle (f < 0.55 - 0.35 x
along, its edge wavering by a 4-cell noise), narrowing as it cools; the crust's cracks and the lake's glow
where another 4-cell noise is high. The flow twice as wide by the crater (half width 2.6 + 0.1 x (r - rim),
was 1.3 + 0.09 x it: crust, core and crust each two cells or more, so the nudge draws each border as a line;
a cell-wide band has two borders, and a vertex goes onto one), the core's edge wavering less (0.12 x the
noise, was 0.3: it broke for a cell and the quads there flipped hot and crust). Despeckling may turn a lava
speck to the other lava (never the flow's outline).

**The levels' layout, measured in the walking view (John, 2026-11-10: "The LOD can still be kind of wonky"):**
- The rings sit on the hero; ring 0 reaches 20 cells and slides to level 1 from 4 to 14 cells out
  (`MORPH_W[0]` 10, full at 20 - 4 - 2). The camera is 18 cells behind the hero, so nearly all the ground on the
  screen is ring 0 in its slide: of ring 0's pixels 5-9% unslid (the start, the east shore, inland). As the hero
  walks that ground keeps sliding.
- `-rings 28,64 -morphw A,26,40`: ring 0 to 28 cells, ring 1 to 64 (its slide must start past ring 0's edge:
  `-rings 28,56` with ring 1's 24-cell slide cracked, 70 one-pixel holes in 16 frames; `-morphw` sets the slides).
  A = 16: 15-30% unslid, the rings' steps (camera still) change 338 / 1,201 pixels against now's 444 / 1,286;
  A = 12: 60-87% unslid, 700 / 1,837 / 1,152 against 444 / 1,286 / 1,302. Triangles drawn +6-13% either way.
- The editor's K switches now / A (16) / B (12) to compare walking; the emulator keeps now's until one's chosen.

**Small spots: `-despeckle N` (John, 2026-11-10: "intelligent patching of small spots ... small amounts of a
non mountain texture on the side of the mountain"):** at the bake, before the hand edits. The materials as
drawn (the grass's shades one, the forest floor's one). 1) A cell with at most one 4-neighbour of its own
class takes its 8 neighbours' commonest, where 4 or more agree (slivers, lone cells; twice). 2) A 4-connected
patch of at most N cells takes the commonest material on its rim. Water and the lava are kept (and a patch
by the water: a beach). 3) By the sea's level (John, 2026-11-10, "the closing of small triangles": a
three-cell pond in a beach, one unit under the sea): a patch of at most N cells under the sea in the land
comes up to the sea's level in the land's commonest material round it; an islet of at most N cells in the
water goes just under it as shallow water (the lava kept). The changed cells' light and grass share
re-baked; trees stay. Cells changed over the
map: 9,808 (N 4), 11,899 (N 8; 12,386 with the ponds and islets), 16,540 (N 16) of 4.2 M. The editor and the emulator bake with `-despeckle 8`
(the editor: `R3D_EDIT_DESPECKLE=0` to see the generator's spots).

**The terrain editor: `tools/r3d_edit.c` (John, 2026-11-10: "a terrain editing tool so I can go around with
the mouse and if necessary correct vertex materials ... move around in 3d with the tool and select vertices or
triangles"):**
- `tools3d-edit.bat` builds and starts it. A Windows window: the model itself draws the view with the
  emulator's world, so it is the game's picture (no sprites), and a panel on the right.
- The pick: the model notes each set-up triangle's source (`tsrc`: a ground triangle's level and grid
  corners) and per pixel the triangle drawn there (`fb_tid`). A hover or a click is the ground triangle under
  the mouse; in vertex mode its corner nearest the mouse on the screen.
- A vertex at level r stands for the s x s cells round it (s = 2^r, `lod_maps`' block), so an edit to a far,
  coarse vertex sets that block; the brush (`[ ]`) widens it by n cells.
- The panel: the hovered triangle's level and its pair (`mb_pair`), and each corner's cell, its level's
  material and its blend (`vm1`/`vm2`/`vw`).
- Views (B): the game's blend (`-mbsoft 4`); exact corners (`-mbsoft 0`: a vertex all its own material, a
  triangle blending only between its corners); the quad mix; plain. Under the game's blend one painted
  vertex shows at 1/16 (its 4 x 4 window), so a correction there wants a patch or the brush.
- Edits go to `tools/r3d_edits.txt`: "x z material" lines, cells, only the cells that differ from the
  generator. `-matedit FILE` loads them after the bake and before the maps (`matedit_load`); the emulator
  loads that file from the repo it was built from, and logs how many cells it loaded.
- After an edit the levels and the blend are made again round it only (`rg_x0..rg_z1`: `lod_maps` and
  `mix_maps` by region, 16 cells round, on an 8-cell grid).
- Under the sea any land material shows as shallow water (the coast's rule), and above it water as sand:
  the panel says how many of an edit's cells the sea level hides. Forests aren't edited.
- The edited ground is marked: cyan stripes where a corner's material changed, yellow dots where only its
  height did (V).
- Sculpt mode (Tab, the third mode; John, 2026-11-10: "pull up and down mountains"): left-drag raises (1),
  lowers (2), smooths (3) or flattens to the stroke's first height (4), with a cosine falloff over the radius
  (`[ ]`), the strength (`- =`) height units a tick at the centre. The stroke's centre stays where the mouse
  put it, not on the ground rising under a still mouse. A stroke is one undo.
- A height change: `height_set` (the true ground; the drawn ground at least the sea; a forest's floor), then
  `cell_rebake` round it: the light (`shd`), the grass's share, and with M (on) the material by `bake()`'s
  rules (a forest's band outside a forest is grass). `bake()` makes those before `-tall` stretches the
  heights, so it keeps them (`hpg`, `hpr`) and an edited cell's are taken back (`h_pre`). Re-baking every
  cell gives the generator's exactly (0 cells differ). Then the levels, the blend, the nudge and the culling
  boxes (`cull_maps`).
- A triangle's own material (John, 2026-11-10: "I just want to be able to assign one small triangle by
  pressing enter"): in triangle mode, Enter (or Ctrl+drag) gives the selected finest-level triangles a
  material of their own, drawn solid in them alone; their corners, so their neighbours, don't change. `tov`
  holds a quad's four possible triangles' (named by the corner off the diagonal), `tdg` the diagonal kept for
  them; a far (coarser) triangle is refused ("come closer"). Past ring 0 the coarse levels draw the corners'
  blend, so it shows near the hero only. Del clears it. In the file: "t x z corner material", "d x z
  diagonal". Hardware: a byte a quad (two nibbles) and a compare at set-up.
- The squares view (C; John, 2026-11-10: "no dithering at all so I can paint square by square and then
  reblend"): each square of the grid (x..x+s at its level) one flat colour, the material of its low corner's
  vertex (a triangle's own, where it has one), no light, no dither, the squares' edges drawn. Painting there
  is by square: a click selects one, Enter or Ctrl+drag sets its cells (the brush widens it). It turns the
  levels off (L) while it's on. C again: the blended look, made from the squares as they are (the levels
  and the blend are made again after every edit). In the game blend a lone square shows at 1/16 (the 4 x 4
  window); exact corners (B) shows it whole.
- C again: the flat triangles view: each triangle one colour, the material two of its corners share
  (`tri_ml`), as the ground is drawn without the blend, its edges and its quad's diagonal shown. A quad's
  diagonal is its own (a-d where those two corners share a material and b, c don't; else b-c; `-nudge`:
  one that doesn't cross a border), so a 45-degree border either way is a straight line; what steps is a
  lone corner (one corner of A, three of B: both splits are B's, so the A goes). X flips the diagonal of the
  quad under the mouse (finest level; kept as a "d" line, `tdg`; its triangles' own materials cleared).
- O: the globe's curve at every height (John, 2026-11-10: "Earlier in the test rom ... you could see objects
  coming over the globe's horizon"). The editor, as the emulator, blends the curve by the height (a quarter of it
  on the ground, all of it at 110 cells up): walking, the world is flatter and far mountains stand over the trees
  from far off. The test ROM's flights had all of it (-curvc's k, ~100 at 2,048 cells round): the horizon close,
  things rising over it. O switches the editor between the two.
- L: the levels off (ring 0 alone, to 64 cells, no slide) or on, to see a level's glitches without moving.
- The sculpt brush goes down to radius 0: one vertex (the 6 triangles round it move: a height is a vertex's).
- The edits file has heights too: "h x z height" lines (the true ground), applied first, then their cells'
  light, then the material lines. The trees stand on the moved ground (`hgtg`), and the emulator's walkable
  map (`pass_build`, from the heights after the edits load) follows it. The editor doesn't show walkability.

**Flat water, measured (2026-11-10):** blocks (8 x 8 quads) all under the sea and one material, or level land
of one material, could be drawn as a fan of their 32 edge segments, not 128 triangles. The terrain's drawn
triangles in them: the start (forest) 0%; the east shore 8%; the volcano lake 21%; over the big lake 58%
(saving ~39% of the frame's triangles there); inland 0%; flying high 0%. Almost none beyond level 0: a
coarse block of open water nearly always has a shallow/deep gradient or a shore in it. The heaviest frames
(forests) gain nothing, so not done now.

**The player and the PC viewer (2026-11-09):**
- `tools/r3d_hxv.c`: a flight whose CGRAM has byte 254's bit 7 is a families clip: header +221 = 1,
  and 4 bytes after V2's runs (after the moon's 6; +218 counts both: 4 or 10): COLDATA's three
  writes ($20|r, $40|g, $80|b) and the brightness, from each frame's CGRAM; its replay checks they
  sit just before V0. A clip without them is byte-identical to the old packer's.
- `hxaudio/hx_fmv2.c` + `hxrt/fmv2.asm`, both loops (alone and under a game): `hx_fv2_fam` from
  +221, `hx_fv2_math` ($A142: CGWSEL $42, black outside colour window 1, which is window 1 now;
  CGADSUB $A1, subtract on BG1 and the backdrop) in place of the `F2_MATH` constant on the
  picture's lines; `F2_FAMREAD` at V2, `F2_FAMFLIP` at the flip: COLDATA, and a new brightness
  into ch7's 128 unblank bytes (rare: only when it changes) and the line-16 unblank. Two branches
  went long (the box read and the flip grew past 127 bytes). r3d_play, fmv_game, fs2_engine and
  c6_setup build; not yet run in the emulator or on the cart.
- `tools/vlc-hxv/hxv.c`: +221 subtracts BG3 (COLDATA where it's 0), then the brightness; a
  families clip's 4 bytes are never a subtitle box. Against the model's previews: 48 of 48 frames
  bit-exact, families and not.
- Clips: `build/sd/hx422/r3d_fam.hxv` (30 s, a day's cycle, -fam -sun -sprites -clouds) and
  `r3d_fam_ref.hxv` (the same flight in the old palette). r3d_play plays `r3d.hxv`: copy one over
  it to see it on the cart.

### The demo on the cart (John, 2026-11-11)

"I would like to work on getting a demo spun up on the fpga": interactive, with the week's look (the mesh, the
cliffs, the falls, the roofs, the far trees), on the cart. If it doesn't fit: the flow patterns go first, the
frame rate last. The route, each step run on the cart:
1. The current look in the back end (the raster, the resolve, the encode), on a fixed scene.
2. The world's data on the cart: a packer from the editor's world, the ARM streaming it from the SD card.
   (John, 2026-11-12: PSRAM for the whole world was looked at and dropped: the 2,048 world's mesh is ~21 MB in
   plain records, and a core reading PSRAM needs the 65816 wholly off it. It stays the SD card's stream into the
   SRAM, "to keep world size uninhibited".)
3. The front end in the core: a frame's triangles from that data (mesh tiles, cliffs, roofs, trees, clouds).
4. The world engine (the walk, the boundaries, the camera) behind the registers the emulator has.

Where it stood: the core's back end and its setup (steps 3a, 3b) are the 2026-11-08 look's; `-tridump` refused
the colour families and the sky's bodies; the fit 52-53 of 56 M9K.

**Step 1a, the specification (2026-11-11).** `emu/r3d_back.h` renders the colour families:
- The scene: R3T2, the .tri with the frame's tables after its header (2,304 B then; 2,624 B from step 1b, laid
  out as the core indexes them) (`r3d_ref -fam -skydith -nodusk
  -skytab -noflowpat -nosky -tridump`): a material's family, plain and flat (-flatground's land); its shade in
  16ths by its light (0-48), plain and flat (the night's rule and the gray mountains folded in); the waters' half
  shades; the families' dark colours (-skybg2's gray in red's slot); -farclean's distance; the sky's tables.
- The band keeps, a pixel: the material (4 bits), the light (6), the triangle's kind (2) and its fine bit, the
  shadow marks (2): 15 bits where it kept 10 (the two dithered levels). The encode resolves them: the shadow's
  cut of the light, the variant, the family, the shade to a half (a checkerboard) or by the 4 x 4 (fine), BG1's
  colour and BG3's shade. A material 15 pixel is the sky's (a cloud's sky-coloured part). Far snow and far
  cloud (a triangle with material 12 past -farclean) take the larger share, no dither.
- `-skytab` (the model, new): the curved, dithered sky from two tables a frame (the middle column's shade by
  row, 320; a column's rows further down, 120), not each pixel's own arctangent: one add a pixel in the core.
- `-noflowpat` (the model, new): no flow patterns: rivers, falls, lava and cliffs' faces are their materials'
  plain dither. The back end has none (the first thing to go, John).
- A sliver's blend plane steeper than the core's 32-bit fields is no plane (the model: the triangle's flat
  share): found walking into a forest on the mesh.
- Checked (`r3d_backcheck`, the records byte for byte, 40 frames each, the mesh, the reach 512): a circling
  flight by day and at midnight (10,073 triangles, 164 casters), the canyon with the tunnel and the bridge, a
  walk into a forest (11,686 triangles, the pines as triangles), the river's fall over the cliff, the volcano
  over a day: all pass. The four planted faults (a tie's order, the crease's rule, the sky's dither turned, the
  shadow's window) each fail. The old scenes (R3T1, with the setup's -v) pass as before.
- Not in it yet: the sky's bodies (the sun, the moon, the stars), the far trees' and the clouds' stamps and the
  trunks' columns (the flights above draw them as triangles), the sprite layer and the hero's silhouette, the
  setup's scene (.vtx) for the families.

**Step 1b, the core (2026-11-12).** `hx_3d_rast.v` draws the families; the fit closes; C7 shows still scenes.
- **The scene the core takes: R3F2** (and R3F1, its calls unnumbered: `r3d_ref -fam ... -tridump`'s .vtx): R3V2
  with the frame's tables after its header, 2,624 B, laid out as the core indexes them (no multiply, one lookup
  each): BG1's two colours (dark shades, bright shades) by variant and material, 32; the waters' half shades; the
  flat variant's materials; far snow's 1/z (a compare, where step 1a had a product); the sky's column offsets, 120,
  and its level in 16ths by row, 320 (the shade's lookup folded in); the shade in 16ths by variant, material and
  light, 2 x 16 x 64. The setup is the old one (the engine's program is unchanged, 422 words) but for a sliver.
- **Bands of 16 lines, twelve.** The pixel's state is 15 bits where the two dithered levels were 10, and the
  tables want 4 blocks: 32-line bands would have been 41 blocks for the raster where 53 of 56 were used. At 16
  lines: Z 8, the state 8, the encoded band 3, the tables 4. A call's bands: bits 0-7 in its byte 0, 8-11 in
  byte 7's low half (the kind, for measuring, moved to the high half). The geometry comes twelve times a frame.
- **A sliver's blend plane** (step 1a's rule, now one the core can do): no plane, the first corner's share,
  when a slope's numerator and 1/D are 46 bits or more together (the slope may be past 2^31: it is within a
  quarter of that or over). By the factors' lengths, so the multiplier keeps its 32 result bits: the first try
  looked at the whole 68-bit product and missed timing by 1.06 ns. The model, the specification, the engine's
  twin and the raster (R_PLN) have the same rule.
- **The resolve at the encode**, a pixel a clock, three clocks deep: the state and the column's sky offset; then
  the sky's level (row + offset) or the material's colours and its shade by its light (a shadow's cut first:
  4 + 6/16 of the rest); then BG1's colour and BG3's shade, by the 4 x 4 (fine, the sky) or to a half shade, a
  checkerboard. Material 15 and an empty pixel are the sky.
- **The record is the families' player's** (`r3b_pack_fam`, 34,820 B): 4 bytes after V2's runs, COLDATA's three
  writes and the brightness from CGRAM's words 126 and 127, the shared tiles and CGRAM after them. The core
  writes them itself; the emulator's scene path does the same.
- **Checked.** The six flights of step 1a again, 40 frames each, now three ways: the .tri against the record;
  the .vtx (R3F1) set up by the specification, its triangles the model's one for one, rendered with the band
  bits and without; the same through the engine's twin (`r3d_geocheck`, R3F2): all pass. Planted faults 1-6
  each fail on a flight that has what they break (the casters' need the circling flight, the cut's blend the
  canyon); 7, the guard band, is the random scenes' (`r3d_vtxgen ... fam`: random tables, snow, far snow on).
  The RTL's bench (`tb/hx_3d_rast_tb.v`: the real arbiter, the mixer and the mover competing): two random
  scenes of 2,000 calls and two of the canyon flight's frames, an even and an odd, each record byte for byte:
  PASS. The canyon's frames (3,252 and 3,092 calls) take 27.7 and 26.4 ms at the cart's bus timing (+cart).
  (iverilog runs it at ~10,000 clocks a second: ten minutes a frame; `+trace` shows where the core is.)
- **The fit** (seed 3): 13,793 LE (90%), 44 of 56 M9K, 40 multiplier elements, +0.133 ns at 96 MHz. Before
  (the same day, the old look): 13,052 LE (85%), 53 M9K, +0.055 ns. Memory is no longer the limit (12 blocks
  free: the stamps' and the sky bodies' room); logic is, at 90%.
- **On the cart: C7** (`snes/c7_look`, `hx422_c7.sfc`): six still scenes of the 2,048 world as the emulator
  draws it (`tools/r3d-look.ps1` makes `r3dlook0-5.vf2` and each one's picture, checking each against the
  model): the lake and the volcano by day, the volcano at midnight, the canyon's tunnel, the river's fall over
  the cliff, the volcano from above, the plain. A / RIGHT the next, LEFT the one before, START the counters and
  the render times. A scene must fit the bus above the ring, 243,712 B: 91-137 KB these; the circling flight's
  frames (315 KB) and the forest's (386 KB, its trees as triangles) don't, until the stamps. In the emulator the
  ROM's first record is the model's byte for byte (`HX422_R3DSHOT`: `scene0.frec`).
- Not in it yet, as step 1a: the sky's bodies, the stamps and the trunks' columns, the sprite layer and the
  silhouette, flow patterns.

**Step 2, the world's data: measured, and the packer (2026-11-12).** Where the world lives was looked at first.
- **PSRAM, dropped.** A core's read is the mover's: a 16-bit word in 8 clocks (83 ns), 24 MB/s, any address; the
  core's SRAM path is ~9 clocks a byte. But the 65816 must be wholly off PSRAM meanwhile (cycle stealing killed
  the CPU three ways, bringup.md T6), and the 2,048 world doesn't fit comfortably, 4,096 not at all. John: the
  SD card, "to keep world size uninhibited".
- **The SRAM's room.** The 3D core's mixer is the lite one: no one-shots (the sound records at $7E000 unused),
  and the overworld has no voice line (John: a chibi map, as FF7's and FF8's). The music's head and ring, 80 KB
  each, the frame ring to $44200; the world has $44800 up: 243,712 B (238 KB). And the head goes (John: "I'm
  fine for limited overworld audio. The 2d core will retain more"): 325,632 B (318 KB) for the world, once the
  music's ring and the frame ring sit below it. And the ring shorter (John: it was sized for three streams
  at once; the stalls planned for are 100 ms, "maybe 250 ms"): 44 KB (255 ms of 44.1 kHz stereo) where it was
  80, the world's room 364,032 B (355 KB). Its cover then: a 100 ms stall, a refill's fifth (50 ms) and
  whatever of the world's read is ahead of it on the card, so the world is read in small pieces (8 KB: ~10
  ms). Not measured on the cart.
- **The overworld's music at the DAC's rate, not converted in the core (2026-11-13).** The 3D core's music
  is one stereo 16-bit stream; the mixer plays it at a step from the file's rate (`hx_rate_step`: 46,875 Hz
  gives exactly 65,536, one sample a frame, so no conversion happens in the mixer). `tools/wav-rate.c` makes
  that file offline, from a 44.1 kHz WAV (`tools/music-wav.ps1` makes it from an MP3): a 256-tap Kaiser
  sinc, 625 phases, 21 kHz cutoff, loops rescaled, no dither. Its check on a test file (tones at 1 to 20 kHz,
  a loop): the header and the loop's frames are right, and the tones come through within the 16-bit rounding
  (about 87 to 88 dB SNR at this level). Cost: a file 6.3% bigger (187.5 KB/s, against 176.4). Not on the
  cart; the overworld's own file hasn't been chosen.
- **The mixer's voice path stripped from the 3D core (2026-11-13).** `hx_pcm.v` replaces `hx_mix.v` in the
  3D build only (`main.v`, under `HX_CORE3D`; `build-fpga -Core3D` adds the file). It is one stereo 16-bit
  stream from a ring on the second bus at the DAC's rate: the frame tick takes the frame fetched after the
  last tick, and the reader fetches the next (four byte reads). No voices, sound records, effects, steering,
  resampling or lane 1. The ring is the mixer's lane 0 as the ARM keeps it (the write index over SPI, the read
  index back). Registers, the mixer's addresses where the audio library touches them: `$3C99` bit 0 enable
  (the DAC's mix_en; the library's start-up sets it), `$3C9A-B` master (256 = 1.0), `$3CA0-2` write index,
  `$3CA3-5` read index, `$3CA6` underruns; new: `$3CE0-2` ring base, `$3CE3-5` size in frames.
  The bench (`tb/hx_pcm_tb.v`, PASS): 56 frames played in order, a stall shows as four silent ticks equal to
  the underrun count, a disable silences at once, a re-enable starts from frame 0. Found by the bench and mended:
  the read-back multiplexer had been dropped in a rewrite. The 2D build is unchanged (its instance and the
  mixer are as they were).
  **Not done in the 3D programs:** the 65816's music calls (`hx_music_*`, the voice records) address the
  mixer's voices, which the 3D core no longer has: the 3D world's music needs calls for the ring's base and
  size, the enable and the master, and the ARM's ring base must agree with `$3CE0`. The start-up still runs
- **The front end, stage 1: the frame's setup (2026-11-13).** `hx_3d_setup.v`: the three levels' thresholds
  (whole square roots, `r3f_levels`) and slopes (a division), once a frame, and on request a tile's level or its
  large tile's far test (`r3f_level`, `r3f_bigfar`). One state machine runs the frame and the queries; the
  square root and the division are its states (one step a clock). `r3d_setupdump.c` writes the specification's
  vectors; `tb/hx_3d_setup_tb.v` checks them (PASS on three flights: 8,728 + 6,546 + 204 checks; all four levels
  and 980 far large tiles). Found by Quartus and fixed: two registers driven from two blocks (a simulator
  accepts it, the hardware would not), and a race on the squared altitude. **Size: 1,682 LE, 853 registers, 28
  multiplier elements, no block memory** (`quartus_map` alone, the target device). The first version was 3,293 LE
  at 40 bits throughout with four copies of the tile logic: narrowed to 24 bits (40 for the squares only) and one
  shared query datapath. That is more than the 1,040 LE the front end's machine was given in these notes, and
  about half of what the core has free (3,266 LE); the whole front end (the tree walk, the map, the tile decode,
  the transform) isn't sized yet. Next: the tree walk, which takes its spheres from the second engine (its
  sphere program needs moving into the core's microcode and an output for its result) and a 4-bit map of the
  tiles (about 3 M9K).
  (it checks the core's revision and signature, not the mixer). **Trial fit** (`build-fpga -Core3D -Ge2 -Seed 2`, the trial output, not the real core): 12,142 LE (79%, was 13,955), 50 of 56 M9K (was 54), 43 multiplier elements, timing +0.141 ns at 96 MHz (the mixer's four blocks and its ~2,300 LE are gone).
- **The packer: `-tinpack`, `-tinpackfile F`** (`fpga/hx422_3d/ref/tinpack.c`, its head has the format). A tile
  at a level is one blob, a bit stream: its vertices once (x, z in whole cells, 5 bits each, or 16ths of a
  cell, 9; the height in quarters over the tile's least, in the bits the tile's range takes; the slide's end
  as a difference, in the bits the tile's largest takes; the grass's shade, the low ground's two shares and the
  hot share, 4 bits each, their slides' ends as differences, only in a tile that has them), a palette of its triangles' materials and lights,
  its triangles (three indices and a palette entry, as many bits as the tile's counts take; by block with each
  block's box at levels 0-1), the falls' and cliff faces' triangles' extras. The skirts' segments aren't stored
  (an edge along the tile's side). The file: "R3W1", a directory (8 B a tile at a level: its place, length,
  least and most height), the blobs. `-tinpack` unpacks every tile in place, so the pictures are the packed
  world's.
- **Checked.** Unpacked against the original, every tile: the triangles' values and the segments' counts the
  same; a corner moved at most 0.03 cells, 0.125 units. Five 8-frame flights (the circling one, the tunnel,
  the cliff and its fall, 110 cells up, the forest's walk), packed against not: 63-213 pixels of 46,080 change
  a frame on average, the worst frame 459; holes the same (0; the tunnel's 46 both ways).
- **The sizes, real** (the 2,048 world, 16-cell tiles): 7.84, 3.19, 1.28, 0.60 MB the levels, 12.9 MB; 7.2-8.4 B
  a triangle all told (the vertices nearly half; a triangle ~23 bits). A level-0 tile: mean 478 B, 99% under
  1,308, the most 2,313. (The first format, every field at its full width: 14.5 MB; the widths by the tile
  took 11% off, the records byte for byte the same.) The estimate before it was 12 MB.
- **A streamed window** (a tile held from 16 cells before it is drawn at a level; 6 B a held tile for its
  entry; six flights): at boost (30 cells a second) 35-49 KB/s, the worst second 94 KB (the FMV's stream is
  ~700). Held at most: reach 256, 215-279 KB; reach 512, 359-426 KB; 100 cells up with no level 0 (not the
  model's rule yet), 147-169 and 291-308 KB. Against 318: all but walking at reach 512.
- **64-cell tiles** (`-DTIN_T=64 -DTIN_MAXP=16384`, a measurement's build, the first format): the far level
  halves (0.35 MB where it was 0.71; 109 KB held at reach 512 where the 16-cell tiles' was 181), its picture from 110 up 3-5% of pixels off; the fine
  levels grow (a window rounds out to whole tiles). So: 16-cell tiles near, 64 far.
- **The two rules in the model** (John, 2026-11-12: "put the two rules into the model"; both off by default,
  the records then byte for byte as before):
  - `-tinbig`: the last level on 64-cell tiles (TIN_TF; its blocks 32 cells). A large tile is drawn when every
    16-cell tile under it is the last level's by its distance; till then those are drawn at the level before
    it, slid all the way (on the last level's surface already: no step at the switch). A large tile's skirt
    segment looks at the 16-cell tile across it. An edit makes the large tiles over it again and re-aims the
    level before them. The level: 31 K vertices and 48 K triangles (97 K and 75 K on 16-cell tiles); packed
    0.32 MB (0.60). The pictures: walking and the circling flight the same pixel for pixel; 110 up, 92 pixels
    of 46,080; holes as before. And fewer far triangles: the frames 16-25% shorter in the model's clocks (the
    circling flight 26.2 -> 21.8 ms).
  - `-tinalt`: the reach and the levels by the camera's height over the ground. The reach 256 to 16 cells up,
    -tinfar's by 96 (the world's fall with it); a tile's level and a vertex's slide by the distance with the
    height in it, so 100 up nothing is the finest level's. Walking: 21-72 pixels a frame off. 110 up: 5% (the
    near ground a level coarser: the lava's stream loses its glow's dither lower down, the sand's edges move);
    a climb from 16 to 140: 4 frames of 40 with a hole where 2 had one. The frames shorter again (110 up 20.3
    -> 13.1 ms with both).
  - Held then (`-tinbig -tinalt -tinpack`, the same flights, 16-cell margin): walking 225-291 KB; 50 up
    (reach 364) 254-320; 100 up (reach 512) 254-289; 150 up 189-222. Against the 355 KB: all fit, the least
    spare 35 KB (50 up, the densest row). Streamed at boost 11-37 KB/s, the worst second 74 KB.
- **The window's heap** (`-tinpack`'s report, 2026-11-12): the blobs kept as a stream's manager would, best fit,
  the free blocks joined, nothing moved; with it wandering flights (the heading drifting, a turn back every
  minute, the height rising and falling), 10 minutes each. The heap reaches 1-12% past the bytes held (the
  worst where the height keeps changing). With the table (6 B a held tile, 8-13 KB): the straight flights
  192-333 KB; wandering on foot 275; at boost 16 up 323; 16-150 up 336 and 340; 16-60 up 355: all of the 355
  KB, nothing spare. On 32-cell far tiles (`-DTIN_TF=32`) the last three 329, 349, 344: no better to speak of.
  What's left to take, none of it the look's: the triangles as strips (they are 40% of level 0), the heap's
  gaps (the levels apart, or a tidy-up read again from the card), the frame ring's slots at the record's
  34,820 B where they are the file's 38,400 (10 KB), the margin a tile is held by (16 cells).
- **The triangles as strips** (John, 2026-11-12: "do strips and the tight frame slots, then pack the trees"): a
  triangle is its three corners, or one corner and the triangle before's edge turned (2 bits say which of its
  three); the packer orders a group's triangles so (greedy: the next one across an edge of the last) and turns
  a triangle's corners to fit; a bit says the palette entry is the one before's. 80% of the triangles are given
  by one corner. The world 12.7 -> 11.2 MB (level 0 7.84 -> 6.69). Every triangle is found again in the
  unpacked tile (as sets: the order and the turn are the packer's); the pictures against the first format's: 0-2
  pixels a frame (a triangle's first corner is another). The wandering flights' worst 355 -> 322 KB.
- **The frame ring's slots, tried and not kept.** A slot is the file's 38,400 B where a record is 34,820: 10 KB
  over three. The player's stride and the emulator's follow a constant (the generator's bench and C7 in the
  emulator passed with either), but the core's doesn't fit: SLOT 34,820 missed timing on seeds 1-3 (-0.23 ns
  the best), 35,840 on seeds 1-6 (-0.06 the best; and 14,100-14,216 LE where 38,400 has 13,793). Back to
  38,400: 13,793 LE, +0.133 ns, seed 3, as before. For when the core has LE to spare.
- **The pines packed** (`tin_pack_pines`): a pine is its cell's (its place in it, height, turn, rank: the cell's
  hashes); the cart holds which cells have one, a pine's ground (the cell's, in the bits the tile's range
  takes), its edge (2 bits) and its forest's height (a bit, if the tile has both). Three levels a 16-cell tile,
  as the thinning goes ((PINE_DENSE / r)^2 by rank): all (to 2 PINE_DENSE), rank under a quarter (to 4), under
  a sixteenth. A tile's cells as 256 bits or 8 bits a pine, the less. The 2,048 world: 599,769 pines, 0.64 MB
  (1.07 B a pine), 0.24, 0.08; read back, the same pines. Held, with the emulator's forests (-piner 480
  -pinedense 80: every pine to 160 cells): 40-105 KB of pines; the heap with the table then 254-349 KB on foot
  and low, 281-411 from 50 up: past the 355 KB on the densest flights (376-411). The pines' ground is most
  of a pine's byte. Not packed: the low woods (5,241 cells), and the ground a pine stands on at the mesh's
  other levels (the model takes the drawn mesh's).
- **Clusters of trees by a brush, measured** (John, 2026-11-12: "a coordinate that indicated a tree cluster of a
  certain brush size goes here ... in addition to individual trees"). As aligned squares (2-16 cells, all inner
  pines, their grounds within 2 units of the plane through the square's corners: four grounds for the lot), the
  rest single: 0.64 -> 0.42 MB, 59% of the pines in squares, nearly all of 2 and 4 cells (no 16, 127 of 8). A
  pine's place is 2 bits already; its byte is its ground (4 bits) and its edge (2), and these forests are ragged
  (a third of the pines within 3 cells of an edge) on ground no plane fits for 8 cells. And a square has no
  thinned levels: held on foot 29-60 KB (40-74), from the air 84-165 (58-106). The turn and the rest are the
  cell's hashes, so a cluster's trees are the list's; two clusters over a cell give the one tree twice. It
  would pay with forests made of strokes in the editor (the edge from the stroke's rim, the ground a plane or
  the mesh's): another forest, not another packing. John: "keep as is and continue".
- **The pines by the height** (`-tinalt` now does this too): every pine to -pinedense's reach 16 up, to half of
  it by 60 up (`pine_dense_at`), the levels' reaches with it. Over a forest, off against on: 16 up 23 pixels of
  46,080, 60 up 2,597, 110 up 4,117 (the forest's shape the same, its texture a little lighter). Held then:
  the straight flights 203-356 KB; wandering on foot 323, at boost 16 up 349; with the height changing 356-392
  (the pines 56-76 KB, the table 17-20, the heap's gaps up to 19): still up to 37 KB past the 355.
  (And the frames over a forest, the model's clocks, the pines as triangles to 480 cells: 59-61 ms off, 40-52 on.)
- **The table shorter** (John, 2026-11-12: "as long as the smaller table won't affect performance"): a tile's
  pines' blob is 3 B more in the tile's own entry (a place; their box is the tile's, a pine taller; their level
  2 bits of the tile's level byte) where it was an entry of 6. A pass walks the table, so shorter is fewer
  reads, and the pines were culled by the tile already. The table 13-15 KB (17-20); the flights 200-353 KB, the
  height changing 363, 370, 388. (The walk itself is the cost to mind in step 3: ~3,000 entries read each of
  the 12 passes is ~200 KB a frame, as much as the geometry; a tile's bands kept on the chip from the first
  pass, 12 bits a tile, would save eleven of them.)
- **The heap tidied** (measured; not kept in the code, the window retired the same day): while the heap ends more than 4 KB past
  the bytes in it, the blob at its top is read again from the card into the smallest gap below that holds it
  and its entry turned to the new place: no blob is ever away. 2 KB a frame at most: 5-9 KB/s more read at
  boost, under 1 on foot. It takes the height-changing flights' 363, 370, 388 KB to 358, 369, 378: little,
  because the gaps weren't the most of it: the bytes held were (345-352 KB of the 355).
- **The reach later** (measured, `-tinreach 40 110` where the rule has 16 and 96; not kept in the code either): the most was held at a mid height,
  the long reach's far tiles and the low camera's fine ones together. With the reach 256 to 40 cells up and
  -tinfar's by 110: every flight 201-349 KB (the height-changing ones 344, 345, 349; the densest on foot and
  low 341-345): inside the 355, 6 KB the least to spare. The pictures at 50, 70 and 90 up, two views each: not
  a pixel different from the earlier rule's (what the longer reach added there was behind the world's curve).
- **Back to PSRAM (John, 2026-11-12).** "This is getting convoluted. Let's explore packing the world in psram
  again", then: bulk loads from the SD card to PSRAM have electrical trouble, so nothing streams: **up to 12 MB
  of PSRAM is the world map's, always resident; 2 MB the loaded zone; 2 MB the game's logic and fast RAM; the
  overworld's code runs from work RAM.** The packed 2,048 world is 12.65 MB (12.06 MiB: the tiles 11.17, their
  directory 0.40, the pines' three levels 0.96 and their directory 0.12), in 256-cell regions 193 KB a region,
  309 the most. So it is 70 KB over as packed, before the pass map (~0.26 MB), the roofs and the rest: to come
  off: the pines' two thinned levels (0.40 MB with their directory: the core reads a tile's pines and thins by
  the rank's hash), the directory's entry 8 -> 6 B (0.13), then the finest level's error if more is wanted.
  The streamed window's work above (the heap, the table, the tidying, the reach and the pines by the height as
  memory's rules) is then not needed; the packer, the strips, the pines' blobs and the 64-cell far level are.
  Open: a core reading PSRAM with a program running from WRAM (interrupts, DMA) has not been on the cart.
- **The image in PSRAM: "R3W2"** (`tin_pack_image`; `-tinpackfile F` writes it). 16 B of head; the directory: 5 B
  a tile at a level (its blob's place, 3 B from the image's start; its least and most heights), the levels in
  turn, then 3 B a 16-cell tile for its pines' place, then the image's end; the blobs in the directory's order,
  so a blob's length is to the next entry's place. The pines' two thinned levels are gone (John: "sure drop the
  thinn pine levels"): the core thins a tile's pines by the rank's hash. The packer reads the image back through
  the directory alone: every blob where it says. The window's simulation (the heap, the flights) is out of
  tinpack.c (842efc8 has it).
- **The levels' errors: 2, 4, 8, 16** (`-tinerr`; they were 1, 2.5, 6, 14. John, 2026-11-12: "Could we have a
  polygon detail reduction farther on the final output? We are using a lot of raw polys for even a playstation
  era game", then, the three rendered: "error 2 is fine"). Six views, the errors 1 / 2 / 3 (3, 6, 12, 24):
  the image 11.55 / 9.05 / 8.14 MiB (of the 12: 0.46 / 3.0 / 4.0 MB to spare); level 0's triangles 1,086 K /
  708 K / 607 K; drawn a frame 4,574-10,139 / 3,895-9,073 / 3,565-8,710; the model's clocks 5-7% and 8-11%
  fewer. Against error 1, pixels of 46,080: on foot 476-1,099 and 737-1,429; close under the volcano 4,218
  and 4,437 (the lava stream's outline and glow); 60 and 110 up 1,762-2,100 and 2,223-2,399. With 2 the
  flights' holes as before (0; the climb's 2).
- **The walking data in the image** (`w3d_pack_walk`, w3d.c; the image's head is 32 B now, the place and the
  bytes at 16 and 20): the pass map, 2 B a 2 x 2-cell block as the world engine reads it (the block's height,
  255 a wall; walk, land, and dry-under-170 for the boundaries' rule), 1,024 x 1,024 blocks: 2.10 MB (the 0.26
  guessed above was 2 bits a block, not 2 B); then, where boundaries are drawn, their tiles' lists (3 B a
  tile's start, 2 B an entry) and segments (8 B: the ends in 16ths, a one-way bit). A place's zone ring is the
  game's, written at run time: not the image's. The 2,048 world with the errors at 2: **11,584,745 B, 11.05
  MiB, 975 KB of the 12 to spare**; read back, nothing wrong; the pictures as without it.
- **The pieces made from a few numbers, baked** (John, 2026-11-12: "continue as proposed"; `tin_pack_props`,
  `props_draw`, tinpack.c has the record). The cliffs' lips, the roofs, the falls' volume and the mist are made
  once at the pack (no culling, the clock at 0), their triangle() calls caught with their corners' places in
  the world (transform_q's arguments, kept in the vertex) and the state they were drawn in, filed by the
  16-cell tile under each one's middle: a blob a tile, 12 B of head (the count, its heights, its box) and 48 B a
  triangle; a second 3 B directory in the image. `-tinpack` draws them from the blobs, a tile's box tested, a
  piece in turn. Against the same pieces made each frame (PK_LIVEPROPS, a test), 8 frames each, the records
  byte for byte: the tunnel and the bridge (612 roof triangles, 29 KB) the same; an overhanging cliff (772
  lip triangles and the mist, 37 KB) the same; the mist alone the same (its pattern steps with the clock as
  it did). The fall's volume, baked still at first, stood where the model's wavered (30 pixels a frame, 66 at
  most); John: "I would prefer dynamic". So the waver is a rule the core can run (`wv_vertex`, r3d_ref.c): a
  side's corner lies at its still place plus its sway (x, z, height: where a unit of the wave would put it,
  less where it is) times S = sin(a - 9 t) + 0.55 sin(b - 15 t), a and b the corner's phases in 256ths of a
  turn, t the frame: two sines of the core's table and three multiplies a corner. The model's own fall is made
  by the same rule now (it was the wave inside the line's lookup, 0.22 and 0.374 radians a frame: 0-4 pixels
  of 46,080 from it), and a swaying triangle's record carries the three corners' sways and phases, 24 B more.
  Baked against made each frame, 16 frames: a fall (240 triangles), a fall off an overhang with its lip (440
  and 756), the tunnel: the records byte for byte the same. A cliff's faces in a large tile: the head's
  count of special triangles 8 -> 14 bits (384 in one along the canyon).
  The image with a cliff, its fall and mist: 11.13 MiB; with the tunnel: 11.17.
- **The lava's fringe in the pack**: a triangle by the lava (tin_gather's rule, from the field) is a special,
  fl 7, its three bytes the crust's share at each corner (x 16); the draw takes them from the triangle. 763
  triangles in this world; the pictures from the pack against from the field: 1-4 pixels of 46,080.
- **The low woods in the image** (John, 2026-11-12, shown a low wood as it is and as pines: "keep both. Some
  variety is good"; `-woodpines` stays an option, off).
  - Their bodies (`tin_pack_domes`, `domes_draw`): made once, whole, caught as the baked pieces are, but kept
    as a mesh a tile (the states, the vertices once at 9 B, a triangle 4 or 7 B): 6,168 cells' pieces, 45,746
    triangles on 34,280 vertices in 333 tiles, 597 KB (13.4 B a triangle; 2.2 MB as 48 B records). `-tinpack`
    draws them from it, at any distance the ground is drawn to: the model made them within 96 cells only,
    rising over the last 20. Against the model's with its reach let out (`-forestr 2000,1`), three views, one
    at another hour: the records byte for byte the same.
  - Their little trees: a third kind in a tile's pines' blob (a middling pine, a tall one, a low wood's tree:
    2 bits each where a tile has more than one): 1,373 of them.
  - The image, this world: **12,308,574 B, 11.74 MiB; 268 KB of the 12 to spare.** What could come back if
    the editor's cliffs and roofs want it: the pass map plain at 2.10 MB, the domes' vertices.
  - John, 2026-11-12: "We can go up to 14 megabytes if necessary. I can rework memory for some things." So 12
    stays the aim and 14 MiB the most: 2.3 MB to spare against it (the packer reports both).
- **A river's flowing material in the pack.** A running river's triangle is drawn in its flowing material (its
  own and the other water, streaked), which the draw took from the flow map each frame, and only where the
  camera could tell the flow's way on the screen. Now whether a cell runs is the world's alone (`flow_runs`,
  flow_cell's part without the camera), the material goes by it, and the packer says it once in the triangle's
  material: 473 triangles on the cliff's river. The records, three flights of 8 frames: the same.
  The flow's way and speed (the patterns) are not carried: the flow patterns are the first thing dropped.
- **What the draw from the pack still takes from the model, for step 3 to settle:** a pine's ground at the
  mesh's level and the next (tree_ground: the model reads the drawn mesh under each pine and slides it as the
  mesh slides); the clouds, the sky, the places and the hero (the frame's own things, not the world's).
- **W1, the cart's test of the plan's one unproven part** (`snes/w1_wram`, `hx422_w1.sfc`). **Passed on the cart,
  2026-11-12: ALL OK** (John): a program in work RAM runs while a core reads PSRAM without a pause.
  A core's PSRAM read was proven with the 65816 parked in a 40-byte loop for a move's few hundred microseconds
  (MV1), and sharing the bus with a 65816 running from PSRAM kills it (T6). The world in PSRAM wants the third
  thing: a program in work RAM running frames for as long as the overworld is up, while PSRAM is read without
  a pause. W1 is that with the mover standing in for the 3D core's reader, on the game's own core: a frame
  loop in work RAM (its own assembly, `extra.asm`: build-rom takes a project's now) waits for the vblank's
  handler (block RAM; its OAM DMA from work RAM), reads the pad, writes the backdrop, and starts the mover
  again the moment a move ends (32 KB of a pattern, PSRAM to the SRAM), for 18,000 frames, 5 minutes. Then,
  back in ROM: the frames counted, the moves started, the core's clock against the frames', the pattern in
  PSRAM read back, the copy's checksum (a -BringUp core's), all to the screen and to `w1res.bin`. In the
  emulator: 18,000 frames, 117,906 moves, 299.5 s by both clocks, PSRAM right, ALL OK (it has no electrical
  truth to tell: the cart's run is the test).

**Step 3a, the front end's rules in whole numbers (2026-11-12, begun).** The front end reads the image and makes
the calls the geometry engine takes; its specification comes first (emu/r3d_front.h, to be written), checked
against the model drawing from the pack. So the model's draw from the pack runs rules the core can:
- **The levels and the slide** (`tin_frame`, `tin_level`, `tin_kq`): distances in 256ths of a cell from the
  rings' centre, the larger of x's and z's. The camera's height comes in once a frame: a level's three distances
  (where its tiles give way, where its slide starts, where it ends) are each the root of its square less the
  height's, so no vertex needs a root, and the slide runs evenly between the two on the ground: k in 256ths =
  ((d - lo) x rw) >> 16, rw = 2^24 / (hi - lo), 256 from hi on. On the ground they are the distances as they
  were. (-tinalt's rule was the distance with the height in it at every vertex: a root each.) The reach by the
  height: whole numbers too.
- **The heights and the grass** need nothing more: a quarter-unit height and its difference, a 16th and its
  difference, times a k in 256ths, are exact as the model computes them.
- **The hot share** (`tin_qhot`): 15ths x 256 slid, x 4369 >> 12 (x 16 / 15). **The low ground's band**
  (`tin_qlow`): sand and forest floor in 15ths x 256, grass the rest; the other kind with the most at any
  corner (past 115: 0.03) blended in, its part of the two a corner by a 512-entry table of 65536 / d.
- With them, the pack's pictures against the floating rules': 0-5 pixels of 46,080 a frame (four flights of 8
  frames); holes 0. The model's own tiles (no pack, on the ground): byte for byte as before. A climb with
  -tinalt: 6 frames of 40 with a hole (4 by the old rule, 2 without it): to look at.
- **The front end's specification, the ground: `emu/r3d_front.h`** (2026-11-12). From the image's bytes and a
  frame's givens it makes the ground's calls, the .vtx's 41 B records: the levels' distances; the tiles in reach
  at their levels, the large last tiles; a blob read (the vertices and their slide, the strip's codes, the
  palette, the specials); a triangle's material and its corners' shares by its kind; the flat ground's light;
  the skirts (an edge along a tile's side, hung where the neighbour is drawn finer); each corner into camera
  space with the world's curve and fall. No culling yet: every tile in reach.
  - The model gives the check its frames: `-frontdump` writes `<frame>.fin`, the camera and the rest of what
    the front end is given (192 B) and the ground's calls as the model's draw from the pack makes them.
  - `r3d_frontcheck world.r3w dir N`: the front end's calls must be the model's, in order, byte for byte.
    Seven flights: the circling one (4 frames, 115,431 calls), a cliff with an overhang, its fall and river
    (8, 240,516), close under the volcano (8), the forest's walk (8), a climb from 16 to 140 cells with
    -tinalt (40, 793,742), the canyon's tunnel (8), and one across the world's seam (8): all the same.
    Planted faults, each caught: the slide a 256th off, a strip's code's corners turned, the flat ground's
    light left out, the skirts' drop a unit less. (The sea's remap changes no triangle in these worlds: a sea
    triangle's material is water already; it is the model's rule, unexercised.)
  - For it the model's draw from the pack no longer asks the model's own maps: the lava's fringe is the pack's
    (fl 7) alone, and a river's material the triangle's (the flow's way, the patterns', is not set there). The
    records as before (two flights of 8).
- **The baked pieces and the low woods' bodies in the specification** (2026-11-12). `r3f_pieces`: a tile's
  records, a piece in turn (the lips, the roofs, the falls' volume, the mist), each with the state it was
  made in; the mist's pattern steps with the frame. `r3f_domes`: a tile's mesh, its vertices once. The .fin
  carries the model's calls for all three parts and the frame's number.
  - **The sway in whole numbers** (the model's `wv_vertex` and the specification's the same): the sine table's
    entries (Q14, every fourth: a 256th of a turn), S = s1 + (s2 x 9011 >> 14), a sway x S + 8192 >> 14.
  - The check: a cliff with an overhang, its fall and mist (16 frames, 819,332 calls: 1,220 of a frame's
    51,089 the pieces', 19,831 the bodies'), the canyon's tunnel (8, 409,216), a low wood close by (4), the
    circling flight (4), a climb with -tinalt (20, 709,306): the same, byte for byte. Faults 5 (the sway's
    second sine at the first's rate) and 6 (a body's shadow flag dropped) caught, with the first four.
  - A third and more of a frame's calls before any culling are the low woods' bodies'.
- **The culling by band in the specification** (2026-11-12; `r3f_box_out`, the model's box_out, whole numbers
  already: a box's eight corners against the near plane, the screen's sides and a band's first and last rows).
  A tile's box (the directory's heights), a block's of its triangles (the blob's), a tile's pieces' and its
  bodies' blobs' boxes; the skirts go with their tile. The .fin carries, after the calls for every tile in
  reach, the model's calls for each of the 12 bands of 16 lines with its culling on.
  - The check, all of a frame and each band, byte for byte: the cliff with its overhang and fall (8 frames),
    the tunnel (8), a low wood (4), the circling flight (8), a climb with -tinalt (20): 3.36 M calls, the same.
    Fault 7 (a band's first row 4 lines high: too little culled) caught, with the six before.
  - What the culling leaves: a frame's 43-51 K calls with every tile in reach are 21-33 K over its 12 bands
    together (1,700-2,800 a band): each still to be transformed and most then turned away (behind, facing
    away, off the band). That count against the engine's time a call is step 3's question for the hardware.
- **The pines, stage 1: drawn from the pack's blobs** (2026-11-12; `pines_draw`, tinpack.c). With -tinpack the
  model takes the pines and the low woods' trees a tile at a time from their blobs (a tile within the reach,
  its box culled: level 0's heights 24 under to the tallest tip over), each still made by the model's own
  generator, in floating point. Three flights (the forest's walk, a low wood, the circling one) against the
  model's walk over the cells: the records the same.
  To come: (2) the ground a pine stands on, for the core (the model reads the drawn mesh under each: no core
  can; a coarse grid of each level's surface a tile is the plan); (3) the generator in whole numbers (its
  jitter, width, turn, faces' lights, the trunk's and the reach's fades, the thinning); (4) the specification
  and its check.
  The model's clocks with the emulator's forests, the pines as triangles to 480 cells: 59 ms the forest's
  walk as the model walks it, 73 from the blobs (a 16-cell tile's blob is read whole where the model counted
  an 8-cell block's): over the 50 either way. The far pines as stamps are what brings it under (step 1's
  leftover: the back end has none yet).
- **The pines, stage 2: the ground a pine stands on** (2026-11-12; `pk_tree_ground`, r3d_ref.c). The model found
  the drawn mesh's triangle under each pine, at its level and the next, and slid between them as the mesh
  does. The core's rule: at level 0 the pine's own ground (the blob's, now level 0's surface at its cell's
  middle, not the cell's height); at levels 1-3 the level's surface as a 5 x 5 grid of the tile (every fourth
  cell's corner, a byte each: 75 B after the tile's pines), read between four corners at the cell's middle
  (weights in eighths); the two levels' by the slide's k, whole numbers. Against the pines on the drawn mesh,
  three flights of 6 frames: 94-203 pixels of 46,080 a frame, no trunk seen off the ground
  (build3d_pine_ground_mesh_vs_grid.png); holes 0. The pines' blobs 0.64 -> 1.01 MB; the image 12.09 MiB
  (92 KB past the 12, of the 14 it may have).
- **The pines, stage 3: the generator in whole numbers** (2026-11-12; `pine_frame`, `pine_q`, r3d_ref.c, whose
  head has the rule). A frame's numbers first: the reaches in 16ths of a cell, the kinds' heights, the lights
  as tables (a trunk's four faces; a crown's by its kind, its turn of 8 and the face, at the kind's usual
  shape: the model lit each face by its own slope, under a tree's own offset of +-3), the thinning's
  constants. A tree: its distance (a root), its cell's hashes (the jitter +-64/256 of a cell, the height's
  and width's 0..255, its rank, its turn, its light's offset by 3 bits where it was a remainder of 7), the
  fade and the thinning (rank x r^2 against 1024 D^2: no division a tree), its tip and trunk, its half width,
  the trunk a square post, the crown's square turned by the sine table. PK_FLOATPINES: the model's own
  generator, to compare. Against it: 466-3,517 pixels of 46,080 a frame (the forest's walk 7.5%: every face's
  light is a table's now), the triangles within 0.5%, holes 0. John, shown the two side by side: "looks good".
- **The pines, stage 4: in the specification** (`r3f_pines`, emu/r3d_front.h): a tile's blob (which cells, a
  pine's ground, edge, kind; the grids), a tile within the reach and its box, a tree by the same rule, its
  own box culled. The .fin's head is 512 B now and carries the pines' numbers and tables; its calls have the
  pines' after the bodies', for all of a frame and each band.
  - `r3d_frontcheck`, all four parts, a frame's and each band's, byte for byte: the forest's walk (6 frames),
    the circling flight (4), a low wood (3), over the forest from 60 up at dusk (3), a climb with -tinalt
    (10), the cliff with its overhang and fall (6): 7.9 M calls, the same. Fault 8 (a pine's own light offset
    left out) caught, with the seven before.
  - **What the pines are of a frame:** with the emulator's forests (every pine to 80 cells, thinned to 480)
    142-146 K of a frame's 186-208 K calls with every tile in reach; the 12 bands together 76-137 K where the
    ground, the pieces and the bodies were 21-33 K. As triangles the pines are four times the rest: the far
    ones as stamps, next.
- **The far pines as stamps, in whole numbers** (2026-11-12; `pine_stamp`, r3d_ref.c, whose head has the rule;
  -treestamp D with -tinpack). The prototype caught a tree's triangles and measured them; the rule the core
  can run takes three points up the tree's middle (its tip, its crown's foot, its trunk's foot) into camera
  space and onto the screen: the crown's height in pixels (1-16, else triangles), the width's stamp by the
  half width over the height (three compares), the view down by the ray's fall over its run, the quarter turn
  by a quadrant, the lights from the pines' tables with the haze, the trunk's columns from its foot. The set
  is scaled by the tip to the crown's foot (106 stamps, 4,199 B at 4 bits; 16-42 of them used in a flight).
  - Against the pines as triangles (D 32; changed pixels of 46,080 a frame): the forest's walk 972, circling
    847 (worst 2,240), from 60 up 1,746; holes 0 (build3d_pines_triangles_vs_stamps.png). A far wood's
    edge loses its line of trunks (a crown under 5 pixels has none).
  - **The model's clock was counting a scan the pack has no use for** (256 B for every 8-cell block of forest
    in sight, the cells the model's own generator reads): 30 ms of a forest's frame. Without it, the pines as
    triangles / as stamps past 32 / past 20, ms a frame of the 50: walking 44.9 / 39.1 / 38.2, circling 40.5
    (worst 45.1) / 35.5 (40.4) / 34.7 (38.4), from 60 up 43.8 / 36.9 / 36.9. A frame's triangles 106 K ->
    44 K (drawn 33.5 K -> 12.8 K), 9.3 K stamps. What is left is the reading: 430-450 KB a frame, 22 ms at the
    clock's 5 clocks a byte (PSRAM: 4).
  - Not yet: the stamps in the specification (a call's record, the back end's draw, the front end's rule), the
    core's.
  - Parked there (John, 2026-11-12: "park the stamps and continue with the psram reader"): the forests fit
    without them.
- **Step 3b's first part: the world reader** (2026-11-12; `hx_3d_wrd.v`, its bench `tb/hx_3d_wrd_tb.v`). The
  image in PSRAM as the front end reads it: a place sought (any byte), then fields of 1-16 bits taken in turn,
  the low bit first (r3f_get), or on to the next whole byte. The PSRAM side is the mover's (a word an access
  in the MCU's free cycles; the SD DMA's seizure read again). It holds four bytes and a word read ahead and
  reads on while there is room.
  - The bench (a PSRAM whose word is X until its address has stood 7 clocks; the slot coming and going, the
    SD DMA seizing the bus): four seeds of 200,000 fields, ~4,700 seeks and ~7,800 steps to a byte each: every
    field the memory's. A bit read wrong for a while (+break): 21 fields fail. The bus always its own (+free):
    1.77 bits a clock, a word in 9 clocks: 21 MB/s, so a forest frame's 440 KB is 20.7 ms of reading.
  - Alone it is 258 LE, 84 registers, no block (Quartus' synthesis; the core has 1,615 LE free). Not in
    main.v yet: it has no client until the front end's machine reads tiles with it.
- **Measured before the front end's machine: what the specification's calls cost the engine as built**
  (2026-11-12; `r3d_frontcost`: each band's calls from the .fin through the engine's simulator on the core's
  program, the 64-entry cache; the raster and the front end's own work not in it). ms a frame of the 50:

  | Flight | call-bands | to the raster | the engine | the trees' | the rest |
  |---|---|---|---|---|---|
  | the forest's walk | 136,037 | 27,645 | 176.0 | 154.0 | 22.1 |
  | circling | 105,664 | 19,646 | 132.8 (worst 152.3) | 104.8 | 28.0 |
  | over the forest from 60 up | 106,278 | 20,740 | 135.9 | 107.9 | 28.0 |
  | the climb (-tinalt) | 38,255 | 5,877 | 43.8 (worst 50.6) | 20.3 | 23.6 |
  | the cliff and its fall | 82,372 | 14,945 | 100.5 | 68.8 | 31.7 |

  110-124 clocks a call-band, and four calls in five never reach the raster (facing away, or not in the band
  the tile's box put them in): a call refused costs the engine nearly what a drawn one does. **The model's
  clock (35-45 ms for these forests) is not the engine's**: it counts 16 clocks a drawn triangle. So as built
  the trees are three to seven frames' worth, and the ground alone is half a frame before anything reads it.
- **And what the specification's walk does twelve times a frame** (`r3d_frontcheck`'s counts, the forest's
  walk): 333,732 directory entries looked up (each band walks every tile in reach, four parts, the pieces
  four passes), 69,211 boxes tested (eight points each), 826,563 fields read (363 KB) and 135 KB whole,
  249,776 points transformed. The directory's seeks alone are more than a frame. The walk and its boxes must
  be once a frame (a tile's bands kept on the chip), not once a band.
- **What follows** (to settle with John before the machine is built): the trees can't be 4-12 calls each a
  band: a tree refused or placed once (its own rows from one point, its faces' facing from its turn, no box
  of eight points), the far ones stamps (parked above: now needed); the ground's calls refused by the band
  before the engine (a vertex's row kept, or blocks' boxes), and each vertex transformed once a frame.
- **The trees as one scaled stamp each (`-treescale D`, a prototype in the model; John, 2026-11-12: "Could it
  be possible to cache and resize 3d rendered trees for stamping?").** Not rendered and cached on the chip
  (the shape is fixed; a bake each frame cost more than it saved, above): masters made once, a crown of
  height 1 and half width 0.375 at 32 pixels a cell, 4 turns in a quarter x 5 views down (4, 14, 32, 55, 80
  degrees): 20 masters, 10,548 B at 4 bits (the steep views are the big ones; about 10 M9K of the 12 free: to
  be cut, by 3 bits a pixel, fewer steep views or 24 pixels a cell). A pine past D cells is its master
  stretched across by its own half width and down by its crown's height at its depth, each pixel the texel
  under it; a pixel is a face, the lights the tree's own (as the stamps'); its trunk a column. Over 96 pixels
  tall it stays triangles. (`pine_scaled`; the turn it is seen at is an arctangent in the prototype.)
  - Against the pines as triangles, D 6 / D 12, changed pixels of 46,080 a frame: the forest's walk 4,084 /
    2,800, circling 4,115 / 2,805 (worst 10,613 / 7,782), from 60 up 1,826; holes 0
    (build3d_pines_triangles_vs_scaled.png). Near trunks are blocky columns; far crowns read the same.
  - What it leaves the engine: the forest's walk 106 K triangles a frame -> 27 K (5.6 K drawn) and 10.6 K
    scaled stamps (9.6 K tile entries, 257 K pixels drawn over, which the raster has the time for). The
    stamps' own cost in the engine isn't built or measured: at ~150 clocks each (a point up the tree
    transformed, three projected, a set-up) 16.5 ms, where the trees' triangles were 154.
  - John, shown it: "lgtm". **Then, the same day: the scaled stamp as a record, in the specification.**
    - The masters at 24 pixels a cell: 6,174 B (32: 10,548), and no further from the triangles (the forest's
      walk 4,212 changed pixels against 4,084).
    - The rule in two parts (`pine_scaled`, `stamp_rec`, r3d_ref.c, whose head has both): the front end's,
      whole numbers (triangles still if a point is behind the near plane or the crown stands over 64 pixels:
      a product compared, no division; the view down by four compares; the turn it is seen at by a rotation,
      its signs and two compares, where the prototype had an arctangent: 0-4 pixels of a frame differ), which
      makes a record of a call's size (bit 7 of its flags: the master, the quarter, the crown's height and
      half width, three points up the tree in camera space, five lights); and the back end's (the points
      projected, its rows and columns from its depth, its place, the haze, the trunk's columns).
    - `r3f_pines` makes the same records (the .fin's 352: the distance); `r3d_frontcheck`, five flights with
      -treescale 6: 3.97 M calls and records, all of a frame and each band, the same; faults 8 and 9 (a
      scaled stamp's trunk's light) caught.
    - **The engine as built on what is left** (`r3d_frontcost`; a stamp's record counted, not run: the
      engine has no program for it), ms a frame of the 50:

      | Flight | call-bands | the engine | stamps' records (each band its tile reaches) |
      |---|---|---|---|
      | the forest's walk | 24,718 (were 136,037) | 25.1 (was 176.0) | 15,646 |
      | circling | 28,212 | 28.2 (worst 32.0) | 10,741 |
      | from 60 up | 27,082 | 28.0 | 12,489 |
      | the climb | 23,084 | 23.6 (worst 29.1) | 2,193 |
      | the cliff and its fall | 30,908 | 31.7 | 7,711 |

      The trees' triangles are 0-3 ms. What the stamps' records cost is not known until the engine has their
      program: at 150 clocks each 3-24 ms, so a forest is 40-55 ms with them and the ground is now the larger
      part (97 clocks a call-band, one call in ten drawn).
    - **The scaled stamp in the back end's specification** (2026-11-12; `r3v_stamp`, `r3b_stamp_draw`,
      emu/r3d_back.h; the masters as a table both read, `emu/r3d_masters.h`, made by `r3d_ref -treescale D
      -masterdump`).
      - The back end's rule made one an engine can run (`stamp_rec`'s head): no division. One reciprocal of
        the crown's depth gives the pixels a cell and the depth; the rows and columns by a master's constant
        (its size over 4096 x 24, 24 bits); its place by the tip projected and two more constants; a pixel's
        texel by a step from the reciprocal unit (the master's size x recip30 of the stamp's). The record
        carries the crown's height in 256ths of a cell (the back end has no height unit) and its bands. Against
        the prototype John passed: 431-527 pixels of 46,080 a frame; against the triangles as before (4,325).
      - A tie in depth goes to whichever came first in the calls' order, a stamp or a triangle (the core draws
        as they come): the model, which draws a tile's triangles and then its stamps, now gives a tie to a
        stamp made before the triangle there.
      - `-tridump`'s .vtx carries the stamps' records among the calls. `r3d_backcheck -v`: the forest's walk
        (6 frames, 50,656 records), circling (6; 32,529), from 60 up at dusk (3; 21,057): each frame's record
        byte for byte, with its band bytes and with them ignored. Faults 1 (a tie to the later) and 8 (a stamp
        a row too high) fail.
    - **The engine's program for a stamp's record, and what it costs** (2026-11-13; emu/r3d_geo.h, "stamp";
      the specification only: hx_3d_geo.v and its .hex are as they were).
      - The record's second point is now 0, 0 and the crown's depth (the tip's and its foot's mean, which the
        front end has: the engine has no shift by one), so the record goes through the calls' reader as it
        is (R3V2: three numbered vertices and the six bytes). The reader starts the program at "stamp" for a
        record with bit 7, its points in the call's own slots, its bytes one by one, its master's five
        constants from a table of 20 rows. New in the register file: 32768, 255, -32768, 256 x f16 (the
        frame's), and the band's rows in 16ths (below), in the Q slots' unused words.
      - Out to the raster in the triangle's registers: the stamp's box, its corner, the trunk's columns and
        last row, the two texel steps, its depth, its rows, its five lights as the record has them and the
        haze, which the raster adds (one adder at the pixel; the engine's five adds were 20 clocks).
      - The program store is 1,024 words now (581 used; it was 422 of 512): a jump's target's tenth bit is
        its da field's first. Two more M9K.
      - `r3d_geocheck` on the three flights of `r3d_backcheck` above: every record's set-up stamp field for
        field r3v_stamp's (104,242 records, 99,146 set up), and each frame through the engine the record,
        with the band bytes and without. A stamp set up costs 142-149 clocks (186 as first written: the
        products' waits are now filled with the outputs, the reciprocals and the tests).
      - Out of the band first. A stamp's record: the tip's row against the band at 38 clocks, its last row
        after its rows. A triangle: setup() now takes the rows' bounds against the band's before the facing
        test (the same triangles out: a rejection's order doesn't show).
      - **The engine, ms a frame of the 50, the stamps' records run** (`r3d_frontcost`; `-p` gives the clocks
        by the program's labels):

        | Flight | the ground and the rest | the trees' triangles | the stamps (records; to the raster) | all |
        |---|---|---|---|---|
        | the forest's walk | 19.6 | 2.8 | 20.3 (15,676; 10,348) | 42.6 (worst 43.1) |
        | circling | 24.0 | 0.2 | 14.2 (10,741; 6,792) | 38.4 (worst 41.7) |
        | from 60 up | 23.9 | 0 | 15.1 (12,489; 7,829) | 39.0 |
        | the climb | 16.9 | 0 | 3.0 (2,458; 1,424) | 19.8 (worst 26.2) |

        (As first written, before the two reorders: 52.0, 46.5, 48.0, 24.0.) The front end's own work is
        not in these.
      - Where the ground's 24 ms goes (circling, 28,212 call-bands): 27 clocks a call before setup() (the
        corners counted, three hit flags, three index loads, the call), 7.2 ms of projections (18,165
        corners a frame: a band's cache starts empty, so a vertex is projected again in each band its tile
        reaches), 5.1 ms in setup()'s two tests, which 88% of calls don't pass. The band's test first bought
        2-4 ms, not more: what is left is paid before a call's rows are known. The reader could load the
        three indexes and one all-hit flag itself (about 11 clocks a call, 3 ms). The larger part is the
        geometry coming once a band: a stamp's record runs in 1.9 bands for the 1.3 it is drawn in.
    - **The scaled stamp in the core** (2026-11-13; hx_3d_rast.v, hx_3d_geo.v; `r3d_geocheck -hex` now also
      writes hx_3d_masters.hex, the masters' pixels, 16,384 x 3 bits, and hx_3d_stamp.vh, the program's
      entry and the masters' constants and offsets).
      - The engine: 1,024 words, the entry the caller's (0, or the stamp's). The reader: 256 x f16 with the
        frame's, the band's rows in 16ths with the band's; a record with bit 7: its bytes one by one, its
        three points into the call's own slots (no tags), its master's five constants, the engine started
        at "stamp".
      - The raster: a stamp handed over takes no new multiplier: the setup's steps 6 and 7 (a plane's slope
        x the box's corner less the first corner's) give the two texel starts with the steps in a16 and
        b16 and 16 x the stamp's corner + 8 in vx0, vy0. Then a pixel a clock, a row's first after one
        more; the texel read two clocks ahead of its pixel (the ROM's two registers; one missed 96 MHz by
        1.6 ns); the haze's adder; stage 2 as a triangle's.
      - tb/hx_3d_rast_tb.v: the four scenes it had, as before; and every third call of two forest frames
        (`r3d_geocheck -cut`: a whole one is 738 KB, the bench's memory 295; 7,144 and 6,389 calls that
        draw, a third of them stamps' records), an even and an odd: each record byte for byte. A fault
        planted (the quarter left out of a face's light): 3,042 bytes differ.
      - The fit (-Core3D): 14,541 LE of 15,408 (94%; it was 90%), 52 of 56 M9K, 41 of 112 multiplier
        elements. Timing at 96 MHz: main.qsf's seed (2) misses by 0.23 ns, seed 3 by 0.75, **seed 5 makes
        it by 0.04** (`build-fpga.ps1 -Core3D -Seed 5`; main.qsf's own seed is the 2D core's too and is
        as it was). What misses is in the engine's accumulator, which this didn't touch: the fit is full.
        Not on the cart yet.
      - **The raster's sums narrowed** (the same day; no output changes: the bench's six scenes as before): an
        edge function 42 bits for 54, a plane's value 54 for 60 (a corner is within the guard band, a
        slope is 32 bits). 14,366 LE (93%); seed 5 makes timing by 0.13 ns, seed 3 by 0.12, seed 2 still
        misses by 0.22.
      - **What the front end's machine has to fit in: about 1,040 LE and 4 M9K.** Its work a frame with the
        stamps on (`r3d_frontcheck`, the 12 bands together): the forest's walk 334 K directory entries,
        69 K boxes, 823 K fields (361 KB) and 135 KB whole (about 4 M bits: 24 ms of the reader alone at
        1.77 bits a clock), 71 K points transformed, 40 K calls; circling 346 K, 58 K, 856 K, 57 K points;
        the climb 232 K, 41 K, 641 K, 22 K. As a program on the geometry engine (an estimate, not run:
        50 clocks a point, 4 a field, 6 an entry, 60 a box) about 135 ms on top of the engine's 40: 5 or 6
        frames a second. As its own hardware at 20: the logic isn't there.
- **Once a frame, not once a band: measured (2026-11-13, branch `3d-gp`).** John, on hearing the chip is 93%
  full and the front end as a program on the engine would be 5 or 6 frames a second: "Could we branch and work
  through a more efficient ground-up gp architecture? Ignore the world format we have now." Measured first, on
  the flights above (`fpga/hx422_3d/ref/r3d_gpstat.c`, new: the .fin's calls through the engine's simulator,
  a call told from its copy in another band by its record):
  - **A picture is about 10,000 things.** The forest's walk, a frame: the engine is given 40,559 call-bands;
    the distinct calls among them 19,457 (ground and the rest 10,368, the trees' triangles 660, stamps 8,429);
    the distinct calls that reach the raster 10,123 (1,712, 308, 8,103), each in 1.14 to 1.28 bands (the trees'
    triangles 1.8). Circling 7,309 reach it, from 60 up 9,284, the climb 3,414. So the engine's time goes to
    finding them and to the bands: of the ground's 22,594 call-bands 1,958 are drawn.
  - **Each candidate once.** Every distinct call let through, run once with the whole screen as one band, the
    engine as built: the forest's walk 25.2 ms a frame against 42.6 band by band (the ground 11.1 for 1,712
    drawn, the stamps 13.1), circling 20.1 against 38.4, from 60 up 23.5 against 39.0, the climb 10.5 against
    19.8. That needs what was set up kept for the bands.
  - **Kept as records, the buses can't carry it.** Screen-space records by band would be ~200 KB a frame (an
    estimate: a stamp ~12 B, a triangle ~36). The core's SRAM path is ~9 clocks a byte (10.7 MB/s; the 16 MB/s
    I had quoted to John is the burst port's, never built): 200 KB written, 200 read and the 35 KB record are
    41 ms of the 50, 27 with the burst port, and the SRAM has 238 KB free. No core writes PSRAM (the mover
    reads it), so lists there want a new port. (John asked whether PSRAM's first access is slow: no, a word in
    8 or 9 clocks at any address, a seek about one access more.)
  - **Kept as pointers, the lists fit.** A list by band of what draws there, each entry naming the thing in the
    world: the worst frame of these flights 12,919 entries, 38 KB at 3 B an entry (fewer bytes grouped by
    chunk), of the 238 KB free; written, read and the record ~111 KB a frame, ~10 ms of the SRAM's bus as built.
  - **But on the engine as built the pointers buy nothing.** Pass 1 (what draws, and in which bands) costs
    between 19.5 ms (every candidate at a rejected call's mean clocks) and 25.2 (each run in full); pass 2
    (what draws, run in each of its bands) 21.2: 40.7 to 46.4 ms against today's 42.6 (circling 32.4-35.6,
    from 60 up 33.9-40.4, the climb 14.5-17.0), the engine alone, because a thing that draws is worked twice;
    the stamps are 26 to 30 ms of it at ~149 clocks each. So the pointer scheme rests on a faster processor.
  - **The shape proposed to John (not yet agreed):** one walk a frame over a tree of boxes; lists of pointers
    by band in the SRAM; a world format for that walk (small chunks with their own boxes, coordinates local to
    the chunk, whole bytes, a tree one word; a plain byte layout of today's mesh ~10.0 MB against 8.56 packed);
    and a narrow processor in the engine's place (18-bit lanes where the chip's multipliers take one clock,
    three side by side; 71 of 112 multiplier elements are free). The raster, the band buffers, the pixel's
    format and the model as the specification stay. Open with John: narrower sums change some pixels (he
    would approve the look again). To be proven in the model and the simulator before any RTL, a trial fit
    early.
  - **W2** (bringup.md, "Running W2"): the card loading into PSRAM under a program in work RAM with the screen
    on passed on the cart the same day; the blue flashes John remembered were most likely the release stub's
    parked colour, opt-in since 2026-10-22.
  - **The lists fit as pointers; John: "continue with the narrower processor".** Then the engine's program was
    counted: a scaled stamp is ~150 of its instructions for ~149 clocks, a triangle's setup 117 with 3 products
    and one reciprocal. The time is the instructions' count on a machine that gives one result a clock through
    one accumulator (a load before most steps, a store after), not the multiplier's wait and not the numbers'
    width. And the rules' numbers are not narrow: recip30 has 12 significant bits, but a projection's product
    is 24 x 36 bits and D 21 x 21. So the faster engine keeps the rules, the register file, the reader and the
    raster's fields, **the same triangles and stamps bit for bit**, and changes the instruction set: no look
    to approve again, and the specification and its checks stand.
  - **The second engine, measured** (`emu/r3d_ge2.h`: its instruction set, a simulator, the program for a call
    with its corners in front and for a scaled stamp; `fpga/hx422_3d/ref/r3d_ge2cost.c` runs it beside the
    engine as built on every call-band of a flight and compares what reaches the raster, field for field as
    the raster's registers hold it). No accumulator: `D = clamp((A op B) >> sh)` on two RF words; a product
    with its shift, a half to round, a projection's constant (1920 + p, 1536 - p) and a clamp in one
    instruction, written to the RF when it lands (several in flight; MSU and MAD chain onto the sum, so D is
    its six products with no differences to wait for); compare and branch in one; two of the raster's fields
    an OUT; any result may also go to a field. Its clocks are a model until there is RTL: a result readable 5
    clocks after an ALU instruction's issue, 8 a product's, 9 a chained one's, 7 a reciprocal's (a two-stage
    ALU, the engine's multiplier and reciprocal behind a shift-and-clamp stage, no bypass), a taken branch 3
    more, one result landing a clock; the simulator counts the clocks a real program's NOPs would take.
    On the four flights (15 frames, every call-band): **the same triangles and stamps, 0 differ**; a planted
    fault (a clamp one short) fails. A frame's engine time, band by band as today:

    | | forest's walk | circling | from 60 up | climb | |
    |---|---|---|---|---|---|
    | the engine as built | 42.6 ms | 38.4 | 39.0 | 19.8 | |
    | the second engine | 21.2 | 18.9 | 19.2 | 9.6 | 2.0x |
    | with one bypass (3, 6, 7, 5; a branch 2) | 18.9 | 16.9 | 17.3 | 8.6 | 2.3x |
    | two instructions a clock (an estimate: the same program paired) | 17.7 | 15.9 | 16.0 | 8.2 | 2.4x |
    | two a clock and the bypass | 14.4 | 13.2 | 13.2 | 6.9 | 2.9x |

    A stamp's call-band 124 -> 62 clocks, the ground's 83 -> 41. It is mostly issue-bound (waits for an operand
    ~12% of the clocks), so the next factor is a second instruction a clock, not shorter latencies. Not the 3 to
    4 times guessed for John before it was measured. Not in it yet: a call with a corner behind the near plane
    (63 a frame circling, none on the other flights: the engine's own program runs those here), the transform
    and the walk, any RTL. A stamp's tip nearer than ZNEAR isn't its program's (the front end makes none).
    Next: a trial fit of its datapath (logic and 96 MHz) before more program.
  - **Its RTL, fitted and run (2026-11-13).** `fpga/hx422_lean/hx_3d_ge2.v`: F, D (the two RF addresses), R,
    E1 (the ALU's sum, difference, min, max; a branch's condition; the multiplier's and the reciprocal's
    operands), E2 (the ALU's shift and clamp), W; the engine's own multiplier and reciprocal, a product's
    shift-and-round stage and its constant-and-clamp stage behind them; the register file twice (A's and
    B's copies); one RF write a clock, one field a clock (the raster's port as it is). A taken branch drops
    the three behind it. RAST and DONE hold the front until everything issued has landed. With the RTL the
    simulator's clocks became the pipeline's, to the clock: a result readable 5 (ALU), 9 (MUL), 10 (MSU, MAD),
    7 (RCP) instructions on, a taken branch 3 more, no MUL the clock after an MSU or MAD, OUT2's fields a
    clock apart. **The waits are fixed in the program**: each word's pad (`e_pad_program`: by the program's
    flow, the worst over the ways to it of what is still in flight; 91 clocks on 31 of the 161 words, 8 the
    most) rides in the word's wait field, the word holding in D that long with its RF words read again each
    clock. `r3d_ge2cost -real` runs it so and allows no wait past a pad: the four flights again, **0
    call-bands differ**, and the frame's engine time by the real program:

    | | forest's walk | circling | from 60 up | climb | |
    |---|---|---|---|---|---|
    | the engine as built | 42.6 ms | 38.4 | 39.0 | 19.8 | |
    | the second engine (its RTL's clocks) | 23.6 | 21.1 | 21.5 | 10.8 | 1.8x |

    (The table above it was the first model's: a product a clock sooner, two fields a clock.) **Bench**
    (`tb/hx_3d_ge2_tb.v`; `r3d_ge2cost <dir> 1 -vec` writes a frame's calls as the reader's RF writes, each
    RAST's fields, each call's clocks and the RF at the end): the forest's first frame, 39,717 calls, 12,751
    RASTs, 2,220,201 clocks: **0 fields differ, 0 calls' clocks, 0 RF words: PASS**; a mutant (a clamp one
    short in the RTL) fails. **Fit**, standalone (the same wrapper round each, seed 1, 96 MHz):

    | | logic elements | M9K | multiplier elements | slack at 96 MHz |
    |---|---|---|---|---|
    | the engine as built | 2,236 | 8 | 12 | -0.53 ns (91.4 MHz) |
    | the second engine | 2,845 | 11 | 12 | +1.09 ns (107.2 MHz) |

    its tightest path the ALU's first stage, not an accumulator's loop. And in the core (a trial only:
    `build-fpga -Core3D -Ge2` puts it in the first's place in its own work folder; its program has no path
    yet for a corner behind the near plane, so it is not a core to run): **14,281 to 14,315 LE (93%; the core
    as built 14,366), the engine 2,465 of them (the first: 2,189), 54 of 56 M9K, 41 multiplier elements**.
    Timing: seed 3 meets 96 MHz (+0.105 ns), seed 5 misses by 0.27 ns on the raster's stamp path (`t_m`,
    the master's number, into the masters ROM's address), not on the engine. (Two things found on the way
    and mended, the bench passing again after: an enable in front of the RF's read, to hold a word's operands
    behind a RAST, put the RAM's read into the comparator's path (-1.0 ns on one seed): the read is plain
    again and the rule is the program's, the word after a RAST reads no RF word, the assembler checking it;
    and a branch's target waited for its condition: only the redirect does now.) So in the core it costs no
    logic to speak of and two M9K, and the engine is no longer what the timing hangs on; the raster's
    stamp address is, and wants a register.
  - **The whole program (2026-11-13): a corner behind the near plane too.** The engine's slow path in the
    second's instructions (353 words of the 512; the waits 214 clocks on 65 words, 8 the most): the polygon
    in front built in the Q slots (a corner in front, projected in place if the cache missed it; an edge
    across the plane cut at ZNEAR, `cut`, a subroutine), then one triangle or two through `setup` (the same
    words as the fast path's, as a macro: its ends DONE there, RET here). New for it: CALL and RET (one link;
    in the pads' flow a return may be to any call's next word), INCQ, SETX, and **SYNC**, the assembler's
    mark that the next word waits until everything issued has landed: where an index is re-aimed the pads'
    flow can't tell what word it names now (it tells words apart by mode and number), so those places wait
    for all of it (`cut`'s first word, the polygon's corners read back, each `setup`). `-real` remains the
    check on that: it follows the real addresses and fails on any wait past a pad. Run so: the four flights
    again 0 call-bands differ, every call the second engine's (circling: 63 a frame cut; the times above
    unchanged); **500,000 random calls** (`r3d_ge2cost -rand K SEED`: corners about and behind the near
    plane, off the guard band, shared corners for the cache, random w and flags; a quarter scaled stamps),
    193,000 of them cut: **0 differ**; a planted fault fails. **Bench, the RTL against it**: the forest's
    frame (39,717 calls, 2,220,201 clocks), the circling's (43,483 calls, 105 cut, 2,203,394 clocks) and
    20,000 random calls (7,677 cut, 5,582 RASTs, 3,506,141 clocks): 0 fields, 0 calls' clocks, 0 RF words
    differ, each: PASS.
  - **The raster's stamp path registered, and the core fitted again.** The master's constants (its width,
    its last column and row, its texels' offset) now sit in registers from the handover (set-up clocks
    before a texel is read), not read from the table on the way to the ROM's address. With that and the
    whole program, `build-fpga -Core3D -Ge2`: 14,338 to 14,385 LE (93%), the engine 2,485 to 2,511, 54 of
    56 M9K; **seed 3 meets 96 MHz (+0.129 ns)**; seed 5 misses by 0.32 (the raster's Z RAM into `waddr`
    and `cwd`), seed 2 by 0.12 (the DAC's interpolator, then the Z RAM). On none of the three is the engine
    among the paths that miss (its first is +0.24, the ALU's shift and clamp). The core as built: seed 5
    +0.127, seed 3 +0.116, seed 2 -0.223: no worse to close, and what it hangs on is now the raster's pixel
    path and the DAC, not the geometry.
  - **The raster's own bench with the second engine in the first's place** (`tb/hx_3d_rast_tb.v`, compiled
    with `-DHX_GE2` and `hx_3d_ge2.v`; the scenes it had: two forest frames and two random scenes, and every
    third call of two forest frames with their stamps): **each record byte for byte**, 139,428 and 69,714
    checks, under the bench's heavy traffic and at the cart's settings (+cart); the first engine after the
    raster's changes the same. A frame's time at +cart, the first engine / the second: 27.7 / 25.7 ms and
    26.4 / 24.5 (the forest frames), 46.9 / 43.3 and 38.6 / 35.7 (with the stamps), the random scenes 6.0
    and 6.3 both. **So through the call harness the second engine is 7 to 8% of a frame, not 1.8 times**:
    those frames are the harness's reader (a call's and a missed vertex's bytes from the SRAM at ~9 clocks
    each, the list's band bytes once a band), and the engine works in its shadow. The 1.8 is the engine's own
    time, which is what a front end on the chip would be waiting on.
  - **The raster's two longest paths shortened, at no logic.** (1) Stage 2: the Z RAM's answer went through
    the depth test into the enables of the write address and the datas (12 + 16 + 15 registers): now what
    would be written is set for every pixel stage 1 passed and the tests give the two write enables alone
    (nothing reads those registers but a write, and every write sets them with its enable). (2) A stamp's
    pixel: the texel's light (its face less 1, plus the stamp's quarter) is worked beside the masters ROM's
    second register, not after it (the quarter is the current's from its handover). Both output-neutral by
    construction, and the bench above was run again on them as they now stand: both engines at +cart (all
    six scenes) and the second under the heavy traffic too, each record byte for byte, the frames' clocks
    as before. **A Quartus lesson:** written as one `?:` the
    state's data cost 350 LE (95% full): synthesis gave up the registers' own load inputs on ~170 of the
    raster's registers (687 -> 519 using synchronous load) and built multiplexers in LUTs; as two `if`s the
    same logic is 70 LE under what it was (743 using it). Nine wordings were synthesized to find that
    (16,844 to 17,467 LE before fitting, for one function): at this fullness an edit's cost has to be read
    from `quartus_map`, not from the edit. **Fitted so (`build-fpga -Core3D -Ge2`): all three seeds meet
    96 MHz**: seed 3 +0.135 ns, seed 5 +0.118, seed 2 +0.141 (it had never met it), at 14,282 to 14,373 LE
    (93%), the engine 2,473 to 2,509 of them, 54 of 56 M9K. `build\cores\fpga_hx422_3d_ge2_trial.bi3` is
    seed 2's: a core that could go on the cart in the 3D core's place (as `hx422\fpga_hx422_3d.bi3` on the
    card); not tried there, and neither are the scaled stamps it carries.
  - **The front end's walk, once a frame** (`fpga/hx422_3d/ref/r3d_frontonce.c`: the specification's own
    counters, the whole screen given as one band). The forest's walk, a frame:

    | | directory entries | boxes | fields | whole bytes | points | calls |
    |---|---|---|---|---|---|---|
    | the 12 bands, as the specification walks today | 333,732 | 68,945 | 824,703 (362 KB) | 135 KB | 71,414 | 40,559 |
    | the whole screen as one band | 27,811 | 12,404 | 314,446 (137 KB) | 64 KB | 34,875 | 19,458 |
    | (no culling at all) | 27,811 | 0 | 1,286,810 (567 KB) | 242 KB | 206,380 | 115,176 |

    Circling 28,796 / 9,330 / 272,779 / 54 KB / 24,424 / 15,812; from 60 up 28,796 / 10,844 / 326,666 /
    83 KB / 29,751 / 18,388; the climb 19,310 / 4,972 / 229,164 / 23 KB / 9,580 / 8,490. Once a frame the
    walk is a twelfth of the directory, under a fifth of the boxes, 38% of the fields and half the points.
    The directory is flat (every tile in reach looked up, four parts each): a tree of boxes would look up
    far fewer than 27,811.
  - **Two passes on the second engine** (`r3d_gpstat` now runs both engines on the same calls, the second's
    waits fixed in its program). The forest's walk: band by band as today 23.6 ms; lists of pointers, pass 1
    (every candidate once: what draws, and in which bands) 11.5 to 14.0 ms and pass 2 (what draws, in each of
    its bands) 11.2: 22.8 to 25.2. Circling 18.2 to 19.7 against 21.1, from 60 up 19.3 to 22.2 against 21.5,
    the climb 8.4 to 9.8 against 10.8. **The pointers save the engine nothing on the second engine either:
    what they save is the front end's eleven repeated walks** (the table above). A stamp is 73 to 79 clocks a
    call-band drawn and 51 to 70 refused; a ground call 101 to 104 drawn, 53 to 56 refused.
  - **Why a ground call isn't drawn** (`r3d_gpstat`, by the specification's rule that refuses it). The
    forest's walk, of 10,368 distinct ground calls the boxes let through: 1,712 set up; **7,279 facing
    away**; 514 slivers; 559 with no pixel's centre inside; 305 off the screen. Circling 2,168 / 6,858 / 400
    / 425 / 315 (16 at the near plane); from 60 up 2,589 / 6,306 / 947 / 998 / 529; the climb 2,158 / 3,681 /
    528 / 448 / 212. A low camera sees the far side of every rise and the world's curve edge on: two ground
    calls in three are refused by the facing test, which needs their corners projected. Finer boxes can't
    refuse those; a block's facing known beforehand (its normals' spread against the view) could, before a
    corner is transformed.
  - **The transform as the second engine's program** (`fpga/hx422_3d/ref/r3d_ge2xf.c`: `r3f_xform`, a point
    into camera space with the curve and the fall, three points a pass, their steps laid between each
    other's waits; the words sit behind the core's program by `E_PROG_EXTRA` and are in no .hex). A point is
    19 instructions, 13 of them products (the fall's `if` is a clamp at 0). The cameras of the forest's walk
    and the climb, 240,000 random points to the reach and past it: **0 differ from the specification's cx,
    cy, cz**; **81 clocks a pass of three, 27 a point** (57 words, 14 clocks of waits, the last results'
    landing: a longer run of points would be ~24 each). The estimate had been 22.
  - **A box's test, counted (not run).** The specification's `r3f_box_out` (eight corners into camera space,
    five sides) as the second engine's instructions, the shared terms taken once (a corner's x and z from
    four products and four shifted sums, not eight products; a side's "all eight" as a running minimum):
    68 products, ~110 sums, minima and maxima, 5 branches: **~185 instructions a box**, and no early way out
    worth having (every side wants all eight depths). 12,404 boxes a frame are ~24 ms. The 60 clocks a box
    assumed before (the 135 ms estimate above) was a guess three times too low.
  - **Where that leaves a frame** (the forest's walk, the worst of the flights; the engine's passes and the
    transform measured, the box counted, the rest **estimates** until it too is run on the simulator): the
    engine's two passes 22.8 to 25.2 ms; the points, once a frame and again for what draws, ~48,000 at 24
    to 27 clocks: 12 to 13.5 ms; the boxes as specified ~24 ms; the directory's 27,811 entries ~3 ms; the
    fields' handling ~6.5 ms: **about 70 ms of the 50 as the format is**, with the reading (~200 KB once
    and ~100 KB again: ~15 ms of the PSRAM's bus) beside it. **The second engine and one walk a frame are
    not enough by themselves: the walk has to change too.** What moves it, in order of size: (1) the walk: a
    tree of boxes (a few thousand nodes looked at, not 27,811 entries) and a bound cheap to test (a node's
    sphere: its centre transformed, a radius against four sides, ~45 instructions; the culling need only be
    safe, the records stay the same): ~24 + 3 ms -> ~3 to 6. A prototype of its top (`r3d_walktree`, the
    ground's tiles, the whole screen): of 4,624 tiles in reach the boxes pass 750; the tree tests 1,317
    nodes and passes 856 tiles (1.14 of the boxes'; with the radius by sums, no root, 1,517 and 956), no
    tile a box passes refused (circling 1,644 nodes, 1,067 tiles for the boxes' 871; from 60 up 1,685,
    1,124 for 912; the climb 1,553, 1,010 for 802). So the tiles' level is ~1,500 nodes at ~60
    instructions, ~1 ms, and the box itself on the tiles it passes (~1.6 ms) gives the boxes' own set
    back; the bounds inside a tile (its blocks, pieces, bodies, pines) are not prototyped: the rest of the
    estimate; (2) a block's facing known beforehand, which two ground calls in three would fall to before
    a corner is transformed: ~4 to 5 ms; (3) a bypass in the engine: on the real program (`r3d_ge2cost
    -real -bypass`: results readable two clocks sooner, a branch one cheaper; 0 differ) the forest's walk
    is 21.3 ms band by band for 23.6, 2.0 times the first engine for 1.8: ~2.5 ms, not the 2.3 times of
    the first model (the program is issue-bound: the waits are 19% of its clocks and a bypass takes a
    quarter of them); (4) fewer or cheaper far trees (the stamps are 14 to 15 ms of the engine's two passes
    and 5 of the points'; John's to say). With (1) alone ~44 to 51 ms; with (1) to (3) ~37 to 45
    (estimates): inside the 50, with little to spare, before (4). Next: the walk and
    a tile's decode on a tree-shaped image as the second engine's programs on the simulator, so these are
    counts too, before any of it is RTL.
  - **John, 2026-11-13: "Cheaper far trees are fine. Are we bringing the tree stamps back in for that?"**
    The scaled stamps a frame draws, by their crown's height on the screen (the specification's `r3v_stamp`
    on each distinct record): the forest's walk 8,103, of them 59% 4 pixels or under, 84% 8 or under, 98%
    12 or under, 878 with a trunk (a crown under 5 has none); from 60 up 6,695: 71% 4 or under, 97% 8 or
    under; circling 5,132: 56% and 83%. For those a scaled stamp's set-up is mostly spent on nothing: three
    points transformed, two reciprocals more for the texel steps, the trunk's point. **Proposed (not built):
    the small ones as fixed pictures inside the scaled stamp's path**: crowns of 1 to 8 pixels drawn
    beforehand (the trunk in the picture, as the parked `-treestamp` set's) as masters more in the masters
    ROM's spare texels (12,337 of 16,384 used; 20 of the 32 master numbers), drawn by the raster as it
    draws a stamp now, a texel a pixel: no block RAM, no raster hardware; a short program of the engine's
    for them (the tip alone projected, no steps to work out) and the front end's rule choosing by the
    crown's height. An estimate until it is on the simulator: ~120 clocks a small tree saved over the two
    passes, 6 ms of the forest's frame for 4 pixels and under, 8.5 for 8 and under. Other pixels than
    today's for trees that size: John's to pass by the pictures. The parked set whole (106 stamps, ~4 M9K
    at 3 bits) has no room beside the masters (54 of 56 M9K used) and isn't needed: past 8 pixels the
    scaled stamp stays.
  - **John, the same day: bigger stamps in the SRAM of scaled 2 x 2 tree groups, or four positions from one
    transform?** Answered from what is measured (nothing built): (a) not from the SRAM: the raster draws a
    stamp at a texel a clock from the ROM, and the core's SRAM path is a byte in ~9 clocks, shared with the
    lists and the record; and a group's picture turns with the view as one tree's doesn't (the trees move
    against each other), so it wants many views of many groups, and a stamp has one depth. (b) Four
    positions from one transform is easy but small: the transform is about a quarter of a small tree's
    cost, and the curve has to be each tree's own (by the frame's constants, 300 cells out a tree a cell
    farther sits ~0.9 of a cell lower): ~2.4 ms (an estimate); each tree's set-up, the larger part, stays.
    (c) Where a group as one stamp does fit: crowns of 1 and 2 pixels (29% of the forest's walk's trees,
    38% from 60 up), where a 2 x 2 group is a blob of 4 to 6 pixels whose arrangement can't be read: a few
    group pictures in the same spare texels, one stamp for four trees, ~2.5 ms more (an estimate); a block
    of cells short of four trees falls back to single ones. A second step after the small single pictures:
    the same mechanism.
  - **The small-tree prototype, in the model (John: "yes, start on the small-tree prototype").** `r3d_ref
    -treescale 6 -treesmall N` (`pine_small`, `small_make`, r3d_ref.c; off by default, and with it off the
    model's pictures are the earlier model's, 15 frames, 0 pixels): a pine whose stamp would stand N rows or
    under is a picture made beforehand, drawn a texel a pixel. Its rule, whole numbers: the tip alone into
    camera space; the crown's middle from it and the crown's height (straight down d is the tilt's cosine of
    d lower and its sine deeper: ccy = cy - (ht cp) >> 15, ccz = cz + (ht sp) >> 15); the view, the turn and
    the quarter as `pine_scaled`'s; its rows, columns and place by its own master's constants as
    `stamp_rec`'s, so its box is the scaled stamp's; the picture the view's at that size (one turn's master
    for the four, the second: at these sizes they can't be told apart), each pixel the texel a scaled stamp
    reads there; the trunk's columns and foot from the tip. The set, 5 views x rows x columns to 6, 6, 6, 7,
    8, 9, 11, 13: rows 4 and under 1,190 texels, 6 and under 3,440 (the masters ROM has 4,047 spare), 8
    and under 9,390 (no room without classes of width).
    Changed pixels of 46,080 a frame against today's scaled stamps, N = 4 / 6 / 8, and (against the pines
    as triangles; today's):

    | | against today's | against the triangles |
    |---|---|---|
    | the forest's walk | 100 / 204 / 395 | 4,359 / 4,385 / 4,437 (4,325) |
    | circling | 19 / 88 / 216 | 4,373 / 4,383 / 4,422 (4,363) |
    | from 60 up | 434 / 684 / 996 | 2,010 / 2,064 / 2,142 (1,885) |

    (`build\small_trees\*.png`: today's beside 6 and 8 rows, each flight, with the part that differs most at
    12x.) Tried on the way: the picture brought down by its texels' shares, centred (322 / 520 / 1,023
    against today's on the forest's walk: the crown's lowest point misses the trunk's column by half a
    pixel); the first turn's master's constants for every turn (trees a fifth narrower: gaps in the
    skyline).
  - **What it showed: the saving is not in the pictures.** A small picture spares a stamp its two texel
    steps (two reciprocals and two products of the ~76 clocks of its set-up) and costs its own address.
    The 6 to 8.5 ms credited to it above was two of a stamp's three points not being transformed, and that
    needs no picture and is every far tree's: **`-treetip`**: `pine_scaled`'s second and third points from
    its tip (cy - (d cp) >> 14, cz + (d sp) >> 14 for the crown's foot and the trunk's), the record, the
    engine's program and the raster as they are. Changed pixels against today's: **the forest's walk 2 a
    frame (worst 5), circling 11 (worst 48), from 60 up 0.** A stamp is then one transform (27 clocks) and
    four products where it was three transforms: ~48 clocks a stamp a pass, ~9 ms of the forest's frame in
    two passes (8,429 + 10,348 stamp passes) against three points each time. (The frame's table above had
    counted pass 2's stamps at one point each, which they are only with this: against that table it is
    pass 1's ~3.5 ms: 37 to 45 becomes ~33 to 41.) **Proposed to John: `-treetip` as the rule (the front
    end's alone: `r3f_pines` to follow); the small pictures shelved**, worth building only to carry the
    2 x 2 groups of the 1 and 2 pixel crowns.
  - **One point a tree is the rule (John, 2026-11-13: "ok do the one-point per tree rule").** The model's
    `pine_scaled` (its head has the rule; `-treethree` gives the three transforms back, for comparing) and
    the specification's front end (`r3f_pines`, emu/r3d_front.h): the tip into camera space; the crown's
    foot and the trunk's from it, cx the tip's, cy - (d cp) >> 14, cz + (d sp) >> 14, d the height less x
    the height unit. The record, the back end, the engine's programs and the raster are untouched. Checked
    on flights made again with it: `r3d_frontcheck`, the forest's walk, circling, from 60 up and the climb
    (2.17 M calls and records, all of a frame and each band): the front end's calls are the model's, and
    its planted faults fail, a new one among them (10: the trunk's foot a 256th of a cell too deep);
    `r3d_backcheck -v` and `r3d_geocheck` on the three flights (104,242 stamps' records): each frame's
    record byte for byte, PASS; `r3d_ge2cost -real`: 0 call-bands differ, the engines' times as they were
    (the same calls: 23.6 ms for 42.6 on the forest's walk). The pictures against the three-point rule's:
    2 pixels a frame the forest's walk, 11 circling, 0 from 60 up, as the trial's. **The points
    transformed a frame**: the 12 bands together 40,063 (were 71,414), circling 33,227 (54,709), from 60 up
    33,349 (58,327), the climb 17,226 (22,144); the whole screen as one band 18,017 (were 34,875), 13,319,
    15,713, 6,656.
  - **The walk as a tree, in the specification (John, 2026-11-13: "yes, go on to the tree-shaped walk").**
    First, where the whole screen's 12,404 boxes are asked (the forest's walk): a tree's own 8,999, the
    pines' tiles 1,534, the ground's tiles 1,369, its blocks 381, the low woods' bodies 121. So three
    quarters are a box a tree, and a tree that will be a stamp needs none: off the screen its own set-up
    refuses it for less than a box's ~185 instructions.
    `r3f_ground_tree` (emu/r3d_front.h; the bands' walk with boxes is as it was, and `r3d_frontcheck` still
    holds it to the model): **one walk a frame down a tree of tiles** (a node: 2 x 2 of the next size down,
    its tiles' squares and heights together; a tile as what is drawn from it: the ground's at its level, a
    large tile whole, its pines' span to the tallest tip with a crown's reach past the square, its baked
    pieces' box, its low wood's body's), **a sphere a node** (`r3f_sphere`: the box's own span up and down,
    the curve's drop at its farthest and nearest points; twice its middle into camera space; twice its
    radius with no root; against each side and the near plane: all of it past, off; none of it past any,
    wholly on; else across the edge; under a node wholly on the screen nothing is tested; everything twice
    over and the constants for shifts of 16, since the engine has no shift by one or fifteen), leaving **a
    map of the tiles' states** (2 bits a 16-cell tile, and whether it has pieces or a body). The parts then
    walk in the order they did (the ground's tiles, the pieces, the bodies, the pines: so a tie in depth
    goes the way it did), reading the map where they asked a tile's box and before they look at a
    directory; a block's box, the pieces' and a body's only in a tile across the screen's edge; a tree's
    only if it is one of triangles there (a near one, or one that can't be a stamp: behind the camera when
    circling: without it 3,000 calls more).
    **Checked** (`fpga/hx422_3d/ref/r3d_treecheck.c`, on the .fin of flights made with the one-point rule):
    the tree's calls must be some of the frame's own list (every tile in reach: the list `r3d_frontcheck`
    holds), the same bytes in the same order, and every call it leaves out, run through the second
    engine's simulator with the whole screen as its band, must not reach the raster. The forest's walk,
    circling, from 60 up, the climb (15 frames, 1.39 M calls left out): **none drawn**; the calls that reach
    the raster 10,124, 7,310, 9,284, 3,414 a frame, the lists' own. A fault planted (a sphere's radius less
    a quarter of its side's part) fails on the forest's walk. (Two others, the low side's drop taken at the
    nearest point and the crowns' reach left out, lose nothing on these flights: those margins rest on the
    rule's argument, the sphere holding the box that holds what is drawn, not on the check.)
    A frame's walk, the tree's / the boxes' (the whole screen as one band):

    | | spheres | boxes | directory entries | fields | points | calls |
    |---|---|---|---|---|---|---|
    | the forest's walk | 1,121 | 260 / 12,404 | 1,277 / 27,811 | 370,692 (160 KB) / 314,446 | 19,528 / 18,017 | 20,954 / 19,458 |
    | circling | 1,350 | 482 / 9,330 | 1,410 / 28,796 | 333,025 (147 KB) / 272,779 | 15,852 / 13,319 | 18,219 / 15,812 |
    | from 60 up | 1,335 | 186 / 10,844 | 1,446 / 28,796 | 392,157 (167 KB) / 326,666 | 17,552 / 15,713 | 20,383 / 18,388 |
    | the climb | 1,294 | 112 / 4,972 | 1,154 / 19,310 | 289,279 (128 KB) / 229,164 | 8,354 / 6,656 | 10,392 / 8,490 |

    The tiles looked at (the forest's walk): 3,760 off the screen, 619 across its edge, 245 wholly on it.
    The sphere is looser than the box, so 8 to 22% more calls, 8 to 26% more points and 18 to 26% more fields come
    through, for a twentieth to a fiftieth of the boxes and a twentieth of the directory. The tree's nodes' spans are
    worked here from the tiles' own entries each frame (~6,300 looked up): **a tree-shaped image would hold
    them** (the packer's part: not built).
    **The sphere as the second engine's program** (`fpga/hx422_3d/ref/r3d_ge2sph.c`: `r3f_sphere`'s steps,
    89 words behind the core's program, in no .hex; run on every sphere each frame's walk tests, tapped
    from `r3f_vismap`): the four flights, 19,065 spheres: **0 differ from the specification's states**;
    **129 clocks a sphere** (40 of them the waits fixed in its words; ~90 had been counted), 1.5 to 1.8 ms
    a frame.
    **The forest's frame with it** (the engine's passes, the transform and the sphere measured, a box
    counted, the fields' handling an estimate): the walk ~2.1 ms (was ~27: the spheres 1.5, the 260 boxes
    left 0.5, the directory 0.1); the engine's two passes 23.6 to 26.3 (the calls 8% more); the points 9.2
    to 10.2 (one a tree); the fields ~7.7: **about 43 to 47 ms of the 50**, the reading (~225 KB a frame,
    ~11 ms of the PSRAM's bus) beside it; with a block's facing known beforehand and the bypass ~36 to 40
    (estimates). Next: the tree's nodes in the image (the packer), the walk's own steps (down the tree, the
    map) as the engine's program, and the fields' handling measured.
  - **The tree in the image (2026-11-13; committed before it: 908851b, ab13a3b, b896ea6).** `tinpack.c`
    writes the tiles' tree after the walking data (the header's 24: its place, 28: its bytes; nothing before
    it moves, and an image without one still opens): a node is 2 x 2 of the next size down, from a 16-cell
    tile to the whole world, size 0's nodes row by row, then size 1's ...; 4 B a node: the lowest and the
    highest height of what is drawn from its tiles whatever the level (the ground at every level, a large
    tile's for each tile under it; the baked pieces' box; the low wood's body's), what it holds (pines,
    pieces, a body), how far a piece's or a body's box stands past its tile's square. The pines' span is
    not in it: the ground's, 24 under to the tallest tip over, which is the frame's to add. The 2048 world:
    87,380 B (the image 12.17 MiB: 177 KB over the 12 it was meant for, as it was 90 KB over before; 1.87 MB
    inside the 14 it may have).
    `r3f_vismap` now walks that: from the nodes of 16 tiles a side that touch the frame's reach, down;
    a leaf a 16-cell tile, or a large tile drawn whole; under a node wholly on the screen no sphere. The
    spans are looser than the frame's own (every level's heights, world-aligned squares) and the walk is
    shorter. `r3d_treecheck` on the new image, the four flights: the tree's calls are the list's own, in
    its order, and what it leaves out draws nothing; the fault fails; `r3d_frontcheck` and `r3d_ge2sph`
    (0 differ) as before. A frame, the stored tree's walk (the tree worked each frame, above; the boxes'):

    | | spheres | nodes read | boxes | directory | fields | points | calls |
    |---|---|---|---|---|---|---|---|
    | the forest's walk | 468 (1,121) | 468 | 302 (260; 12,404) | 1,287 | 375,973 (370,692; 314,446) | 19,938 (19,528; 18,017) | 21,251 (20,954; 19,458) |
    | circling | 478 (1,350) | 478 | 511 | 1,434 | 337,814 | 16,122 | 18,428 (18,219; 15,812) |
    | from 60 up | 456 (1,335) | 456 | 212 | 1,476 | 397,871 | 17,998 | 20,742 (20,383; 18,388) |
    | the climb | 492 (1,294) | 492 | 134 | 1,183 | 297,178 | 8,583 | 10,612 (10,392; 8,490) |

    The walk is then ~1.3 ms of the forest's frame (the spheres 0.6 at 128 clocks, the boxes 0.6, the
    directory 0.1), 1.9 KB of nodes read; the frame **about 42 to 46 ms** by the same sums.
  - **More levers (John, 2026-11-13: "are there any more levers we can pull to optimize?")**, estimates
    unless said: (1) the first pass by programs of its own, which only say whether a thing draws and in
    which rows (a stamp ~30 clocks for 61 to 76, a ground call ~33 for 53 to 62): ~6 ms, microcode alone;
    (2) the fields taken by the reader's own logic, and the image's positions apart from its materials (the
    first pass reads positions): ~5 to 7 ms, the reader's logic and the format; (3) a block's facing known
    beforehand: ~4 to 5 ms; (4) the engine's bypass: 2.5 ms measured; (5) one picture for a 2 x 2 group of
    the 1 and 2 pixel crowns: ~2.5 ms, a change of look far off; (6) a node's bound tighter than a sphere:
    ~1 to 2 ms; (7) what is hidden behind a ridge or nearer trees not drawn: not measured, wants the
    drawing front to back, which changes how a tie in depth goes; (8) the front end and the engine as two
    processors side by side, the frame the larger half and not the sum: the logic isn't there unless the
    calls' reader's going frees it. (1) to (4) together perhaps 30 to 35 ms, for they overlap.
  - **The first pass by programs of its own, measured (John: "do the lean first-pass programs"; the tree's
    work before it committed, c31e87c).** `fpga/hx422_3d/ref/r3d_ge2lean.c`: two programs for the second
    engine, 96 words behind the core's (a call's 58, a stamp's 38): each the engine's own less what only
    the raster wants (its fields, the planes, the lights and the haze, the texel steps, the trunk's
    columns), the facing test first, the band's two row tests left to the pixel bounds; the answer is that
    it draws (a word written, its rows in two) or the program just ends; a call with a corner behind the
    near plane goes to the engine's own slow path. Run beside the full programs on every call a frame's
    walk as a tree makes (the stored tree's image), the whole screen as the band: **the same answer each
    call, draws or not and the same first and last row, on the four flights** (0 differ; the lists' entries
    are the rows' own bands, 12,862 a frame on the forest's walk). A frame's first pass, the full programs
    / the lean:

    | | calls | the full programs | the lean |
    |---|---|---|---|
    | the forest's walk | 21,252 | 15.0 ms | **12.0** |
    | circling | 18,428 | 12.9 | 10.4 |
    | from 60 up | 20,742 | 14.2 | 11.3 |
    | the climb | 10,611 | 7.2 | 5.8 |

    A ground call 60 to 64 clocks -> 50 to 51, a stamp 68 to 76 -> 54 to 59, a tree's triangle 94 -> 62.
    **About 3 ms, half the 6 estimated**: a call's time is not its instructions (about 29 of the ground's
    50 clocks, 33 of a stamp's 58) but its waits one behind another: a missed corner's reciprocal and two
    products, then D's six products, then the branch, then the end. The engine sits idle in four clocks of
    ten. So the lever left in the first pass (and the second, which is made the same way) is **two calls
    at a time**, each one's steps in the other's waits, as the transform's three points are: perhaps 40%
    off both passes, ~9 ms (an estimate); it wants a second set of the call's registers and indexes in the
    engine and a program store of 1,024 words.
    (Found on the way: `r3f_ground_tree`'s map was made before the sine table on a run's first frame, so
    that frame's map let every tile through: more calls, nothing lost. The table is made by whoever walks
    first now.) **The forest's frame with the lean first pass: about 42 ms** (the first pass 12.0 and the
    second 11.2 measured, the points 9.3 to 10.3, the walk 1.3, the fields ~7.8 an estimate).
  - **John's question the same day: no mixer in the 3D core (a plain PCM stream's player in its place), and
    a second engine in the room?** Checked against the last fit (seed 2) and the RTL, nothing fitted: the
    logic free 1,035 to 1,126 LE; `hx_mix` 2,321 LE and **4 M9K** (its voices' RAM 2, its program 1, a
    table 1); an engine 2,473 to 2,509 LE and 10 M9K (its program 3, the register file's two copies 3 and
    3, the reciprocal's table 1); **the DAC runs at 46.875 kHz** (96 MHz / 2,048), not 44.1: a plain player
    takes a stream made at that rate, or wants a rate converter; there is no stream player to measure (the
    stream voices are the mixer's own; `hx_fstream` is the FMV's port, 295 LE and 2 M9K); the pattern
    generator `hx_3d_gen` is 342 LE; the calls' reader's cache (`tagr`, `to`, `ts`, `tv`) 5 M9K. A second
    engine sharing the first's program and table by the blocks' second ports wants 6 M9K: 2 free + the
    mixer's 4, with none over for the front end's own (the tiles' map, a larger program). Recommended: not
    now: one engine fits on these estimates, the front end's own logic isn't sized yet, and the chip would
    stand at 95 to 97%; room first from what the overworld doesn't use (the FMV's port, the pattern
    generator: John's to say) and from the calls' reader when the front end takes its place; a trial fit
    when the front end's logic exists; the mixer kept as the reserve.
    **Corrected the same day** (John: "We don't do fmv in the 3d core. We can get rid of that"): the FMV's
    port can't go. It is how every 3D frame reaches the SNES (decision 8, "Deliver", above: the core writes
    its records into the ring and the FMV player takes them from `hx_fstream`'s port by DMA and the siphon:
    `hx_fmv_start_core(..., HX_3D_RENDER)`); it was wrong to list it as room. Nothing removed. What is left
    of that list is the pattern generator alone (342 LE, no M9K; the C4 bring-up ROM uses it).
  - **The pattern generator out of the core (John: "We don't need the test pattern").** `hx_3d_gen` is in
    `hx_3d_if.v` only with `HX_3D_PATTERN` (`build-fpga -Core3D -Pattern3D`); without it `$3CFA` bit 1
    delivers nothing, so the C4 ROM wants a core built with the switch. `tb/hx_3d_if_tb.v` passes either
    way (4,677 checks, both engines). The trial fit (`-Core3D -Ge2`): 13,955 to 13,993 LE (91%; it was 14,282 to 14,373), 54 of 56 M9K, 96 MHz met on seeds 3, 5 and 2 (+0.138, +0.142, +0.100 ns).
  - **Two calls at a time, modelled (John: "try two calls at a time").** `fpga/hx422_3d/ref/r3d_ge2two.c`
    (the lean programs now in `r3d_ge2lean.h`, shared): each call of a frame's first pass run alone on the
    simulator, its words taken down as they issue (`e_trace`), then the calls run two at a time: one word a
    clock, the older call's first; a call's word no sooner after its own last than it was alone; one result
    landing in the register file a clock; one sum of products open at a time; a call ending as it does
    alone, the next in order taking the free place. One at a time the model gives the simulator's own
    clocks, to the clock. The first pass, a frame, ms:

    | | one at a time | two, the corners ready | two, waiting for a corner the other projects |
    |---|---|---|---|
    | the forest's walk | 12.0 | **8.0** (1.50x) | **9.2** (1.31x) |
    | circling | 10.4 | 6.9 (1.49x) | 8.1 (1.28x) |
    | from 60 up | 11.3 | 7.7 (1.48x) | 8.9 (1.28x) |
    | the climb | 5.8 | 3.9 (1.47x) | 4.7 (1.21x) |

    The third column is the calls as the reader gives them today: 5,425 calls a frame (the forest's walk)
    read a corner the call before them is still projecting (a strip's next triangle), and wait for that
    call's end. The second is what calls would do with their corners projected beforehand (a tile's
    points in threes, as the transform's are). **3 to 4 ms of the first pass**; the second pass is made the
    same way, but its two calls would also share the raster's fields, which this doesn't model. What it
    would want in the machine, not built or sized: a second set of the call's registers, indexes, program
    counter and wait; a product's sum each, or the rule above; a reservation of the register file's write
    by its clock; the lists' writer keeping the calls' order.
- **A second geometry engine?** (John, 2026-11-12: "If we have the LE's to support it, could we add a redundant
  geometry engine to the fpga to help speed things up?") The fit's own count: the engine is 2,189 LE, 6 M9K,
  12 multiplier elements; the core has 1,615 LE, 12 M9K and 72 multiplier elements free. So the blocks and the
  multipliers are there and the logic is 574 LE short, at a 90% fit whose timing a changed constant broke.
  Where it would come from: the mixer is 2,207 LE (the overworld's music wants two lanes of it), the raster
  8,897. What it would buy: the engine is the frame (the raster ~9% busy when measured), so two could near
  halve the geometry's time if the bus feeds both (PSRAM: a word in 8 clocks) and the raster takes two
  streams; the order two engines' triangles reach the raster in must then be a rule (a tie's winner is the
  later one), or the pictures aren't the specification's.
- **Found on the way: the low woods' bodies cost frames.** Drawn from the pack to the ground's whole reach
  (they were the model's within 96 cells), the circling flight makes 37,094 triangles a frame where it made
  30,505, and takes 25.7 ms where it took 20.9; the cliff's walk 20.8 for 15.1. Their reach wants a limit
  (John's call).

### Order of work

1. The clean-ups above; the benches byte-identical.
2. The palette and pixel format **in the model first** (`r3d_ref`): the material table, family and
   shade, subtract CGRAM, the light layer's tint and INIDISP for the time of day, the viewer, cart
   clips. It changes the colour RAM and the record, so it is settled before more RTL.
3. The render state and resolve-at-encode in the RTL, bit-exact to the model.
4. Step 3c rebuilt round the per-frame drawable list and the grid generator, and the burst port.

Open, for John: retiring the OBJ layer's 3D uses (the mesh-sprite OBJ path, the sprite-line siphon
rule, the OAM upload, `objmock`) once everything draws in BG1; not to be removed without asking.

## Open items

- ~~**The colour-math palette:** 16 materials x 4 light levels that read well added together, and
  how dithering looks on it~~ (2026-11-09: replaced by 8 families x 8 shades, subtracted; "The
  plan" above).
- How fast the terrain window can be refilled at the airship's top speed (now 60 cells a second
  with boost: 3 cells of new ground a picture).
- **The register page overlaps the multiplier** (found 2026-11-08, writing the PC emulator):
  `$3C30-$3C39` above (yaw, pitch, the pad, its slot, the star rate, the moon) is the multiplier's
  `$3C30-$3C3B`, which "The core" keeps. The emulator moves those ten bytes to `$3CF0-$3CF9`
  (docs/emulator.md); to settle before the RTL.
- ~~The low woods rise out of the ground near the edge of their range~~ (John, 2026-11-08): their
  bodies were drawn only within 40 cells, rising over the last 10, and the 16-cell camera sees far
  past that. Now 96, rising over the last 20 (`-forestr R[,RISE]`; `40,10` the old): the forest
  route has no holes either way, its worst frame 16.88 -> 16.98 ms.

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
   **The world engine** (2026-11-07, `fpga/hx422_3d/ref/w3d.c`, included by the model; the spec
   is "The 65816 interface" above): the live tables in the spec's layout (a sprite's 32 bytes
   round-trip), the 60 Hz step (the pad through the preset, velocity, forward along the yaw,
   turning, the pass map's walk and fly rules at the centre, a box's corners and a cylinder's
   four extreme points, solid shapes, sliding x then z, BUMPED and BLOCKED, ground, zone, ON
   GROUND, CAN LAND; then contacts by bounding circles and shape against shape), and the 20 Hz
   snapshot (poses with children resolved, the follow camera, the lights into the renderer).
   Turning is checked too: a ship turning in place swings its corners into a wall (the first
   run's flyers broke the rules 38,904 times out of 72,000 steps until it was). Point lights add
   (1 - d²/r²) x level to terrain vertices and model faces; with none the records are unchanged.
   `r3d_ref world`: 40 walkers wander 3,000 frames (turned round when blocked, as a game would)
   and never stand off WALK ground; 24 flyers climbing and sinking at random for 3,000 frames
   are never under a block height or in a wall; an airship flies a cut pass through the highest
   peak's range and is stopped 10 cells to the side at the same height; 16 walkers driven at a
   town never enter its footprint; 3,699 random box and cylinder pairs agree 100% with a sampled
   reference (shapes grown and shrunk by 0.075 cells, 301 pairs too close to call left out).
   `-worldbreak 1/2/3` (walkers ignore WALK, flyers the block height, boxes turned the wrong way)
   each fail it. `r3d_ref wfly <dir> <n>`: the airship driven through the pad register by a small
   autopilot (pure pursuit along the legs, easing off near a waypoint, no boost in the pass) over
   both towns (zones 1 and 2 reported), through the pass (scraping its walls for 17 frames,
   BUMPED), the afternoon into night with the lanterns and the ship's lamp lit, the camera
   following; 480 frames, 1,440 core steps, 5.5 ms a frame (worst 7.7).
   **Ground fog zones** (2026-11-07): the table above, copied at the snapshot, drawn by the
   renderer as a sheet of max(2, radius/8)-cell quads. `r3d_ref fogcheck`: 3 zones in valleys x 6
   views (from above, a slant, from inside); each view drawn with and without fog; for each pixel
   the ray to the ground (from the fogless depth) is crossed with the fog's top in the world's
   curve (bisection) and the formula gives the opacity there; binned by that, the share of fog
   pixels matches within 3 points (e.g. opacity 4-8: 36.9% against 36.7%), and where no crossing
   is in front, 0.8%. Left out, as too close to call: crossings nearer than the near plane (1
   cell: the sheet is clipped there, as everything is), ground within 0.6 cells past the top along
   the ray (the depth test's rounding decides), and steep opacity jumps. `-fogbreak` (inverted
   opacity) fails it. Opacity blended in perspective (`-alpersp`, a divide a pixel) measured no
   better, so the plane stays flat on the screen. In the flight: evening fog in the second town's
   valley (the lit roofs glint through it) and in the pass, the density scripted by the game.
   **Material borders in the coarse rings** (2026-11-07): on the cart a clean snow/rock border far
   off became one evenly dithered square (the quad mix spreads a quad's two materials over all of
   it), which split into two solid triangles close up. Two fixes built behind options and compared
   on a snowy peak at middle distance: `-halfmix` (the mix baked per triangle half, the cells each
   side of the quad's diagonal; no new hardware, the table doubles) keeps the blocks, only finer;
   `-matblend` (per vertex at each level the two commonest materials of the s x s cells round it
   and the second's share; a triangle takes one pair, A the material two corners share, B the
   commonest other among its corners', and each corner's share of B, interpolated across the
   triangle as a plane like the opacity; a pixel is B where its share beats the pattern; in the
   slide past halfway the coarse triangle's pair and its corners' shares at the fine vertices, the
   way the heights are taken) makes the borders follow the land: snow, rock and grass meet along
   their own lines, dithered only along them. Pops with it: 0.09 / 0.14 areas a frame (sunset /
   noon), coastal 0.03 / 0.06; culling, shadows, model shadows, fog, clipping and the world checks
   all pass with it on; without it the records are byte-identical. Hardware: one more plane a
   triangle and a compare a pixel on the opacity's datapath, 2 more bytes a vertex a level.
   **And in the slide:** on the cart the triangles still changed sharpness one at a time as the
   camera came closer: past halfway in the slide each took the coarse level's (softer) shares at
   once. Now in the slide a triangle takes the coarse triangle's pair and each vertex's share of B
   is slid from its own level's to the coarse level's by the vertex's own k, as its height is, so
   a border softens with distance (`-mbswitch`: the old switch). `r3d_ref kpops <n>` measures it:
   the camera stays and only the slide moves an eighth of a cell (as if the camera had), so a
   change is a switch, not motion: material changes 26.5 pixels a frame with the switch (a line of
   whole triangles flipping at the slide's halfway distance, in POPDIR's pictures) against 16.4
   with the shares slid (scattered pixels creeping along borders, and shorelines moving as the
   ground slides); with no morphing at all, 0. (`mpops` moves the camera itself; ordinary motion
   swamps it, ~4 areas a frame either way.)
   **`-dither2`, a cleaner dither to try** (2026-11-07, John's idea): no dither coarser than 2 x 2.
   The light goes to the nearest half level, a half drawn as a checkerboard: the 4 levels and 3
   halves, 7 shades a material. Material blends and opacity use the 2 x 2 ordered pattern
   (quarters). Terrain reads as flat tones with a fine checkerboard between them instead of the
   4 x 4 crosshatch; the sky becomes 7 bands; borders and cloud edges tighten. Pops 0.16 (0.14
   with the 4 x 4), the slide's material changes 13.3 pixels per eighth of a cell (13.6); culling,
   model shadows, fog and the world checks pass with it. Hardware: smaller than the 4 x 4 (a
   2 x 2 table, and the light's compare is one bit).
   **Water popping near the camera with `-dither2`** (2026-11-07): `mpops` now also counts water
   areas (8 x 8) whose mean light level jumps a quarter level or more in an eighth of a cell, with
   WATERDIR pictures. The big cause was a bug every mode had: the camera's sun (the exposure, the
   day/night palette, the shadow sweep's direction, the clouds' light) used the camera's longitude
   rounded to the 2-cell step a vertex uses, so every 2 cells of travel all the light stepped at
   once; the 4 x 4 hid it, `-dither2` showed it as whole areas flipping between solid and
   checkerboard. Now continuous (`cam_hour`: the core interpolates the sine table): water jumps
   0.19 -> 0.06 a frame at a low sun, 0 at noon. Tried and not kept: haze starting further out
   (worse: the haze's gradient is what makes a threshold sweep as a line rather than a whole flat
   area flipping at once); `-gouraud` (the light and haze per vertex, a plane across the triangle;
   kept as an option, no measurable gain here); `-dither2q` (the light in 2 x 2 quarters, 13
   shades; jumps a quarter level more often). What is left, a few jumps at a low sun, is the cost
   of 7 shades on calm water.
   **And as the sun moves:** on the cart the water near the first cape still popped. `wfly` with
   WJUMP=n (and WJTIME=1) renders each frame's camera against a frame's travel, or against the next
   frame's time: the travel gave a stray jump every few frames, the time whole patches (9 areas at
   frame 47 near the cape): calm water's light is nearly even, so as the sun moves (fast: the demo
   squeezes a day into ~74 s) each half-level crossing flips a patch at once. So under `-dither2`
   the water keeps the 4 x 4 light dither (`-nowater4`: not), land and sky the 2 x 2: frames with
   water jumps 40 -> 13 of 480, and those 13 (frames 81-103, sunset, the exposure moving fast)
   match the 4 x 4 version frame for frame. The per-material dither choice is the design's own.
   **Defaults** (John, 2026-11-07): the 2 x 2 dither (with the water's light 4 x 4) and the
   per-vertex material blend are now the model's defaults; `-nodither2 -nomatblend` gives the
   records of before, byte for byte. With the defaults every check passes (clipping, shadows,
   model shadows, culling with sprites and clouds, fog, the world) and every planted fault fails;
   pops 0.09 areas a frame, the slide's material changes 13.3 pixels an eighth of a cell.
   **The near ring, for walking** (2026-11-07, `-near R`, off by default: the game would turn it on
   by altitude): inside ring 0's hole each cell is 8 triangles fanned from its centre through its
   edges' midpoints (on the edges: no neighbour cracks); the centre is the mean of its corners plus
   baked detail noise (+/-4 height units, land only). Toward the ring's edge it slides by the
   vertex's distance from the camera to ring 0 exactly (the noise fades, the centre goes onto the
   cell's diagonal, so the fan is then the cell's two triangles); the outermost cells skip their
   outer midpoints. Light: ring 0's for the triangle each lies in (camera-independent) plus the
   bumps' shading (the face's sun light less the flat surface's), which fades with the noise.
   Material pair and shares are ring 0's triangle's, at the half points. Ground at its true height,
   the open sea flat at SEA (the first try averaged clamped heights for land and true ones for
   coasts: a centre at two heights, 208 crack pixels in 120 frames; now 2, the baseline). At walking
   height (POPALT=1.5 for pops, kpops, mpops and fly): pops 0.02 areas a frame with or without it;
   the slide moved an eighth of a cell (kpops now moves the near ring's slide too) jumps 0.62 areas
   a frame, the fading bumps flipping whole near triangles across the 2 x 2's half-level steps;
   `-nearfine` keeps the near ring's ground on the 4 x 4 light dither (as the water): 0.02. Open:
   whether the near ring's 4 x 4 texture passing to ring 0's 2 x 2 as the rings step reads as a pop
   on the TV. Culling stays identical with it; a walking frame ~5.0 ms (4.8 without).
   **Coast triangles popping near the first cape** (2026-11-07, ~5 s into the cart flight): not
   the coast's geometry. A sea depth bias (`-seabias N`) barely moved the water/ground flips of a
   1/64-cell step (27 -> 21 pixels a frame, thin lines at the horizon); the slide and the ring steps
   change nothing there. `wfly` with WJUMP/WJTIME/WJALL found it: advancing the clock one frame
   flipped whole flat-lit triangles at once, land and water. The demo puts a third of a day into
   24 s and the clock moves in 1/1024-day steps, each at sunset a visible change (up to 4x by the
   exposure), so every triangle near a 2 x 2 threshold flips on the same frame. Measured over the
   flight (areas a quarter level+ in one frame): 743 land / 248 water; a slower demo clock (WFSPAN=120)
   527 / 132; the exposure capped at 2x (`-expmax 512`) 639 / 103; both 459 / 101; with `-gouraud`
   420 / 106. The game's day will be 20-30 minutes, and the time register goes to 16 bits so the sun
   moves a little every frame (next).
   **The globe and the sky** (2026-11-07, John: a 20-30 minute orbiting sun; flying round the world
   outruns it; stars that differ by where you are; a later day/night switch is one write to the
   time register). *The time register is 16 bits* (1/65536 of a day; the sine table interpolated by
   the fraction): at a slow day's pace the light's quarter-level jumps go from batches (7 frames,
   ~9 areas each) to single triangles now and then (48 frames, 1-2 each). *Latitude* (`-globe`,
   option 1: world z runs pole to pole, 1,024 cells, and does not wrap; the polar ice is the edge;
   `-zeq` the equator's z): the sun from hour angle, latitude and declination (`opt_tilt`, the
   season); at the equator exactly the flat world's. `r3d_ref globecheck`: the equator's sun equals
   the flat world's; at the north pole the sun circles at the declination's height; the noon sun
   stands 90 - |latitude - declination| up from 80 S to 80 N; the stars' north pole stands at the
   latitude, due north, at every hour; `-globebreak` (latitude's sign flipped) fails all of these.
   The midnight sun falls out of it (75 N at the summer declination: lilac twilight at midnight;
   75 S: polar night). *The sky's bodies* (`-sky`, drawn in the sky's pixels after the raster, so
   terrain, clouds and mist hide them): the sun a 5-pixel disc in colour 13 (the road's slot,
   turned the sun's: warm white by day, orange setting; the town walls go to sand) with a glow a
   level brighter out to 12 pixels; the moon a paler disc; 400 stars from a fixed catalogue (right
   ascension, declination, brightness) on the celestial sphere turned by the local hour and tilted
   by the latitude, each hemisphere its own sky, fading in as the daylight goes, one white pixel
   each. ~400 rotations a frame; nothing stored or sent but the catalogue.
   **The world's size sets how fast the sky turns as you travel:** the stars are fixed to the
   planet, so flying east turns the sky by the change of local time and flying north tilts it by the
   change of latitude. At 2,048 cells round (the placeholder) the airship's 15-30 cells a second turns
   the sky 2.6-5.3 degrees a second, which on the cart read as stars sliding the wrong way as it flew
   forward (the demo's fast clock added ~5 degrees a second more). `-worldc C` sets the circumference
   (latitude scales with it, pole to pole C / 2): 8,192 cells gives 0.66-1.3 degrees a second and a
   4.5-9 minute lap. `globecheck` passes at both sizes. (`wfly`: WFSTART the flight's start time,
   1024ths.) John: the size will come from the globe tool's radius (big enough not to repeat, no
   wasted space). Even at 8,192 the stars still visibly rose on a walk (0.69 px a second), so
   **the star rate** (`-skyk K`, the core's `$3C37`): the stars answer travel at K of the true rate,
   as if their sphere were a planet 1/K the size; the sun and moon keep the true rate. `skywalk`
   measures it (a straight walk, the clock held, looking up): 8,192 cells walking 4.7 cells a second
   gives 0.69 px a second at K = 1, 0.17 at 1/4, 0.08 at 1/8 (predicted 0.62 x K: the screen's edges
   move a little more). John chose 1/8 after cart clips of the walk and the airship. The hemispheres'
   skies still differ, by K x 180 degrees pole to pole.
   **Defaults since 2026-11-07:** `-globe`, `-sky`, 8,192 cells round, star rate 1/8 (`-noglobe
   -nosky -worldc 2048` gives the earlier pictures byte for byte). The `shadows` check's ray march
   had the 2,048-cell world's longitude built in; it now takes the hour from the world's size.
   **The sky's gradient by elevation** (2026-11-07): each row's shade from its ray's elevation
   through the camera's pitch (there is no roll), put back on the row a level camera sees it on, so a
   level camera's sky is unchanged and looking up shows the dark zenith instead of the horizon's
   band at the screen's foot. `-skyrows` the old way (with `-noglobe -nosky -worldc 2048`: the old
   pictures byte for byte).
   **The moon** (John: its own pace; not visible by day, or only lightly): its own clock, the
   elongation (`-moon E` 1024ths, the core's `$3C38`), a turn every `-moondays` days (8), so it rises
   later each day; its declination swings with it. Phases from the geometry: each disc pixel (radius
   4) a point on its sphere, lit if it faces the sun, so crescents, quarters and gibbous fall out and
   the lit side faces the sun. The dark side is the sky with no stars through it. By day, and through
   dusk, only its lit pixels as the sky a level brighter (colour 13 is warm while the sun lights
   anything, which turned it orange at sunset); white once the sky is dark. `r3d_ref mooncheck`: 938
   views over the month, the day and 60 S-60 N, the lit share of the disc within 0.08 of
   (1 + cos phase) / 2 and the lit side toward the sun in all 410 crescents and quarters; a day on,
   the elongation 1024 / moondays further; `-moonbreak` (lit side away) fails.
   **Mesh sprite animation** (the tables above): frame swaps (meshes in a row), loop / ping-pong /
   once with FINISHED, pitch and roll spins, swings and a bob, a clock by time or by distance moved.
   The walker was built facing sideways (its legs one behind the other along its heading); rebuilt
   facing +x, with four stride frames (meshes 3-6: legs apart, passing, apart the other way,
   passing; arms against the legs). The demo: walkers on the walk by motion (stride cycle 1 1/3
   cells), the airship rocking (pitch 5, roll 8, bob 4 units, 4 s). `r3d_ref animcheck`: 300 timed
   runs against each mode's sequence written out tick by tick (random lengths, holds, speeds), the
   snapshot's mesh, the spins, the swings and bob in range and never written back, RESTART; 100 runs
   by motion, standing still holding the frame; `-worldbreak 4` (a frame held a tick long) fails.
   Cost: per slot a few adds and a divide at 60 Hz, two sines at 20; the frame times didn't move.
   **Mesh objects on the SNES sprite layer** (2026-11-07, a mockup: `r3d_ref objmock dir`). John
   wanted colours of their own for the hero, the airship and some objects (region palettes later)
   without cutting the terrain's. Merging terrain colours was tried and dropped: the three greens
   and two waters carry most of the ground's variety. Dark forest and dark rock were later merged
   anyway (the sun and moon on BG2, below), to free colour 11 for the night light.
   BG3 can't carry them (2bpp: 3 colours a tile, and it is the light). Instead the hero, the airship
   and sparse landmarks draw on the OBJ layer in palettes 4-7 (15 colours each, CGRAM 192-255): 4-7
   take colour math, so the light layer shades them as it does BG1 (night, shadows, lamps), and the
   renderer already decides each pixel's front, so a cloud, fog or terrain pixel in front of an
   object goes to BG1 with the sprite's pixel left clear: clouds pass in front (the mockup's
   `ship_clouds`). Which layer: the slot's animation state byte 3 (0 BG1, 4-7 an OBJ palette). The
   models stay models (perspective, turning, animation), so their size goes as 1 / distance; the
   camera's nearest approach sets the worst case. John's scale: walking, the camera 18 cells back and
   36 degrees up (the hero ~11 x 17 px); the airship no nearer than ~15 cells (~77 x 38 px). VRAM:
   134 OBJ tiles, double-buffered as two sets of 67 (OBSEL base `$8000`, name select 2; see
   "VRAM"). In 8x8 entries the scenes take 37 (on foot: hero, castle, windmill), 43 (airship low),
   19 (high) and 22 (in the clouds); worst line 10 entries of 32. John: only the walker, the airship
   and sparsely placed objects use it, so the budget holds. **Cart-tested** (2026-11-07,
   `snes/obj_siphon/`): a siphon H-blank breaks the next line's sprites whatever the timing, so the
   core skips the siphon above sprite lines, at most 120 a frame (the sprite-line rule, under "A
   frame's delivery").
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
   **Step 1 built 2026-11-08: the shell.** `build-fpga -Core3D` (`HX_CORE3D`) is the lean core with
   the actor engine replaced by the spec's windows (`hx_3d_if.v`: the table, the page, its upper
   half at `$3CF0` as the emulator has it, the game's tables at `$32:6000`, the results), and
   `$2808-$2809` reading '3' 'D' (interface 0.1). Bench `tb/hx_3d_if_tb.v`: every byte of every
   window, the halves apart, what must not answer; three planted faults fail it. Fit: **7,018 LE
   (46%), 26 of 56 M9K, 16 of 112 multipliers**, worst slack +0.143 ns at 96 MHz, so 8,390 LE and
   30 M9K for the renderer and the engine (the renderer's estimate: ~29 M9K, tight; the windows'
   6 could be packed tighter). Cart test `snes/c3_core` (`hx422_c3.sfc`): swap in, the mark, every
   window written and read back, the multiplier, the mixer and the ARM on the 3D core, swap back;
   ALL OK in the PC emulator, the cart to run.
   C3 passed on the cart (2026-11-08).
   Step 2, built: the core delivers frames itself. `hx_3d_gen.v` writes records in the 192hq
   player's layout into the ring on the second bus, through the actor port, which can now write
   (`hx_sram2` `ae_we`/`ae_wdata`; the 2D core ties it to read). The delivery registers:
   `$3CFA` bit 0 on, bit 1 the test pattern; `$3CFB-$3CFD` the ring's base; `$3CFE` its slots.
   While on, the core is the other end of the player's mailbox in the ARM's place: it snoops the
   count the player writes at `$2BC0-$2BC1` (taken at the high byte) and answers `$2BCC-$2BCD`
   (frames written), `$2BCE` (0) and `$2BCF` (1, running); the command block's read of those
   four bytes is gated off. A frame starts while written − used < slots. The pattern's
   specification is `emu/r3d_pattern.h` (diagonal bands moving a tile a frame, the frame number
   in binary along the top-left 16 tiles); `tb/hx_3d_gen_tb.v` checks the arbiter's SRAM against
   it byte for byte, under mixer and mover traffic (208,929 checks; planted faults in parity,
   room and the row multiply all fail). SNES side: `hx_fmv_start_core(path, HX_3D_PATTERN or
   HX_3D_RENDER)`; the header (`r3dlive.hxv`) supplies the layout and a silent soundtrack.
   Test ROM C4 (`hx422_c4.sfc`): 30 s of the pattern, pass at 570+ shown and no faults;
   passed on the cart (2026-11-08).
   7,452 LE (48%), 26/56 M9K, slack +0.147 ns. The PC emulator follows the same protocol, so
   its rendered frames (`HX_3D_RENDER`) arrive the way the RTL renderer's will; the ARM no
   longer has a live-clip path. Next, step 3: the renderer's stages replace the pattern.
   **Step 3a, built: the back end** (raster and Z, shade and dither, encode), back to front so it
   meets step 2's delivery at once. Its input is a *scene*: a frame of set-up triangles, the seam
   between the setup and the raster, which `r3d_ref -tridump` writes (`fNNN.tri`, with the record
   the model drew as `fNNN.prec` in the player's layout). The format is in the model's `tridump`
   comment: 48 B a triangle (bounds, three Q4 vertices, the Z plane, the blend or opacity plane,
   material, light, see-through, flags), the shadow casters after the triangles that draw, the
   sky's light a row and the CGRAM in a 512 B header. The specification is `emu/r3d_back.h`,
   written the way the RTL works (six bands of 32 lines in the SNES's order; two passes a band;
   the band's tiles encoded), and `r3d_backcheck` checks it against the model: 40-frame flights
   plain, `-forestpath`, `-sun -sprites`, `-clouds` and all four together, every record byte for
   byte; four planted faults (tie order, the crease rule, the sky's dither, the shadow window)
   each fail it. Not yet in the back end (the dump refuses them): the sky's bodies (`-nosky`), the
   light plane (`-gouraud`), the sprite layer and the hero's silhouette, `-seabias`.
   `hx_3d_rast.v`: a pixel a clock in a two-stage pipeline from running sums (three edge
   functions with the top-left rule, Z with iz0 folded in, the blend/opacity plane), Z and colour
   in block RAM addressed {row, x} (8,192 x 16 and 8,192 x 10: material, the lit and shadowed
   levels already dithered, plain ground, the mark), setup on one pipelined multiplier (ten
   products, the operands and two half-products registered for 96 MHz), the encoder 8 pixels read
   and 6 bytes written a tile row. A triangle that misses the band costs its 4 bound bytes.
   Registers: `$3CFA` bit 2 the scene, `$3CFF` its address in 2 KB units; the frame times at
   `$32:69F0-69F3` (last, longest; 1024 clocks a unit). The core's ring is 3 records
   (`HX_3D_RECS`, `$28000-$44200`) so the scene fits above it (`HX_3D_FREE` `$44800`, up to
   ~4,890 triangles); `hx_3d_scene_load` puts a .tri there (LOAD2), `hx_fmv_start_core(...,
   HX_3D_SCENE)` renders it every frame. Bench `tb/hx_3d_rast_tb.v`: two of the forest flight's
   frames (5,813 and ~5,900 triangles with clouds and shadow casters), even then odd, through the
   real arbiter under mixer and mover traffic, byte for byte; `r3d_scenecut` makes smaller scenes
   (the mirror writes their records) for quick runs. Test ROM C5 (`hx422_c5.sfc` + `r3dscene.tri`,
   which `emu/build.ps1` makes: the airship over the coast, 2,700 triangles): 30 s, the counters
   and the render times; ALL OK in the emulator (2026-11-08), and the scene right on the cart
   (2026-11-08), **RENDER MS 23, max 24** (access length 5). Its scene takes 28.8 ms a frame on
   the bench at `+cart` (access length 6, the SRAM model's shortest; the cart runs 5, light
   traffic): ~258,000 bus accesses at ~9 clocks dominate (each triangle's 4 bound bytes six times,
   the overlapping ones' 48, the record's 34,816 written); the pixels are ~10%. Planted faults
   in the RTL, on the full forest frames: tie order, the top-left rule, the crease rule, the sky's
   dither and the shared slots' boundary each fail it. Fit: **11,903 LE (77%), 52/56 M9K, 24
   multiplier elements, slack +0.141 ns at fitter seed 3** (`build-fpga -Core3D -Seed 3`; seed 2
   missed by 0.018 ns in the mixer). The setup's multiplier is pipelined (operands, two
   half-products, sum): unpipelined it missed 96 MHz by 4.2 ns.
   The triangle list is a test harness: the real front end streams geometry from the terrain per
   band and never stores triangles.
   **Step 3b, built: the setup**, on a microcoded geometry engine (2026-11-08). The scene is now a
   frame of camera-space triangles, the model's `triangle()` calls (`r3d_ref -tridump` also writes
   `fNNN.vtx`, R3V1: the .tri's header plus haze_k and the focal length; 41 B a call: a band byte,
   flags, material, light, three vertices cx, cy, cz s24 and w s16, the blend or opacity value;
   `-vtxlean` leaves out calls that touch no band). The core does the rest of `triangle()`: the near
   clip (`cut`), `project` (recip30), `setup` (facing away, the guard band, the bounds, the Z plane,
   the blend or opacity plane, the haze), then 3a's raster. The band byte (the bands the call's
   pieces touch) stands in for the block cull: a call outside the band costs one byte read; `$3CFA`
   bit 3 ignores it, and the picture must be the same.
   - The specification: `r3v_tris` in `emu/r3d_back.h` (the model's code, its widths). `r3d_backcheck
     -v`: on five 40-frame flights (and a 1.5-cell walk, which clips) every call set up gives exactly
     the model's triangles (435,653 calls, 155,656 triangles on the all-features flight) and the
     records match. Planted faults in it: the haze, a cut point's w, the guard band (the last only
     with the band bytes ignored: a call past the guard band touches no band).
   - `r3d_vtxgen`: random scenes (on the screen, across the near plane, past the guard band, behind,
     slivers, both planes, strong haze) and their records by the specification, for the benches.
   - **Fixed-function first, then microcode.** The setup as plain RTL (a 40 x 28 multiplier, recip30
     with its table, the corners in registers) passed the bench but took the 3D core to 15,006 LE (97%)
     and missed timing by 0.7-1.0 ns from congestion, leaving nothing for the transform. So the front
     end is a small machine (John's choice, 2026-11-08): **`hx_3d_geo.v`**, an accumulator machine
     with a 128 x 48 register file (constants preloaded; the reader writes the frame's, the band's and
     the call's values), 512 x 36 microcode, one adder, the 40 x 28 multiplier (five clocks), recip30
     with its table computed (2^20 / m by division, 2 bits a clock: no M9K), three index registers.
     Three stages (microcode, operand, execute); a taken jump costs two clocks. The instruction set,
     the program (314 words: entry, the corner loop, project, cut, setup) and a simulator are
     `emu/r3d_geo.h`; `r3d_geocheck` runs the program on every call of the flights and the random
     scenes and requires exactly `r3v_tris`'s triangles (2.1 million calls, all exact) and writes
     `hx_3d_geo_uc.hex` and `hx_3d_geo_rf.hex`. The simulator checks the pipeline's rules, each bought
     for 96 MHz: no RF word read in the three instructions after its write (the write lands a clock
     after execute: written straight from execute it missed by 0.26 ns, no seed closing it), no index
     in the two after its SETX, only LD shifts (RF, adder and shifter in one clock missed by 5.9 ns).
     Two simulation traps found on the way: an `always @*` in iverilog doesn't run until an input
     changes, so the engine's fetch address and its result stayed X (they're continuous assignments).
   - ~300-420 engine clocks a call, and the 41 bytes a call-band read (~370 clocks) don't overlap it:
     at `+cart` the forest frames take 57-61 ms against 42-44 fixed-function, past the 50 ms frame.
     A test-harness cost (the real front end streams terrain vertices, shared), but reading the next
     call while the engine works is the obvious speed-up.
   - Fit with the engine: 13,865 LE (90%), 56/56 M9K, slack +0.149 ns at seed 3.
   - **The 3D core's mixer is cut down (John, 2026-11-08):** music and voice lines only (`hx_mix`
     `LITE`, set by `HX_CORE3D`): the voices and stream lanes stay bit-exact (mix_ref scenes 1-5 pass
     with `-DMIX_LITE`; the full mixer, unchanged, passes all ten); the control engine (handles, plays,
     envelopes, steering, the pitch override) and the effects engine (echo, reverb) are gone; `$3C6x`
     and `$3CEx` do nothing in the 3D core and a play reads back $FF (dropped, never voice 0, the
     music's). Sound effects on the overworld will be the SNES APU's (later). The fit: **11,320 LE
     (73%), 44/56 M9K, 26 multiplier elements, slack +0.102 ns at seed 3**: 2,545 LE and 12 M9K for
     the geometry engine.
   - **Where a frame's time goes** (`r3d_cost`, the core's engine program and raster rules on the
     model's dumps; the model tags each call's kind in the .vtx's byte 7): on the forest route the
     ground is 43.5%, pine crowns 23.7%, pine trunks 13.9% (for 84 visible pixels a frame), the low
     woods 5.6%, the fixed work 12%; the engine is ~80% of the frame, the raster ~8%; 36.8 ms average,
     54.6 ms worst, past the 50 ms frame. Projection is 36% (23,421 a frame, ~55 clocks each, half of
     it recip30). A cache of projected corners, a band's, simulated: 32 entries hit 61%, 64 entries
     65% (saves 23.5%: 28.2 ms average), 512 entries 69% (25%): a small cache takes nearly all of it.
   - **The cache of projected corners, built (2026-11-08).** The scene is R3V2 (`.vt2`): a vertex
     table (cx, cy, cz, 9 B each) and 20 B calls naming three vertex numbers, each with its own w
     (shared corners blend differently); `r3v_to_v2` (emu/r3d_back.h) makes it from an R3V1, corners
     at the same position one vertex, numbered in first use (`r3d_geocheck -v2`). The engine's RF is
     512 x 48 (3 M9K): words 128-511 are 64 entries of six words (cx, cy, cz, x, y, iz). The reader
     keeps 64 tags (a vertex number, valid, in front; one M9K), the number mod 64, emptied each band:
     per corner a hit, or the vertex's 9 bytes read into its entry and the tag taken; a corner whose
     entry an earlier corner of the call has goes to the call's own slot. It hands the engine each
     corner's w, hit, in-front and words (B). The program: `LDX` (an index from ACC) points at a
     corner's words; `project()` copies x, y, iz on a hit, computes and writes them back on a miss;
     `cut()` takes its ends' w in WA, WB. 332 words. Exact on every flight (2.1 million calls); the
     benches pass byte for byte (model frames, random scenes, `+cart`). Hits per band ~68% (0.2% of
     corners in a call's own slot); the forest route averages **32.2 ms (47.6 worst)** against 36.8
     (54.6) by `r3d_cost`; at `+cart` the bench's forest frames take 50.4 and 52.9 ms (57.5 and 60.7
     before), C6's scene 29.6 (35.4). Fit: **11,924 LE (77%), 46/56 M9K, +0.14 ns at seed 1** (seeds
     2 and 3 missed by ~0.1 ns). C6 loads `r3dvert.vt2` (75 KB against the .vtx's 113).
   - **Speed-ups (2026-11-08, John: "the first 5"), each measured by `r3d_cost` on the forest route
     (average, worst), from 32.2 / 47.6 ms with the cache:**
     1. recip30 from a table again (an M9K, `hx_3d_geo_rt.hex`; the leading one, a normalising
        shift, the table, the shift back: four clocks): 30.6 / 44.9.
     2. The program tuned by a profile (`r3d_cost` prints each label's clocks): the facing test
        first in `setup()` (45% of what reaches it is culled there, before the bounds); the
        projection in line in each corner (no CALL/RET, the hit flag and w read directly); the
        corners in front counted once at the entry (none: done; two: two pieces); the call's five
        outputs only for a triangle that's drawn: 26.0 / 38.1. Then MSU, a multiply-subtract (P =
        P - ACC x S, 48 bits, a stage after the product: a MUL and an MSU back to back make a
        difference of products with no store or second wait; D, the Z plane's and the blend
        plane's terms): 25.2 / 36.9. 394 words.
     3. The raster alongside the engine: the engine's outputs fill a second set of the triangle's
        registers; at RAST the raster, if idle, takes them and the engine goes on (the raster is
        its own state machine; a band's encode waits for it): 22.4 / 32.2.
     4. The encode buffered: a band's tiles encoded at a pixel a clock into a buffer (960 words of
        6 bytes), a drainer writing them into the slot while the next band's geometry runs (a band
        waits for the last band's drain only to encode): 19.1 / 28.9.
     5. The prefetcher: the band's next call (its band byte, then its 20 bytes) read while the
        engine works on this one; the reader takes it from a buffer. The bus port is shared by
        the reader, the drainer and the prefetcher, round-robin. (Its gain is the harness's bus
        reads, which `r3d_cost` doesn't count; the real front end will fetch terrain the same way.)
     Clumped pines next (John: after these).
   Test ROM **C6** (`hx422_c6.sfc` + `r3dvert.vtx`, C5's scene as camera-space triangles, 113 KB): ALL
   OK in the emulator (2026-11-08). C5 needs the 3a core (the core no longer reads R3T1).
   Next, 3c: the transform (world to camera space, the curve) in microcode, then the terrain and the
   block cull.
5. **Terrain streaming** and LOD.

6. **Built 2026-11-13: the front end's setup and tree walk** (`fpga/hx422_lean/hx_3d_setup.v`,
   `hx_3d_walk.v`; the walk's sphere is a program in the second engine's microcode at `G2_SPH`, 91
   words; `emu/r3d_front.h` is the specification). Setup: the frame's thresholds and slopes, a tile's
   level, a large tile's far test. Walk: the quadtree walk to the frame's map (4 bits a tile: state,
   pieces, body), each node's sphere on the second engine (131 clocks a sphere, 0 differ from the
   specification on 7,000-odd spheres), the far test from setup, the fills.
   Verified: the map matches the specification on 11 frames of four flights (4,624 to 4,896 tiles a
   frame), run back to back in one simulation; 63 to 124 far queries a frame with 33 to 101 large tiles
   drawn whole, so the far path is exercised. The setup bench passes on the same vectors (166 checks).
   Cost: 456 to 508 sphere calls and 85 to 94 thousand clocks a frame (about 0.9 to 1.0 ms at 96 MHz).
   Size (quartus_map, alone): setup 1,684 LE; walk 1,708 LE and 3 M9K (the map), of which the window
   (`hx_3d_window.v`) is 335 LE, trimmed from 465 by 13-bit cell and 10-bit tile arithmetic (the walk's own
   tile coordinates went to 10 bits too). Beside the 3D core's 12,142 LE (50 of 56 M9K) that leaves about
   1,580 LE: setup plus walk (3,392 LE) is about 130 LE over. The sphere's seven-word mux narrowed to 24 bits saved nothing: synthesis had already dropped the zero and sign bits, and the walk stays at 1,708 LE (1,522 combinational functions, 447 registers). The `+ 10` as an OR cut 20 LE from that logic alone, but not from the walk. Measured: the map index (two tile subtractions, the 7 x 7 multiply, the add) is 27 LE, its multiply one embedded 9 x 9 block, so not worth trimming. The node address function (`nadr`) is 197 LE and the walk builds it twice, once per call site (394 LE, 23% of the walk). Sharing one address unit is the next trim (estimate: about 150 LE after the input mux). The vertex cache, measured with the cost model on flight N, 4 frames (engine time a frame; the cache is 64 tags of the corner's vertex, `r3d_geo.h`'s `g_corners`): 64 entries 42.6 ms; 32 entries 43.4 ms (+2%); 16 entries 45.1 ms (+6%); no cache 64.1 ms (+50%, over the 50 ms frame). The walk's own clocks rose about 4k a frame (about 0.04 ms) with the address pipelined, so that is the cheap change; retiring the cache is not. **Built, the walk's timing (kept the cache at 64, as recommended):** the node address (two stages), the map index (two stages) and the fill flag are registered. Standalone, 96 MHz, virtual pins: worst setup slack +0.07 ns at slow 85 C, +0.76 at slow 0 C, +5.9 at fast; the walk is 1,525 LE and 3 M9K. Its clocks rose from 85.8 k to 90.0 k a frame (+4.3 k, 0.045 ms, about 0.1% of the 50 ms frame: the 5% is the walk's, not the frame's). Setup + walk + the core's 12,142 LE comes to 15,351 of 15,408 LE: too tight to trust, so the next step is a trial fit of the core with the walk and setup in it, not more trimming.
   **The large tile is 4 x 4 tiles** (the world's `tf / t` = 64 / 16 = 4): the specification's far test
   (`r3f_bigfar`) and the window's rounding both use it. The setup unit's far test covers sixteen tiles
   (its earlier 2 x 2 vectors were for the wrong size).
