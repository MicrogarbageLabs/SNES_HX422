# Areas, zones and rooms

**Draft, for review.** The PSRAM window, rooms' camera bounds, the area cache and `.hxa` with shared
asset packs and tight packing are built and run on the cart (core rev 0.51), and so are exit hooks.
Metatiles and global sprites are planned, not built:
[metatiles.md](metatiles.md) and [Global sprites](#global-sprites). Items marked **Open** still need a
decision.

## The three levels

| Level | What it is | What it owns | Cost to move within it |
|---|---|---|---|
| **Area** | One place in the game's world, up to 2 MB, loaded from one file. The world map, a city, a dungeon. | One or more asset packs, one or more zones, and what they all share: collision tables, routes, exit hooks, its own actions and dialogue. Sprites are global. | Leaving an area loads it from the card, or switches windows if it's cached. |
| **Zone** | One tilemap, drawn with one asset pack. A town's streets, its interiors. | Its tilemap and collision map, which become one metatile map in the plan, and which asset pack it uses. One or more rooms. | Moving to a zone on the same pack uploads no tiles. On another pack it uploads that pack's tiles in forced blank, about 2 frames, with no card access. |
| **Room** | A rectangle of a zone's tilemap that the camera stays inside. | Its bounds, exits, and who's in it. | Moving between rooms is a camera change, with nothing to load. |

```
area  city.hxa                      2 MB, one window
  pack  town                        a zone type: tiles, streaming tiles, palettes
  pack  indoors                     another
  zone  streets                     uses town
    room  market                    a rectangle of the tilemap
    room  docks
  zone  sewers                      uses town
  zone  interiors                   uses indoors
    room  inn, shop, house 1, house 2 ...   packed into one tilemap
```

### Asset packs

An asset pack is everything one type of zone draws with, packed together. An area has one or more, for
the different zone types in it, and any number of zones can use the same one.

| In a pack | Where it goes |
|---|---|
| Resident tiles | VRAM, when a zone on this pack is entered |
| Streaming tiles: animation frames | Stay in the area's window, and DMA a tile at a time as they play |
| BG palettes, palette timelines, liquids | CGRAM and the timelines |

- **A pack can be larger than 64 KB.** Only its resident tiles go to VRAM, and they're limited by tile
  space, about 40 KB: 294 tiles and the 24 animated ones. Streaming frames stay in PSRAM, so they're
  limited only by the area's 2 MB.
- **A pack is stored once,** however many zones use it.
- **A zone uses one pack.** The tool builds the pack first and each zone's tilemap against it, so tile
  numbers always match, and no VRAM layout has to be planned across packs.
- **Moving between zones on one pack** uploads no tiles, only the tilemap around the camera.

### Rooms and exits

- **Rooms pack into a zone.** Small interiors share one large tilemap and one tileset, each with camera
  bounds, so a house needs no file, no tiles and no VRAM of its own.
- **A map with no rooms** is a zone with one room as big as its tilemap. The town in the `maps` template
  is that.
- **A room smaller than the screen stays centred,** so the map shows around it. Packed rooms need that
  much blank between them, which `hx-map` reports, and it costs nothing at run time.
- **Bounds hold the camera, not characters.** Walls keep a character in a room.

`room` lines in `map.txt` or a zone's `zone.txt`, `hx_map_room`, `hx_map_bounds` and `HX_MAP_CAMERA` are
built. Each zone in a `.hxa` carries its room table, and each room's exits and contents will join it.

A room lists its **exits**: places on its map, such as a doorway, a stair or the edge of a path, that
something happens at when the player reaches them. Each exit links to an **exit hook**, a record in the
area's directory saying where it goes:

| Hook field | What it is |
|---|---|
| Target | An area, zone and room. Any of them can be "this one". |
| Arrival | Where the player appears, and facing which way. |
| Transition | How it looks: a cut, a fade, a slide. |

Exits and hooks are separate so several exits can share a hook, such as the two doors of one building,
and so a hook can change without touching the map: a door that leads somewhere else after the story
moves on.

A hook's target decides the work, and most need no load:

| Target | What happens | Cost |
|---|---|---|
| Another room, same zone | New camera bounds and contents | Nothing to load: `hx_map_goto` in a short blank, 6.8 ms measured, or a slide |
| Another zone, same pack | The same, plus the new tilemap | No tiles to upload |
| Another zone, another pack | The same, plus that pack's resident tiles | About 2 frames of VRAM upload, no card access |
| Another area, cached or pinned | A window switch, 0.76 ms measured | The same as a zone change, 11 ms measured |
| Another area, not cached | Evict one, load it from the card | The only case that loads |

**Decided: the game intercepts.** `hx_room_exit()` tells the game which hook fired and the game calls
`hx_hook_go()`, so a locked door or a cutscene can stop it or run first, at no cost to an exit that
doesn't care. Built and run on the cart in `snes/win6`.

**Decided: how an exit is marked.** Not a tile attribute: tiles dedupe, so identical doors are one
tile and a tile can't say which door it is. `snes/win6` builds a byte per cell, the exit map, from
`exit` rectangles in `zone.txt`, with the hooks in `area.txt`: [map-format.md](map-format.md#an-area).
A lookup reads one byte, and only when the player reaches another cell. Transitions are a cut or a
fade; a slide isn't built. The plan replaces it with the metatile's action ref, so an exit is
one kind of action: [metatiles.md](metatiles.md#actions).

`map.txt`'s `layout shared` line, formerly `layout zone`, is a VRAM layout and not this kind of zone.

## Memory

The cart has 16 MB of PSRAM in two chips. The chips interleave on address bit 1, so they're one block
of memory rather than two banks to choose between. The SNES map reaches only the lower 8 MB:

| SNES banks | PSRAM | Speed | Used for |
|---|---|---|---|
| `$C0-$FF` | `$000000-$3FFFFF` | FastROM | ROM, C globals, fast stack |
| `$40-$7D` | `$400000-$7DFFFF` | 2.68 MHz | The FMV header, then the global sprites (planned), then the bulk stack |
| `$E0-$FF`, through the window | `$800000-$FFFFFF` | FastROM | Areas |

Loads don't go through the SNES map, and the load command already carries a 24-bit PSRAM address.

### Windows

One write to a core register chooses which 2 MB the SNES sees in one 2 MB range of its map. Each window
is the same address range, so an area's internal addresses never change wherever it's cached.

| `$3CD0` | PSRAM at `$E0-$FF` |
|---|---|
| 1 | `$200000-$3FFFFF`, the range's own 2 MB, and the value after reset |
| 4 | `$800000-$9FFFFF` |
| 5 | `$A00000-$BFFFFF` |
| 6 | `$C00000-$DFFFFF` |
| 7 | `$E00000-$FFFFFF` |

Any other value selects 1. The register reads back, and the mirrors in `$00-$3F` and `$80-$BF` aren't
windowed.

**The range is `$E0-$FF`, decided 2026-11-01, with the ROM capped at `1M`.** The map runtime reads collision and deflection tables from the 65816
every frame, so areas belong in FastROM space. `$40-$5F` is the cheapest alternative to arrange but
runs at 2.68 MHz. This choice has three costs:

- Shadow text moved from `$FF:0000` to `$DF:F800`.
- The fast stack shrank from 3.4 MB to about 1.4 MB.
- `-RomSize 2M` no longer fits: it fills `$C0-$DF`, and cart RAM moves to `$E0`, inside the window. A
  game with windows stops at `1M`, which puts cart RAM at `$D0`. Bigger tables can load to the fast
  stack or a pinned window instead.

The other FastROM choices are worse:

| Range | Why not |
|---|---|
| `$C0-$DF` | Holds the ROM and vectors, and the mirrors in `$00-$3F` and `$80-$BF` read them. |
| `$D0-$EF` | Keeps `$FF` where it is, but needs a wider decode and splits the fast stack into `$C9-$CF` and `$F0-$FE`. `1M` then collides with it as well. |
| `$80-$BF` upper halves | 2 MB in total, but in 32 KB pieces, so no table or section could span a bank. They also mirror `$C0-$FF`. |

**Pinned and cached.** A game pins what it always wants, such as the world map, and the rest are an LRU
cache: entering an area that's cached is a window switch, and entering one that isn't evicts the
least recently used. A window switch can't happen while a vblank list still points into the old window.

**Loading isn't background.** The card's DMA takes the whole PSRAM bus, whichever window it's filling,
so a load still parks the SNES. Refilling a cached window during play means short releases, which cost
frames. Reloading at a door, behind a transition, costs nothing visible.

**What it costs.** Measured on the cart with the `maps` town, 631 KB:

| Move | Time |
|---|---|
| To a cached area: `hx_map_enter` | 11.1 ms, under a frame, plus filling the tilemaps |
| To an uncached area: the town, its characters and bodies off the card | 275 ms, about 17 frames |
| A full 2 MB off the card | 283 ms, 7.4 MB/s |
| `snes/win5`'s `city.hxa`, 573 KB, off the card | 86 ms |

The SNES is parked during a load. **Open:** what that does to music playing across an uncached area
change.

### What the core does

Rev 0.51 adds `hx_win.v`, a 3-bit register and a mux on the top address bits: 14,429 of 15,408 LE
(94%), +0.104 ns worst slack. `snes/win1` proved it on the cart, 2026-11-02:

- **The upper 8 MB works.** The five windows are separate memory in every bank, and a whole bank of
  each holds its pattern.
- **Loads and DMA reach it.** The card loads into all four hidden windows, and DMA reads a window as
  the 65816 does.
- **Nothing else moves.** ROM, cart RAM, `$41` and the bank under the window are untouched.
- **The firmware doesn't mind.** Its menu data lives up there too. After the test wrote into all four
  windows, the menu worked and a game started.

`snes/win2` proved the runtime the same day: the town played from a hidden window, with X switching
to a second copy in another window with no card access. Each copy kept its own changes, and bodies
still collided after every switch.

The calls are in [api.md](api.md). `MAP_BANK` and friends stay until the `.hxa` tool places things,
and the templates' `$EE` and `$F0` still work, because a game that never switches sees window 1.

### Global sprites

**Plan, agreed 2026-11-03.** Every sprite in the game is global: NPCs, enemies on the map, the party,
vehicles. They load once at game start into the bottom of the bulk area, `$41:0000` up, and stay
there, so a sprite has the same PSRAM address in every area and no area carries any.

- **Speed doesn't matter for them.** `$40-$7D` is SlowROM to the 65816, but DMA moves 2.68 MB/s from
  any bank, so streaming a frame to VRAM costs the same as from FastROM. Only the CPU's reads of frame
  records are slower, and those are small: hot ones can be copied to FastROM.
- **It's enough for the whole game, uncompressed.** The bulk area is 3.81 MB, `HX_PSRAM_BULK_BASE` to
  `HX_PSRAM_BULK_END`:

| Character | Frames | Size | Types in 3 MB |
|---|---|---|---|
| NPC, 16×24 | 24 | 4.6 KB | about 650 |
| NPC, 16×32 | 24 | 6 KB | about 500 |
| NPC, 32×32 | 24 | 12 KB | about 250 |
| Playable, 32×32, with cutscene poses | about 120 | 60 KB | 7 is 420 KB |

- **Loading takes about 0.4 s** for 3 MB at the measured 7.4 MB/s, once at boot.
- **The bulk stack starts above it,** so `HX_PSRAM_BULK_BASE` moves up by the set's size. Anything
  else kept in the bulk area, such as an SFX bank, shares what's left.

**Open:** the file: one set built from `gfx\chars` and `gfx\actors`, its directory, and how a game
names a sprite in it.

## The area file

Today's `.hxm` puts every section on a 64 KB bank. That's wasteful:

| File | Size | Holding data | Padding |
|---|---|---|---|
| `zone.hxm`, 64×48 cells | 732 KB | about 215 KB | about 70% |
| `town.hxm`, 128×96 cells | 631 KB | about 298 KB | about 52% |

At that rate a 2 MB area holds two or three zones. Sections only have to keep each DMA and each table
walk from crossing a bank, so `.hxa` packs them tightly and stores shared data once. `snes/win5`'s area
has the town, a 64×48 piece of it and the `zone` template's map in 573 KB, where the three as `.hxm`
files take about 1.7 MB.

`hx-area` builds it, and [map-format.md](map-format.md) has the format as built:

- **One load.** The whole file goes to a window in one DMA, with nothing unpacked or relocated.
- **Offsets from the start.** Every window has the same address, so a zone's header holds offsets from
  the area's bank, and zones on a pack hold the same ones.
- **A directory** at the start lists the zones and their music, then the files. Rooms are in each
  zone's header. Exit hooks follow the files, and each zone's record has its exit map's offset.

Today a `file` line carries characters, sprites and anything else. The sections below are the plan for
those, and only the tilemaps, collision maps and packs are placed this way so far:

| Section | One per | Notes |
|---|---|---|
| Directory | area | Packs, zones and their music, rooms, exits, exit hooks, section offsets. |
| Character frames | game | Not in this file: [Global sprites](#global-sprites). Streamed 16×24 frames, 192 bytes each. |
| Resident sprites | game | The same: sprite tiles with their `.frm` frame and mask records. |
| Sprite palettes | game | The same. |
| Deflection tables | area | Shared: a shape used in two zones is stored once. |
| Body distance tables | game | Not in this file. One `bodies.tab`, loaded once at game start below the window, so every area sees it: 128 KB on a bank boundary, the tables and the regions' working table. A second set could follow it if a game ever needs one. |
| Routes | area | NPC paths. |
| Asset packs | area | One or more: resident tiles, streaming tiles, BG palettes and their timelines. Over 64 KB is fine. |
| Tilemaps | zone | Each layer by rows and by columns. The plan replaces them with one metatile map. |
| Collision map | zone | The plan moves it into the metatile tables, as a ref to a deflection page. |
| Metatile tables | pack | Planned: [metatiles.md](metatiles.md). |
| Actions | area | Planned: the area's own; the global ones load once, like `bodies.tab`. |

**Sound stays out of the file.** Sound effects are WAV files loaded for the mixer, a separate part of
the engine. A zone only names its music: four long WAV tracks, played from the card:

| Track | Plays for |
|---|---|
| Map | The zone itself |
| Battle | A normal fight |
| Mid-boss | A mid-boss |
| Main boss | A main boss |

Most zones name the same generic theme, and some have their own for atmosphere. They're references, so
a theme used by every zone is one file on the card.

**Decided: neither stays.** With metatiles, the seam builder expands strips from the metatile map,
all three layers at once, so no layer is stored for DMA: [metatiles.md](metatiles.md#drawing-the-seam-builder).

## Build

A folder of art becomes one `.hxa`. This much is built, and `chars` and `actors` stay in `gfx`:

```
gfx/areas/city/
  area.txt                  packs, zones, files
  town/                     a pack: its art, palettes and animations
    map.txt ...
  indoors/
    map.txt ...
  streets/                  a zone: its layers, on a pack named in area.txt
    bg1.png bg2.png zone.txt
  interiors/
    bg1.png bg2.png zone.txt
```

## What this changes in the API

A sketch, to be settled with the API review:

```c
hx_area_load("city.hxa");           /* built. Cached: a window switch. Otherwise a load */
hx_area_pin("world.hxa");           /* built: never evicted */
hx_zone_enter(ZONE_INTERIORS);      /* built: forced blank, VRAM, palettes, tilemap */
hx_room_enter(ROOM_INN);            /* camera bounds, and what's in the room */
hook = HX_ROOM_EXIT(x, y);          /* built: an exit's hook on reaching it, or 0 */
hx_hook_go(hook);                   /* built: does whatever that target needs */
hx_map_bounds(left, top, right, bottom);    /* built: a room is this underneath */
```

The game stops choosing banks: `MAP_BANK`, `HERO_BANK` and `BODY_BANK` go away, because an area's layout
is decided by the tool.
