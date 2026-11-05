# HX-422 devkit

Everything needed to make an HX-422 game in one place: the compiler, the libraries, the cart's core
and firmware, a build that turns a project folder into a ROM plus its files on the SD card, and
templates to start from. Windows 10 or later. There's nothing to install.

## What you need

- **An FXPak Pro** (the sd2snes mk3 board) and a real SNES. The HX-422 is an FPGA core and firmware
  for that cart; it doesn't run on other flash carts, and **no emulator runs it**, so testing means
  copying to the card.
- **The kit's firmware on the cart.** It's stock sd2snes 1.11.2 plus the HX-422 additions, and every
  other ROM on your card loads as it did. To go back, put a stock release's `firmware.img` and
  `firmware.stm` in `sd2snes` and power-cycle. **Copy your card's `sd2snes` folder somewhere first.**
- **A cold boot after copying a new firmware.** The FXPak flashes it at power-on, and the menu shows
  the version it's running. If a game reports status `02` on a new call, the firmware is out of date.

## Getting started

1. Extract the zip. Any folder will do, spaces and all, as long as its name uses your Windows
   language's alphabet: from a Japanese folder on an English Windows, say, `hx-encode` can't work.
2. Double-click **`HX422 Shell.bat`**. It opens a PowerShell window with the tools on its path. Only
   that window is affected; nothing on the machine changes. If Windows warns about a file from the
   internet, choose **More info**, then **Run anyway**.
3. Make a game and build it:

```powershell
hx-new mygame        # templates\game -> projects\mygame
hx-build mygame      # -> out\sd
```

4. Copy everything in `out\sd` to the SD card's root, then run `/mygame/mygame.sfc` from the FXPak's
   menu. The first copy puts the HX-422 core and firmware in `sd2snes`; the FXPak updates itself from
   those on its next start.

`hx-build` with no name builds the project in the current folder, and any folder with a `main.c` and
an `hdr.asm` builds: `hx-build templates\minimal`. The options below work too:
`hx-build mygame -NoCartRam`. The shell also has `816-tcc`, `816-opt`, `wla-65816`, `wlalink`,
`gfx4snes`, `snesbrr` and the other asset tools on its path. `hx-help` lists the commands.

The API is in `docs\api.md`, every call is listed in `docs\reference.md`, and the compiler's own
manual is `tools\816-tcc\Readme.md`.

## Working from the repo

In a checkout, the same scripts run from `devkit\`. They need two things the zip brings along:

1. **PVSnesLib 4.5.0**: unzip it into `devkit/tools/pvsneslib/`
   ([tools/pvsneslib/README.md](tools/pvsneslib/README.md)), or pass `-Pvsneslib`.
2. **The core and firmware**: the build takes them from `build/sd/sd2snes/`, or from `devkit/core/`
   ([core/README.md](core/README.md)).

The compiler is the 816-tcc fork, built next to the repo. `.\devkit\package.ps1` makes the zip, then
unzips it into a clean environment and builds from it to check it stands on its own.

## Templates

| Template | What it is |
|---|---|
| `minimal` | Text, the pad and a frame loop. Nothing else in the way. |
| `sprites` | Pictures from PNG files: a scrolling background and two sprites. Start here for anything with graphics. |
| `actors` | Forty sprites sorted, drawn and pixel-collided by the FPGA. Start here for many resident sprites. The collider needs a core built with `-Collide`: the default core sorts and draws only. |
| `saves` | A save game: the card unlocked just long enough to write it. |
| `zone` | A town or dungeon: more tiles in the zone layout, water on BG3 to wade through, and a dialogue box that slides in. Everything else as `maps`. |
| `maps` | An overhead town: two scrolling layers, animated tiles, and a streamed 16x24 hero walking with collision. Start here for an RPG. |
| `crowd` | The `maps` town with 16 different characters changing in the same frame, on two pages. |
| `fmv` | Plays a video from the card, with the screen set up again afterwards. |
| `game` | A game's shape: boot, title, play, pause and the frame loop, with sound handles, a sound steered every frame with the player (`HX_STEER`), one-shots panned to where the player is, and optional looping music. |

## A project folder

| File | |
|---|---|
| `main.c` | `main()`. The one C file built against the project's `hdr.asm`. |
| `hdr.asm` | The ROM header and vectors. Change `NAME`, leave the rest: map `$31`, carttype `$E3` and the runtime's vectors are what make it an HX-422 game. `build.ps1` checks them. |
| `*.c`, `*.asm` | Any more source files. All of them are built. |
| `assets/` | Copied next to the ROM. Everything the game loads by name. |
| `gfx/bg/*.png` | Backgrounds, converted at each build. |
| `gfx/sprites/*.png` | Sprite sheets, converted at each build. |
| `gfx/actors/*.png` | Sprite sheets for the actor engine, with frames and collision masks. |
| `gfx/maps/<area>/` | An area's map: its layers, animated tiles and tile attributes. |
| `gfx/chars/*.png` | Streamed characters: 16×24 frames. |
| `gfx/fonts/*.png` | The dialogue box's fonts, each with a `.txt` of its characters. |
| `gfx/faces/*.png` | The dialogue box's 48×48 faces. |
| `text/*.txt` | The dialogue box's scripts. |

The output is `out/sd/sd2snes/` (the core) and `out/sd/<name>/`, which holds the ROM, its `.sym`
(for a debugger) and the assets. A game's file calls can only see its own folder (the path
sandbox: `".."`, `":"` and `"\"` are refused), so each game gets a folder of its own.

## Graphics

Put PNGs in the project and the build converts them with `gfx4snes`. The results land next to the
ROM, and the game loads them by name.

| Folder | The PNG | The build makes |
|---|---|---|
| `gfx/bg/` | Indexed, 16 colours, 256×256 | `name.pic` (tiles), `name.pal`, `name.map` |
| `gfx/sprites/` | Indexed, 16 colours, 128 wide, cut into 16×16 blocks. Colour 0 is see-through. | `name.pic`, `name.pal` |
| `gfx/actors/` | The same as sprites. | `name.pic`, `name.pal`, and `name.frm`: 40 bytes for each block, its frame and collision mask, loaded with `hx_data_load`. |
| `gfx/maps/<area>/` | `bg1.png`, `bg2.png`, 16×16 tiles, up to 8 palettes. [docs/map-format.md](docs/map-format.md) has the rules. | `<area>.hxm`: tiles with duplicates and flips culled, both layers, animated tiles and attributes. |
| `gfx/chars/` | Indexed, 16 colours, 16×24 frames. Colour 0 is see-through. | `name.chr`: 192 bytes a frame, for `hx_map_char`, and `name.pal`. |
| `gfx/fonts/` | 16×16 cells, a glyph in each, any colour but 0 for ink, and `name.txt` listing the cells' characters. [docs/dialogue.md](docs/dialogue.md) has the rules. | `name.hxf`: 64 bytes a glyph, for `hx_box_font`. |
| `gfx/faces/` | Indexed, 16 colours, 48×48. Colour 0 is see-through. | `name.face`: its tiles and colours, for `hx_box_face`. |
| `text/` | A script: `font`, then `== entry` lines and their text. | `name.hxt` for `hx_box_text`, and `name_text.h` with each entry's number, for the C. |

```c
/* with the screen off */
hx_load_vram("bg.pic", BG_CHR);             /* VRAM word address */
hx_load_vram("bg.map", BG_MAP);
hx_load_cgram("bg.pal", 0);                 /* colour index */
hx_load_vram("sprites.pic", OBJ_CHR);
hx_load_cgram("sprites.pal", 128);          /* sprite colours start at 128 */
```

- **The screen must be off:** VRAM ignores DMA while the PPU draws. Load a scene, then turn the
  screen on. Each call returns 0, or a status for `hx_fail`.
- **Sprites:** the handler uploads `hx_oam` every frame. With `hx_oam` you place them yourself, as
  the template does. For many, use the actor engine ([docs/actor-engine.md](docs/actor-engine.md)).
- **Already in memory:** `hx_vram` and `hx_cgram` take any ROM, PSRAM or WRAM address, so a `const`
  table works too. In vblank they're good for about 6 KB.

## Maps

An overhead area is a folder of PNGs that `hx-build` turns into one `.hxm`. The `maps` template is
the place to start, and [docs/map-format.md](docs/map-format.md) has the art's rules.

```c
/* at a loading screen, in forced blank */
st = hx_map_load("town.hxm", 0xD0);             /* a bank: it loads at a 64 KB boundary */
hx_map_goto(x, y, x, y);

/* each frame, after the game's logic */
if (!hx_map_frame(x, y, x, y)) {                /* each layer's camera, in pixels */
    hx_map_char(0, frame_address);              /* only when that character's frame changes */
    hx_map_end();
}
hx_wait_vblank();
```

- **Two layouts.** The default has 231 tiles and 24 animated ones. `layout shared` in `map.txt`, for
  towns and dungeons, has 294 tiles, a third layer of water and a dialogue box.
- **A camera moves up to 16 pixels a frame.** Further is `hx_map_goto`, in forced blank.
- **`hx_map_frame` costs** about 1,100 CPU cycles a frame on average and 4,300 at worst under a stress
  test, of about 60,000, measured before metatiles. Building a new row or column from the metatile
  map adds an estimated 1,100 to 1,500 cycles each, so about 3,000 more when scrolling diagonally.
- **Print text before `hx_map_end`.** A text upload holds characters and animations back a frame.
- **A cell is a metatile:** what each layer draws, its collision, attribute and action.
  `hx_map_set(x, y, m)` gives a cell metatile `m`, between `hx_map_frame` and `hx_map_end`, and
  `hx_map_meta`, `hx_map_attr` and `hx_map_action` read one.

### Vblank

Tiles and characters take turns, four a cycle, so each vblank carries a row and column of each
layer, a quarter of the animated tiles, and one group of up to 8 characters. All of that has been
measured to fit on the cart, with the whole palette going up every frame as well.

- **Animations** each have their own frame count and rate, down to one tile, and `hx-map` spreads them
  across the turns. A frame shows for a multiple of 4 vblanks, so they change at 15 fps at most.
- **`hx_map_phases`** says how many groups of 8 characters take turns: 4 (32 characters at 15 fps, the
  default), 2 (16 at 30) or 1 (8 at 60). The game stays at 60 fps whichever you pick.
- **`hx_vblank_extend(4, 15)`** blanks 4 lines at the top and bottom of the picture for about 1,300
  bytes more vblank. Turn it on after loading, and off before any `hx_vram` or `hx_cgram`.

### Characters

A character is 16×24, two 16×16 sprites, and the sprite sizes are 8×8 and 16×16. `HX_CHAR_TILE(n)` is
its upper piece's tile, and the lower piece is 32 on.

- **Past 8 characters, objects go in sprite bank 1.** Each group takes 64 tiles of bank 0, so the
  second group starts where the first template's objects sit.
- **A character is a place in VRAM, not a person.** Any number of actors can show it, and one
  `hx_map_char` moves them all. The `zone` template's guards share the NPC's. Flipping an actor's
  `attr` gives the other facing for nothing.
- **For more than 8 different characters in the same frame,** `hx_map_pages` gives 16 on two pages:
  frames fill a hidden page over several vblanks, then `hx_map_flip` shows them all. It needs no extra
  bandwidth. The `crowd` template shows it, and `hx_map.h` has the rules.
- **`hx_map_char_now`** sends one character at the next vblank, whatever the turn: for the player.
- **`hx_char_actor`** sets up a character's two actors. In the frame loop, use the macros, which make
  no call: `HX_MAP_PLACE`, `HX_MAP_PLACE3`, `HX_MAP_X`, `HX_MAP_Y` and `HX_CHAR_AT`. With constant
  slots they compile to a few long loads and stores.

### Moving around

- **Bodies:** up to 16, in subpixels. `hx_map_move` stops a body at the map's shapes and slides it
  around curves, the same frame, from tables baked by `hx-map`.
- **Against each other** they're circles, with `hx_map_radius`. Bodies far apart cost nothing.
- **Routes:** `hx_map_route` walks an NPC through a table of steps. It waits if something's in the way,
  and the player can slide around it.
- **Depth:** the actor engine sorts by feet, so an actor standing at the base of something tall is
  walked behind and in front of. `bg1` always draws over characters and `bg2` under them.

### Colour

- **Liquids:** in a zone, three palettes of 3 colours each, for water, lava, acid, with `cycle`,
  `sparkle` and `frame` lines in `map.txt`. `hx_map_liquid_hold` hands one to the game.
- **The whole palette:** set `hx_pal_bytes = 512` before loading, and `hx_palette[]` goes up every
  frame, so any colour can change on any frame.
- **The dialogue box:** in a zone, `hx_box_init`, `hx_box_say`, `hx_box_run` and `hx_box_show`: fonts
  of any size from `gfx\fonts`, 48x48 faces from `gfx\faces`, scripts in `text\*.txt` laid out by the
  build (`docs\dialogue.md`). On any line, sliding or opening
  like a blind, with a colour gradient behind the text.

## Saves

A save is a file next to the ROM. The card is read-only to a game until it asks, and the firmware
holds that, so a crashed game can't damage the card:

```c
hx_text_print(2, 12, "SAVING - DON'T POWER OFF");
hx_sd_unlock();
st = hx_open(0, "save.dat", HX_TRUNC);
if (!st) st = hx_write(0, 0UL, hx_psram_addr(&save), (u32) sizeof(save));
if (!st) st = hx_close(0);
hx_sd_lock();                   /* returns when it's on the card */
```

- **Show the notice first, and wait a frame.** The game halts during the save. `hx_sd_lock` returns
  when the data is on the card, so take the notice down after it.
- **A write while locked** answers status `08`. Every ROM load and RESET locks the card.
- **Keep a check value in the save,** as the `saves` template does, so a file cut short by a power
  cut reads as no save.
- **A save comes from PSRAM,** so it needs cart RAM (the default), not `HX_WRAM`.

## Video

`hx-encode` turns a video into an `.hxv`. Put it in the project's `assets`, and `hx_fmv_play` plays it.

```powershell
hx-encode movie.mp4 -Out projects\mygame\assets\intro.hxv
hx-encode movie.mp4 -Mode 200 -Seconds 30 -Start 60 -Out intro.hxv
hx-encode movie.mp4 -Subs en.srt,ja.srt -SubLang eng,jpn -Out intro.hxv
```

| `-Mode` | Picture | Good for |
|---|---|---|
| `192hq` (the default) | 240×192, 20 fps, two layers, subtitle tracks | The best picture. Takes all of VRAM and every HDMA channel. |
| `200` | 240×200, 20 fps, one layer | Sprites or a HUD over the video. |

Both carry 44.1 kHz stereo, and extra language soundtracks with `-Audio`. `hx-loudness assets` brings
a game's WAVs to one level, writing the results to `loud\` in the current folder (or `-Out`) and
leaving the originals alone. Music and voice files sort themselves by folder name.

**Both need ffmpeg,** which is too big to ship in the kit. Get a Windows build from
[ffmpeg.org/download.html](https://ffmpeg.org/download.html), and put `ffmpeg.exe` and `ffprobe.exe` in
`tools\ffmpeg`. Nothing else needs them.

## Music loops

A song's loop lives in its WAV, in the standard `smpl` chunk, so it travels with the file and the
game's code is just `hx_music_load("song.wav")`. The song plays its intro, runs to the loop's end and
goes back to the loop's start, sample-exact. With no loop in the file, the whole track repeats.

```powershell
hx-loop assets\song.wav -Start 12.5 -End 74.25     # seconds
hx-loop assets\song.wav -StartFrame 551250 -EndFrame 3274424   # or exact frames
hx-loop assets\song.wav                            # show it
hx-loop assets\song.wav -Clear                     # the whole track loops again
```

- **Any sound editor that writes `smpl` loop points works too,** and the first loop in the file is
  the one used.
- **Past the loop's end nothing plays,** so a file can keep its fade-out for other uses.
- **A loop must end past the first half second,** which is what's loaded ahead of the file.
- **`hx-loudness` keeps the loop.** Other tools may drop the chunk, ffmpeg among them: run `hx-loop`
  after them.
- **To play once, or set a loop in code:** `hx_music_load_at(path, HX_NO_LOOP, 0UL)`, or a frame in
  place of `HX_NO_LOOP`.

## What a game links

| Part | What it is |
|---|---|
| **hxrt** (`sdk\hxrt`, in the repo `snes/hxrt`) | The runtime: start-up, the vblank handler (pads, lag count, OAM, shadow text), file handles, bus releases, the actor engine, the multiplier, and text. It's all in `hx422.h`. |
| **hxaudio** (`sdk\hxaudio`, in the repo `snes/hxaudio`) | Sound effects and handles, music and voice-line streaming, echo and reverb, FMV, and the frame calls and data region. Include `hx_audio.h` for everything. |
| `libtcc.obj` | PVSnesLib's compiler helpers. |

Unused code is dropped at link time, so `minimal` comes out at about 4 KB.

## Limits worth knowing now

- **The ROM is 128 KB unless you say otherwise.** Sounds, music, graphics and FMV belong on the card
  as files the game loads; `-RomSize` is for what the 65816 reads directly, such as lookup tables.
  See "Big tables and -RomSize" below.
- **816-tcc is slow at some things**: locals are slower than globals (they live on the stack);
  divides, 32-bit shifts and shifts by more than 4 become library calls or loops. Keep the frame
  loop on plain variables, and leave the heavy lifting to the FPGA's units (the mixer and actor
  engine) and their macros. With the fork, a global array indexed by a variable is
  `ldx` + `lda arr,x`, and a multiply runs on the cart's multiplier:
- **`-mhx422`**: the builds compile with it (the fork only): C's `a * b`, and the 16×16→32 step of
  32-bit multiplies, use the HX-422 multiplier at `$3C30` (about 30 cycles, where `tcc__mul` took
  about 125); `__HX422_MUL__` is defined. There is one multiplier, so a vblank callback written in C
  mustn't multiply, or build with `-NoHwMul`.
- **`HX_FAST`** (`hx422.h`, the fork only): `u16 HX_FAST step(u16 x, u16 y);` passes the first 4
  parameters of 2 bytes or less in direct page slots instead of on the stack, about 4 cycles less
  an argument and no pop after the call. Put it on the prototype and the definition. Its parameters
  have no address (`&x` won't compile: copy it to a local). Worth it on small functions called
  every frame; an assembly function can't be `HX_FAST` unless it reads `tcc__a0`.. itself.
- **Globals live in cart RAM** (the fork only, on by default). Every C global lives in PSRAM bank
  `$C8`, not WRAM, and the data bank register points there:
  - **Faster:** a file's own globals are read DB-relative at FastROM speed, about 12% faster than
    from WRAM, and 25% for initialised ones.
  - **More room:** a whole 64 KB bank.
  - **The switches:** `build.ps1 -CartRam C8 -CartRamSize 10000` sets the bank and how much of it
    the globals may use (hex). The build fails if they outgrow it. `-NoCartRam` puts them back in
    WRAM.
  - **`HX_WRAM`** (`hx422.h`) keeps one variable in WRAM, zeroed at start-up:
    `u8 HX_WRAM hdma_table[64];`. Use it for an HDMA table, a DMA source read during a release,
    or anything a release touches, because a release takes PSRAM away from the SNES.
  - **The allocator:** the fast PSRAM stack starts at the bank after cart RAM.
- **Inline asm works with operands** (the fork only): GCC-style
  `asm("lda.b %1\n sta.b %0" : "=r"(x) : "r"(y));`. The constraints are in the fork's Readme. For
  bigger routines, put assembly in a `.asm` file in the project. The ABI is in the runtime's
  comments (arguments on the stack, after `php` at `5,s`; results in `tcc__r0`).

## Big tables and -RomSize

`hx-build mygame -RomSize 512K` sets the ROM's size: `128K` (the default), `256K`, `512K`, `1M` or
`2M`. A build reports how much is free, and tells you if the ROM is too small.

```c
const u8 sine[65536ul] = { ... };      /* with the fork, any const table of 4 KB or more */
```

- **A `const` table of 4 KB or more gets a section of its own**, and the linker puts it in any bank
  with room. A smaller one stays in bank 0's upper half, which also holds the vectors and start-up
  code, so that area is 32 KB at most, shared.
- **Each table must fit in one 64 KB bank.** A table of exactly 64 KB fills a bank and starts at
  `$xx:0000`, so a `u16` index reaches all of it. Keep to that: `u8 t[65536ul]`, or `u16 t[32768u]`,
  whose index is doubled and wraps at 32,768. A table can't span banks, and a pointer never carries
  into the next bank.
- **128K holds one 64 KB table, 256K three, 512K seven,** when the code fits in bank 0 with them.
  `1M` has room for fifteen and `2M` for thirty-one.
- **Up to 512K the ROM is write-protected.** Past that, the upper part isn't, so a stray write can
  change it. The build warns you.
- **Past 512K, cart RAM moves** to the first bank after the ROM: `$D0` for `1M`, `$E0` for `2M`.
  `hx_psram_alloc` follows it, so its fast stack is that much smaller. `-CartRam` still picks another
  bank, and the build refuses one inside the ROM. Reach your globals through C, not a fixed address.
- **`hdr.asm` must say `ROMSIZE HX_ROMSIZE`,** as the templates do. A project made before this says
  `$07`; the build tells you if the two disagree.
- **Loading a large ROM takes longer** at power-on, because the FXPak reads all of it from the card.

## Compiler traps

816-tcc miscompiles some ordinary C, silently. Each of these was found on the cart. Sizes first:
`int` and `long` are 16 bits, `long long` (and so `u32`/`s32`) is 32, a pointer is 24 bits in 4 bytes.

The build uses our 816-tcc fork when it's there (`build.ps1` prints which compiler ran). The fork
types constants the C99 way for those sizes, so `0x410000UL` is a 32-bit `unsigned long long`.
The fork also keeps the bank in static pointer initialisers and in `(u32)` casts of pointers.
PVSnesLib's own 816-tcc does none of this. With it:
- anything up to `$7FFFFFFF` is a 16-bit `int`, so a `?:` between two such constants, or one plus
  a 16-bit variable, loses the bank: use if/else and `p = 0x410000UL; p += off;`;
- `static u8 *p = (u8 *)0xC80000UL;` keeps the low 16 bits only: assign it inside a function;
- `(u32)&var` sign-extends the address instead of taking the bank, so anything at `$2000` and up
  lands in bank `$00`.

| Don't | Do | Why |
|---|---|---|
| `x & ~3UL` | `x & ~3ULL`, or `x & 0xFFFFFFFCUL` | `UL` is 16 bits here (`long` is), so `~3UL` is `$FFFC` and the mask clears the high word. A small 32-bit constant needs `ULL`. |
| `j < 65000` with a `u16 j` | `j < 65000u`, or hex | A decimal constant over 32767 is `long long`: the compare becomes 32-bit and slow. |
| `#define M(n) ((n) < 0 ? -1 : 1)` in a constant | arithmetic only (`+ - * / >=`) | A `?:` of constants isn't folded: it becomes runtime branches. |
| `void set(u16 reg, u16 v) { REG(reg) = v; }`, `REG(0x2BC0 + i)` | a macro on a constant address, one per register | A register address from a variable gets a garbage bank. A constant address is one `sta.l`. |
| `if (x != 0xFFFFFFFFUL && x >= y)` | nested `if`s | A 32-bit `!=` on the left of `&&` is inverted. |
| `p[i]` with a `u32 i`; one object across a bank line | `u16` indexes; objects inside one 64 KB bank | Pointer + `long long` miscompiles, and pointer + `u16` never carries into the bank. `hx_psram_alloc` keeps blocks of 64 KB or less inside a bank. |
| `REG(0x2137);` to latch or acknowledge | `dummy = REG(0x2137);` | A bare volatile read is dropped. |
| A global named `keep` | another name | It's a reserved word in the assembler's RAM sections, and the build fails with `Unexpected symbol`. |

When something reads wrong, look at what the compiler made of it: `out/obj/<project>/main.asm`, and
search for the function. A `pea.w`, `lda.w #` or `stz` of the high word shows a bank being kept or lost.

## Licences

`licenses\NOTICE.md` lists every part of the kit, its licence and where its source is.

Public domain (CC0). No warranty.
