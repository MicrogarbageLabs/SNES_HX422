# Areas, zones and rooms

**Draft, for review.** None of this is built yet. It defines the terms, the memory plan and the file
format the map work should move to. Items marked **Open** still need a decision.

## The three levels

| Level | What it is | What it owns | Cost to move within it |
|---|---|---|---|
| **Area** | One place in the game's world, up to 2 MB, loaded from one file. The world map, a city, a dungeon. | One or more asset packs, one or more zones, and what they all share: characters, sprites, collision tables, routes. | Leaving an area loads it from the card, or switches windows if it's cached. |
| **Zone** | One tilemap, drawn with one asset pack. A town's streets, its interiors. | Its tilemap and collision map, and which asset pack it uses. One or more rooms. | Moving to a zone on the same pack uploads no tiles. On another pack it uploads that pack's tiles in forced blank, about 2 frames, with no card access. |
| **Room** | A rectangle of a zone's tilemap that the camera stays inside. | Its bounds, doors, and who's in it. | Moving between rooms is a camera change, with nothing to load. |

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

### Rooms and doors

- **Rooms pack into a zone.** Small interiors share one large tilemap and one tileset, each with camera
  bounds, so a house needs no file, no tiles and no VRAM of its own.
- **A map with no rooms** is a zone with one room as big as its tilemap. The town in the `maps` template
  is that.
- **Doors are data.** A door names a target room and the place to arrive. If the target is in another
  zone or area, the runtime does the load that needs.

The existing `layout zone` line in `map.txt` means a VRAM layout, not this kind of zone. **Open:** it
should be renamed so one word doesn't mean two things. `layout shared` is the proposal.

## Memory

The cart has 16 MB of PSRAM in two chips. The chips interleave on address bit 1, so they're one block
of memory rather than two banks to choose between. The SNES map reaches only the lower 8 MB:

| SNES banks | PSRAM | Speed | Used for |
|---|---|---|---|
| `$C0-$FF` | `$000000-$3FFFFF` | FastROM | ROM, C globals, fast stack |
| `$40-$7D` | `$400000-$7DFFFF` | 2.68 MHz | Bulk stack, the FMV header |
| none | `$800000-$FFFFFF` | | Unreachable by the SNES today |

Loads don't go through the SNES map, and the load command already carries a 24-bit PSRAM address.

### Windows

One write to a core register chooses which 2 MB the SNES sees in one 2 MB range of its map. Each window
is the same address range, so an area's internal addresses never change wherever it's cached.

| Window | PSRAM |
|---|---|
| 0 | the range's own 2 MB |
| 1 | `$800000-$9FFFFF` |
| 2 | `$A00000-$BFFFFF` |
| 3 | `$C00000-$DFFFFF` |
| 4 | `$E00000-$FFFFFF` |

**The range is `$E0-$FF`, decided 2026-11-01, with the ROM capped at `1M`.** The map runtime reads collision and deflection tables from the 65816
every frame, so areas belong in FastROM space. `$40-$5F` is the cheapest alternative to arrange but
runs at 2.68 MHz. This choice has two costs:

- Bank `$FF:0000`'s shadow text has to move, for example to `$DF`.
- The fast stack shrinks from 3.4 MB to about 1.4 MB.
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

### What the core needs

A 3-bit register and a mux on the top address bits, likely tens of LEs of the 1,066 free. The risks
are not the size:

- **Timing.** The core is at 93% and this adds logic on the PSRAM address path.
- **The upper 8 MB is unproven.** Nothing has used it on this core, so the first test is a pattern
  written through a load and read back through each window.
- **The firmware's own use of that memory** has to be checked.

## The area file

Today's `.hxm` puts every section on a 64 KB bank. That's wasteful:

| File | Size | Holding data | Padding |
|---|---|---|---|
| `zone.hxm`, 64×48 cells | 732 KB | about 215 KB | about 70% |
| `town.hxm`, 128×96 cells | 631 KB | about 298 KB | about 52% |

At that rate a 2 MB area holds two or three zones. Sections only have to keep each DMA and each table
walk from crossing a bank, so they can pack tightly, and shared data can be stored once.

One file, `.hxa`, replaces `.hxm`, `.chr`, `.frm`, `.pic`, `.pal` and `bodies.tab` for everything in an
area:

- **One load.** The whole file goes to a window in one DMA, with nothing unpacked or relocated.
- **Baked addresses.** Every window has the same address, so the tool can write real addresses into the
  file, and the runtime never adds a base.
- **A directory** at the start lists zones, rooms and doors, then sections by type.

| Section | One per | Notes |
|---|---|---|
| Directory | area | Zones, rooms, doors, section offsets. |
| Character frames | area | Streamed 16×24 frames, 192 bytes each. |
| Resident sprites | area | Sprite tiles with their `.frm` frame and mask records. |
| Sprite palettes | area | |
| Deflection tables | area | Shared: a shape used in two zones is stored once. |
| Body distance tables | game | The same for every area, so it doesn't belong in each file. **Open:** a game-wide file, or a pinned window. |
| Routes | area | NPC paths. |
| Asset packs | area | One or more: resident tiles, streaming tiles, BG palettes and their timelines. Over 64 KB is fine. |
| Tilemaps | zone | Each layer by rows and by columns. |
| Collision map | zone | |

**Open:** whether sound belongs in the file. Resident sound effects are per-area in practice, but they
live on the second bus through a different load.

**Open:** whether by-rows and by-columns both stay. Storing each layer twice lets scrolling DMA straight
from the file. Rooms packed into a tilemap make the columns less of a saving.

## Build

A folder of art becomes one `.hxa`. **Open:** the exact layout. The proposal:

```
gfx/areas/city/
  area.txt                  packs, zones, rooms, doors
  chars/*.png
  actors/*.png
  town/                     a pack: its art, palettes and animations
    tiles.png map.txt
  indoors/
    tiles.png map.txt
  streets/                  a zone: its layers, naming its pack
    bg1.png bg2.png zone.txt
  interiors/
    bg1.png bg2.png zone.txt
```

## What this changes in the API

A sketch, to be settled with the API review:

```c
hx_area_load("city.hxa");           /* cached: a window switch. Otherwise a load */
hx_area_pin("world.hxa");           /* never evicted */
hx_zone_enter(ZONE_INTERIORS);      /* forced blank: VRAM, palettes, tilemap */
hx_room_enter(ROOM_INN);            /* camera bounds, and what's in the room */
hx_map_bounds(left, top, right, bottom);    /* a room is this underneath */
```

The game stops choosing banks: `MAP_BANK`, `HERO_BANK` and `BODY_BANK` go away, because an area's layout
is decided by the tool.
