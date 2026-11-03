# Maps: the art, and the .hxm file

An area of an overhead game is one folder of PNGs, and `hx-map` turns it into one `.hxm` file. Both
layers share a set of 16×16 tiles. Duplicates, flipped copies and palette swaps are culled, so a map
can be drawn freely and only its different tiles cost VRAM.

`hx-build` makes `<area>.hxm` next to the ROM from each folder in `gfx\maps`. To run it by hand:
`hx-map gfx\maps\town`.

## The folder

| File | What it is |
|---|---|
| `bg1.png` | The layer drawn over the characters: treetops, roofs. Colour 0 of any palette shows what's behind. |
| `bg2.png` | The layer drawn under them: the ground. |
| `map.txt` | Optional: animation and attributes. |
| Other PNGs | Whatever `map.txt` names. |

Either layer can be left out, and if both are there they must be the same size.

- **The PNGs are indexed,** and every PNG of an area shares one palette: up to 8 palettes of 16, so
  colours 0–127.
- **Each 16×16 block uses one palette.** Colours 0, 16, 32 and so on are see-through in every palette.
- **A map is 32 to 512 cells each way,** so its size in pixels is a multiple of 16.
- **An area has 231 different tiles and 24 animated ones.** Tile 0 is the empty tile.
- **`layout shared` in `map.txt`** is for towns and dungeons: 294 different tiles, sorted by the tool
  into 64 for BG1 alone, 63 for BG2 alone and 167 for both, with the 24 animated tiles usable by
  both. It also gives a third layer.

## A zone's third layer

`bg3.png` is a layer of 16x16 tiles in 4 colours, for water. It's on the sub-screen, so it tints
`bg2.png` and leaves `bg1.png` alone, and only sprites on palettes 4-7 are tinted: that's how a
character wades. It uses colours 0-11 as 3 palettes of 4, which are in the same CGRAM as palette 0, so
leave that palette free in `bg1.png` and `bg2.png`. Colours 0, 4 and 8 are see-through, and colours
12-15 are the dialogue box's. It scrolls with `bg2.png`, and it costs one row of BG2's own tiles, 8
tiles, for each 16 of its own.

Each palette is a liquid: water, lava, acid, whatever the zone wants, each with 3 colours of its own
and its own `cycle` and `sparkle`. Tiles are shared across palettes, so a second liquid costs no tiles
if it has the same shapes.

To wade, mark the tiles under the water with `attr`, and have the game read `hx_map_attr` at a
character's feet. The `zone` template uses bit 2 for shallow, tinting 8 lines of him, and bit 4 for
deep, tinting 16.

## map.txt

```
# comments run to the end of the line
anim water.png fps=6                        # 16x16 frames, left to right, then down
anim torch.png holds=8,12,6,10              # how many vblanks each frame shows
anim falls.png size=32x16 fps=10            # frames of several tiles, which change together
attr 1 solid.png                            # these tiles get bit 1 of their attribute
attr 2 water_edge.png
shape solid.png                             # these tiles collide on their opaque pixels
shape shore.png mask=shore_mask.png         # or on the opaque pixels of a sheet the same size
room 40 12 16 14                            # x, y, width, height in cells: hx_map_room(0), and so on
```

**Rooms.** A room is a rectangle of the map that the camera stays inside, so small interiors can share
one big tilemap and tileset. They're numbered in the order they're listed, and can overlap. A room
narrower than 16 cells or shorter than 14 stays centred on screen, so the map shows around it: `hx-map`
says how many cells, and that much around it should be blank. Two small rooms side by side can share
a gap as wide as what either needs.

**Animation.** Put a block on the map that matches an animation's first frame, flipped or not, and
that cell animates. Each animation has its own timeline, with its own frame count and rate, and costs
only its own frames, whatever the others do. A flipped cell plays flipped. An animation can't change
palette between frames.

Animations take turns, four a cycle, and the tool spreads them by cost so no vblank has much more than
another. So a hold is a multiple of 4 vblanks: the tool rounds to the nearest and says so, and a change
comes at 15 fps at most. Frames of several tiles change together, and tiles side by side go in one DMA.
A lone tile takes two, because its top and bottom halves are apart in VRAM.

With `hx_pal_bytes` at 512, `hx_palette[]` is all of CGRAM, sent every frame, for the game to change as
it likes. `hx_vblank_extend(4, 15)` blanks 4 lines at the top and bottom of the picture for about 1,300
bytes more vblank, if a scene needs them. Turn it on after loading.

**Palette animation.** It moves no tile data, so it's cheap, and it suits water.

```
cycle 1 2 hold=30                           # colours 1 and 2 swap, a step each 30 vblanks
sparkle 3 A8C8F0 every=70 hold=3 fade=6     # colour 3 glints: up over 6 vblanks, 3 held, down over 6
```

For more than turning the same colours round, give a liquid a run of palette frames, which loops:

```
frame 5 hold=30 fade=45 C84010 F07818 C84010    # from colour 5, these three
frame 5 hold=20 fade=60 782010 C84010 782010    # fades over 60 vblanks, holds for 20
```

Each frame has its own `hold`, and `fade` is how long it takes to come in from the one before, so a
liquid can breathe slowly, or run a long stream of colour. `sparkle` works on top of it.

In a zone, the three liquids' colours live in `hx_liquid[]`, a table that goes to CGRAM every frame,
24 bytes. These lines write to it by themselves. A game can take a liquid over with
`hx_map_liquid_hold(palette, 1)` and write its colours each frame, for a fade that depends on the
story, and hand it back with `hx_map_liquid_hold(palette, 0)`.

A colour that's used on only a few scattered pixels, and matches the water the rest of the time, makes
those pixels twinkle. Each BG3 palette has its own timeline, so one liquid's rhythm doesn't multiply
with another's. Like tiles, the states are baked, so only a change costs a DMA: 2 bytes a colour.

**Attributes.** Each tile has attribute bits, for the game to use as it likes: walkable, water,
damage. A cell's attribute is its two layers' tiles' bits together, and `hx_map_attr` reads it. A sheet holds examples of the tiles that have those bits, and a flipped or recoloured copy
counts as the same tile. A sheet's blocks that aren't on the map are ignored, and the tool says how
many there were.

**Shapes.** A tile with a shape stops `hx_map_move`, down to the pixel, and tiles share shapes. The
tile's pixels are the mask by default, or a mask sheet's when collision isn't the art: a tree where
only the trunk is solid. Flipped cells flip their shape, so one corner tile makes all four.

A curve steers what walks into it. The tool bakes it all, so the game only looks things up: each cell
with something solid gets a type, from its solid pixels and those of the 8 cells around it, and
each type has a table saying, for each pixel, what to add to the other axis when a move is blocked
there. So inner and outer curves slide a character around, a flat wall stops it, and a character that
clips a corner by up to 3 pixels eases around it. The slide is 2 pixels a frame at a 45-degree
surface, whatever the character's speed.

A change to the map doesn't rebake anything: `hx_map_set` gives a cell another metatile, with that
metatile's collision. The neighbours keep theirs, so a wall taken away leaves the edge its footprint
grew into them.

**The footprint.** The tool grows everything solid by an oval around a body's feet, 12x8 unless
`footprint <width> <height>` in `map.txt` says otherwise, up to 16 each way. A body is then one point,
so collision is one lookup, nothing is too thin to hit, and every corner comes out rounded. All the
bodies on a map share the footprint. Its height is how far the feet stop below an obstacle, so a
taller one keeps a character standing further in front of things, and changes nothing from behind.

`footprint 12 12 4` lifts the oval 4 pixels above the feet, so walking down, the feet come 4 pixels
closer to an obstacle's top, and walking up they stop 4 further from its bottom. Under a canopy he
stands closer to the trunk. Height and offset can add up to 16. The feet then overlap the top of
what's on `bg2` when he's north of it, so keep the offset small.

A tile's sheet also sets what's in front. `bg1` always draws over the characters and `bg2` under. For
a trunk, keep it one tile tall on `bg2` and mask all of that tile's trunk: from the north his feet
stop before his body reaches it. For something tall to walk behind, use an actor standing at its base
and let the actor engine's depth sort do it.

**Bodies against bodies.** Give a body a radius with `hx_map_radius` and `hx_map_move` treats the others
as circles, in the same frame, with the same slide as the map. A character's footprint of 12x12 is a
radius of 6. `bodies.tab` has the distances and deflections, ready made, so there's no square root at
run time. A body stops for what it moves into, so a standing one stays put, and two that overlap
can always move apart. Bodies far apart cost nothing: the map is cut into 64-pixel regions, and a move
reads one word to see who's near. Two radii can add up to 63.

**Routes.** An NPC follows a table of steps with `hx_map_route` and `hx_map_route_step`. It doesn't
slide: if something's in the way it waits and keeps its place, then carries on when the way is clear,
while the player can still slide around it. Two NPCs meeting head on both wait, so keep routes apart.

## The dialogue box

In a zone, `hx_box_init` sets up a box: 9 rows of BG3, the full width of the screen, border and all,
with 4 lines of text that type in and scroll, in a font of any size, and a 48x48 face beside them if
the entry has one. [dialogue.md](dialogue.md) has its fonts, faces, scripts and calls. BG3 can't be
water and text on one line, so nothing shows beside it. `hx_box_show(y, lines)` puts it on any line,
and changing `lines` opens it like a blind, so sliding is just calling it each frame. It takes HDMA
channels 2-6 while it shows. Tile 15 of the BG3 tiles is its border, so a map's own tiles skip it, and
its text takes BG2's own tile rows 6 and 7: a zone has 47 tiles of BG2's own, less 8 for each row of
16 that BG3's water uses, and the water 78 different tiles at most.

## An area

A folder in `gfx\areas` becomes one `.hxa`, loaded whole into a PSRAM window. Its `area.txt` lists:

```
# a pack: a zone type's folder, with its map.txt and sheets, as in gfx\maps
pack town
# a zone on that pack, with its music: map, battle, mid-boss, main boss
zone streets pack=town music=theme.wav,battle.wav,midboss.wav,boss.wav
zone sewers pack=town music=theme.wav
# a zone with no pack= is a whole folder like one in gfx\maps, with a pack of its own
zone hideout music=inn.wav
# any other file made or copied to the card: hx_area_file(0) is the first
file hero.chr
# exit hooks, numbered from 1 in this order: where an exit goes
hook inn zone=hideout at=12,8 face=up fade        # another zone, arriving at cell 12,8
hook market room=2 at=30,14                       # another room of the zone it's used in
hook world area=world.hxa zone=0 at=40,22 fade    # another area, its zone by number
```

A zone on a pack has a folder of its own with `bg1.png`, `bg2.png` and optionally `bg3.png`. Its rooms
go in a `zone.txt` there, as `room` lines. Everything else comes from the pack and is stored once:
tiles, metatiles, palette, animations, palette timelines, collision tables and frames. So zones on
a pack must use only the tiles the pack's folder lists, and can be any size.

**Exits.** A zone's `zone.txt` marks its exits, in cells, on any zone, with or without a pack:

```
exit 30 12 2 1 inn          # x, y, width, height, and the hook it fires
exit 0 40 1 8 world         # several exits can fire one hook
```

A hook is `hook <name>`, then any of `area=<file.hxa>`, `zone=<name>`, `room=<n>`, then `at=<x>,<y>`,
the cell it arrives on, `face=down|up|right|left` (down if left off), and `fade` for a fade rather
than a cut. Whatever it leaves off stays as it is: no `zone=` is the zone the exit is in, and no
`room=` keeps the room. A hook to another area must give `zone=` as a number, since the tool can't
see that file. An area has 255 hooks at most. An exit's cells become metatiles of their own, with the
hook as their action. The game gets a hook's number from `hx_room_exit` and decides whether to run
it, so a locked door is an `if`.

Any track can be left off. A zone names its music: the audio stays in its own files, so a theme every
zone uses is one file on the card. An area is 2 MB at most, and the build says if it isn't.
`bodies.tab` isn't part of an area: load it once below the window.

| Offset | Size | What it is |
|---|---|---|
| 0 | 4 | `HXA1` |
| 4 | 4 | file size |
| 8 | 2 | zones |
| 10 | 2 | files |
| 12 | 2 | hooks |
| 16 | 16 each | the zones: its header's offset in the file (2), then each track's name as an offset in the file, or 0 (8), 6 unused |
| after | 8 each | the files: offset (4), length (4) |
| after | 12 each | the hooks: below |

Then the names, with each one once. A file of 64 KB or less doesn't cross a bank.

**A hook** is the other area's name as an offset in the file, or 0 for this area (2), the zone's number,
or `$FFFF` for the one the exit is in (2), the room, or `$FFFF` to keep it (2), where it arrives in
pixels, at the centre of the cell: x (2) and y (2), the facing: 0 down, 1 up, 2 right, 3 left (1), and
1 for a fade (1).

Each zone has a header as in [The file](#the-file), with these differences:

- **Offsets are from the start of the `.hxa`,** not the header, so zones on a pack hold the same offsets
  for what they share. A header's own size at 48 is where its rooms end.
- **A metatile map doesn't start on a bank.** One of 64 KB or less doesn't cross one, and the gaps
  other sections leave hold it.
- **What still starts on a bank:** each pack's metatile records, which the strips read by the low
  word, and the deflection tables, whose addresses are built by joining bits.
- **What must stay in the file's first 64 KB:** headers and palettes, which are read by low word.

## The file

Little-endian. **Load it at a 64 KB boundary:** frames are placed so that no frame crosses a
bank at that address, because a DMA can't.

| Offset | Size | What it is |
|---|---|---|
| 0 | 4 | `HXM2` |
| 4 | 2 | width, in cells |
| 6 | 2 | height |
| 8 | 2 | layers: bit 0 `bg1`, bit 1 `bg2`, bit 2 `bg3` |
| 10 | 2 | tiles used, counting tile 0 |
| 12 | 2 | animations that move |
| 14 | 2 | their timeline entries |
| 16 | 4 | offset of the palette: 256 bytes, BGR555, for CGRAM from colour 0 |
| 20 | 4 | offset of the metatile records, on a bank: 8 bytes each |
| 24 | 4 | offset of the tiles, for VRAM at the tileset's start |
| 28 | 4 | length of the tiles |
| 32 | 4 | offset of the first frames, as a block for VRAM |
| 36 | 2 | bytes in that block: 1,024 for each row of 8 animated tiles |
| 38 | 2 | animated tiles |
| 40 | 4 | offset of the metatile map |
| 44 | 4 | offset of the attributes and actions: 4 bytes a metatile |
| 48 | 4 | file size |
| 52 | 4 | offset of the timeline |
| 56 | 2 | metatiles, counting metatile 0 |
| 64 | 2 | bytes from one row of the map to the next: width * 2 |
| 68 | 4 | offset of the horizontal deflection table |
| 72 | 4 | offset of the vertical deflection table |
| 88 | 2 | 1 for `layout shared` |
| 90 | 2 | VRAM word of the animated block |
| 92 | 2 | palette timelines, up to 3 |
| 94 | 30 | each, 10 bytes: offset (4), entries (2), first colour (2), bytes in a state (2) |
| 124 | 8 | animations on each of the four turns |
| 132 | 2 | rooms, listed in the file's last 8 bytes each: left, top, right, bottom, in pixels |

**The metatile map** is one 16-bit value a cell, `width` to a row, a row after another. A value is a
metatile's number times 8: the offset of its record. Scrolling builds each new row and column from
it, all three layers at once, so no layer is stored as the PPU sees it.

**A metatile** is everything about a cell, and the tool makes one for each different set of what it
draws, its collision type, its attribute and its action. Metatile 0 is the empty cell. A pack's
zones share its metatiles, up to 8,192. Its record is 8 bytes:

| Offset | Size | What it is |
|---|---|---|
| 0 | 2 | what `bg1` draws: a cell, as below |
| 2 | 2 | what `bg2` draws |
| 4 | 2 | what `bg3` draws |
| 6 | 2 | its collision type: 0 for nothing solid |

Then at the offset at 44, 4 bytes for metatile `n` at `n * 4`, half its record's offset: the attribute
(2) and the action (2). In an area the action is an exit's hook, or 0.

A cell's collision type comes from its own solid pixels and its neighbours', grown by the footprint,
so the same art in different surroundings is different metatiles. That's most of a map's count.

**The deflection tables** each start on a bank, and page `n` is cell type `n`, so a pixel is at
`n << 8 | y << 4 | x`, running on across banks. A byte is 0 if the pixel is free, $80 if it's solid with nothing to add, or
a signed amount to add to the other axis in 13.3 fixed point: the horizontal table for a blocked
vertical move, the vertical table for a blocked horizontal one.

**Cells** are the PPU's own tilemap entries: bits 0–9 the character, 10–12 the palette, 13 priority
(1 on `bg1`, 0 on `bg2`), 14 horizontal flip, 15 vertical flip. A cell of 0 is empty.

**Tile `t`** is at character `(t & 7) * 2 + (t >> 3) * 32`, because a 16×16 tile on the PPU is
characters `n`, `n+1`, `n+16` and `n+17`. So 8 tiles fill a 1,024-byte row of the tile data, with
their top halves in its first 512 bytes.

**Animated tiles** are tiles 232–255, loaded as one block at the start of tile 232.

**Animations** are 48 records of 16 bytes at the offset at 52, 12 for each turn, with their spans and
timelines all in that bank: cost in vblank (2), DMAs (2), timeline start and end (2 each), spans (2), the
large DMAs × 24 (2), the first frame's hold (2), and the timeline's second entry (2). Those addresses are
the low 16 bits of the file offset.

**A span** is one DMA of a frame: VRAM word (2), offset into the frame (2), bytes (2).

**A timeline** loops. Each entry is 6 bytes: a frame's file offset (4), then how many of the animation's
turns it shows, each 4 vblanks (2). Only a change costs a DMA, and frames that recur are stored once. No frame crosses a bank.
