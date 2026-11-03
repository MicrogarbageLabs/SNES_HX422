# Metatiles

**Agreed 2026-11-03. The map, records, strips, collision and `hx_map_set` are built and passed on
the cart; the dialogue box they'll call is rebuilt ([dialogue.md](dialogue.md)) and passed on the
cart; actions beyond exits, the global table, interact and cell states aren't yet.** It
replaces a zone's tilemaps, its collision map, the tile records' attribute and the exit map with one
metatile map and a set of tables. The format as built is in [map-format.md](map-format.md), and
areas, zones and rooms are in [areas.md](areas.md). Items marked **Open** still need a decision.

**As built, the records are two tables, not six.** The hot fields, what each layer draws and the
collision type, are one 8-byte record, on a bank so a strip reads them by X with the data bank set:
a map cell holds the metatile times 8, its record's offset. The attribute and the action, read on a
cell change or a button, are 4 bytes a metatile elsewhere. A pack holds up to 8,192. For now an
action is an exit's hook number.

## The idea

A zone has **one map, 2 bytes a cell,** and each cell is a metatile number. A metatile is the whole
cell, every layer of it, always 16×16 whatever the PPU uses to draw it. Everything about a cell is read
through that number:

| Table | Bytes | What it is |
|---|---|---|
| BG1 entry | 2 | The PPU tilemap entry: character, palette, priority, flips |
| BG2 entry | 2 | The same |
| BG3 entry | 2 | The same, or 0 |
| Collision ref | 2 | A deflection page, or 0 for nothing solid |
| Attribute | 2 | Bits for the game: water, damage, shallow, deep |
| Action ref | 2 | What the cell does, or 0 |

Each table is its own array, read as `table[metatile * 2]`, so a lookup is one indexed load and new
tables can be added without touching the others. That's 12 bytes a metatile.

- **Metatile 0** is the empty cell: nothing drawn, nothing solid, no action.
- **The number is 16 bits,** so a table of 2-byte entries holds 32,768 metatiles in one bank. The tool
  reports the count, and warns well before that.
- **A pack owns its metatile tables,** like its tiles and deflection pages, and every zone on the pack
  indexes them. A metatile used in only one zone still sits in the pack's tables. A zone with its own
  pack has its own.

## How the tool makes them

`hx-area` still reads the same PNGs. For each cell it gathers the layers' entries, the collision
page, the attribute and the action, and each different set becomes one metatile. Copies are free,
because two metatiles that draw the same thing point at the same VRAM tile: only the tables grow.

**Collision.** A cell's collision ref points into the pack's shared deflection pages. The tool grows
every solid shape by the footprint, so a body can be one point, and that growth reaches into the
neighbouring cells. So a cell's page depends on its neighbours, and the same art in two different
surroundings becomes two metatiles. That split is most of the count, measured on the test maps:

| Map | Size | Different tile stacks | Metatiles with collision | Collision pages |
|---|---|---|---|---|
| `streets` (the `maps` town) | 128×96 | 39 | 266 | 160 |
| `north` | 64×48 | 21 | 182 | 112 |
| `harbor` (the `zone` map) | 64×48 | 34 | 95 | 43 |

**Special cases** are a few dozen a map at most: doors that lead to different places, a chest, a sign
with its own text. Each is a metatile with the same art as the plain one and its own action.

**Hidden passages and invisible walls.** Collision comes from the masks, not the art, so a cell marked
passable keeps its wall graphics and gets collision ref 0, and its neighbours are baked as if that
wall weren't there, so a character slides in cleanly. An empty-looking cell marked solid is an
invisible wall.

## Actions

An **action ref** is 16 bits:

| Bits | What they are |
|---|---|
| 15 | 0: the area's own table, in the `.hxa`. 1: the global table. |
| 0–14 | The action's number in that table; 0 is no action |

The **global table** is loaded once at game start and kept, like `bodies.tab`, for what repeats
everywhere: check a chest, read a sign, a save point. The **area's table** is for what belongs to that
place: its exits, its own dialogue, its scripts. Each action record has:

| Field | What it is |
|---|---|
| Trigger | Step on, interact (A while facing the cell), or both |
| Kind | None, exit, dialogue, script, chest, or a kind of the game's own |
| Arguments | For an exit, the hook's target, arrival, facing and transition. For dialogue, a string's offset in the area. For a script, its number. |

- **The engine runs exits itself,** through `hx_hook_go` as built for win6. Every other kind goes back
  to the game with its arguments and the cell, so a dialogue box or a script stays game code.
- **Step-on actions are checked on a cell change,** with the same inline test `HX_ROOM_EXIT` uses
  today, so standing still or moving within a cell costs nothing.
- **Interact is one lookup** at the faced cell when A is pressed.
- **A global action gets the zone and cell,** so "check chest" can find that chest's opened flag.
- **A game can still intercept:** it gets the action before anything runs, and can skip or replace
  it, for a locked door or a cutscene first.
- **Overhead maps** only use exits: to the world map, or to another area, zone or room.

`exit` lines in `zone.txt` and `hook` lines in `area.txt` stay as written for win6. They'll give their
cells an action instead of writing the exit map. Other kinds will get lines of their own.

**Open:** the syntax for dialogue, script and chest actions, and how a global action's record names
its game-side handler.

## Drawing: the seam builder

The display layers are no longer stored. The seam builder expands a strip as it goes, all three layers
interlaced: for each cell, one read of the metatile number feeds three table reads and three writes,
one into each layer's strip, and the strips go to VRAM by DMA as now.

| Work | Estimate |
|---|---|
| A cell | about 40 cycles, unrolled |
| Scrolling diagonally, a row and a column on both layers | about 2,500 cycles a frame |
| A full screen, at a room change or zone entry | a few ms on top of today's 6.8 ms and 11 ms |

That settles whether by-rows and by-columns both stay: neither does. Animated tiles are unchanged,
because they animate by changing VRAM, not the map.

## Changing a cell

`hx_map_set(x, y, metatile)` writes the map, and if the cell is on screen, its three entries to VRAM at
the next vblank. Collision, the attribute and the action change with it, because they're in the
tables. It replaces `hx_map_shape` and the tile-change call.

**Decided: other states are prebaked metatiles, swapped by writes.** `zone.txt` lists a cell's other
states, such as a wall that opens, and the tool bakes each state's metatiles, so a change is only
writes, with nothing worked out at run time:

- **An art-only change,** such as a chest opening, is one write.
- **A change to collision** is one write for the cell and one for each neighbour its grown shape
  reaches, 9 at most. The footprint's growth past a cell's edge lives in the neighbours' pages, so
  swapping only the cell would leave an invisible lip around an opened wall. The tool stores each
  state as that list of cells and metatiles, and the game copies it.

## Space

**The town, today against metatiles:**

| | Today | Metatiles |
|---|---|---|
| BG1 and BG2, each stored by rows and by columns | 112 KB | — |
| BG3, the same | 56 KB | — |
| Collision map, 1,024 bytes a row | 96 KB | — |
| Metatile map, 2 bytes a cell | — | 24 KB |
| Metatile tables, 266 × 12 bytes | — | 3 KB |
| **Total** | **264 KB** | **27 KB** |

The deflection pages, about 80 KB for the town's 160, are the same either way. A busy map with 2,000
metatiles has 24 KB of tables.

**Hypothetical areas,** with every sprite global (see [Global sprites](areas.md#global-sprites)), so
none of it is in an area. These assume a pack's tiles are 294 × 128 bytes plus about 4 KB of BG3 tiles,
16–64 KB of animation frames, 24 KB of metatile tables, and 300–600 collision pages at 512 bytes each,
150–300 KB. The pages are the biggest unknown, measured only on test maps so far.

| Area | What's in it | Size | Of 2 MB |
|---|---|---|---|
| A town | Packs `town` (295 KB) and `interiors` (220 KB); streets 128×96 (24 KB), sewers 96×96 (18 KB), interiors 128×128 with every house a room (32 KB); dialogue 40 KB, scripts and actions 16 KB | 645 KB | 31% |
| A dungeon | Pack `dungeon` with more animation (410 KB); 6 floors at 96×96 and a boss room (114 KB); text and actions 15 KB | 539 KB | 26% |
| The world map, pinned | One zone 512×512 (512 KB); its pack (395 KB) | 907 KB | 44% |
| A busy capital | 3 packs: city, castle, interiors (1,050 KB); city 256×192 (96 KB), 5 more zones at 128×96 to 128×128 (144 KB); dialogue 80 KB, scripts 30 KB | 1,400 KB | 68% |

In today's layout the world map wouldn't fit: its two layers, each stored twice, are 2 MB, and its
collision map another 512 KB.

Packs fill an area, and collision pages are most of each pack. If real maps come out at 600 pages or
more, the saving is there: pages shared between packs, or the tool merging pages that differ by a
pixel or two.

## What it replaces

| Today | With metatiles |
|---|---|
| Each layer by rows and by columns | The metatile map and the entry tables |
| The collision map | The collision ref table |
| Tile records' attribute, `hx_map_attr` | The attribute table, read through the map |
| The exit map | The action ref table |
| `hx_map_shape` | `hx_map_set` |
