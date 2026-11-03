# The dialogue box

**Built and passed on the cart 2026-11-03.** It replaces the box that printed the 8x8 font into a
tilemap. The `zone` template uses it, and `hx_map.h` has the calls.

The box is 9 rows of BG3 across the whole screen, 64 lines tall when open, drawn over everything
with a border and a colour gradient behind the text. What's new is that its text is a picture:

- **The text area is a canvas of the box's own BG3 characters.** Glyphs are drawn into a copy in
  WRAM, and only the characters that changed go to VRAM. So a font can have any number of glyphs,
  each its own width, which is what a language like Japanese needs, and they all live in PSRAM.
- **Text types in a few glyphs a frame** and, once the box's four lines are full, **scrolls up a
  pixel at a time** to make room for the next line.
- **A face is a 48x48 sprite** in a cutout on the left or right of the box, or there's none.
- **A script tool lays the text out ahead of time**, for the box each entry uses: line breaks,
  each line's starting pixel, centring. The runtime never measures a word.

## The art and the script

A project has up to three new kinds of file, and `hx-build` makes each:

| Source | Becomes | What it is |
|---|---|---|
| `gfx\fonts\<name>.png` and `<name>.txt` | `<name>.hxf` | A font |
| `gfx\faces\<name>.png` | `<name>.face` | A 48x48 face |
| `text\<name>.txt` | `<name>.hxt`, and `<name>_text.h` for the C | A script |

**A font** is a sheet of 16x16 cells, one glyph in each, in reading order. Ink is any colour but 0,
inside the top 11 rows and left 15 columns of its cell, since the tool adds a shadow one pixel right
and down. Each glyph is as wide as its ink, plus `gap`. The `.txt` beside it lists the cells:

```
# the cells, left to right, then down
chars ABCDEFGHIJKLMNOPQRSTUVWXYZ
chars abcdefghijklmnopqrstuvwxyz
space 4          # the space's width
gap 1            # pixels after each glyph
```

A `chars` line is taken as it stands, `#` and all, and there can be as many as needed. The
`zone` template's font is the runtime's own 8x8 font, one row down in each cell.

**A face** is a 48x48 indexed PNG of 16 colours, colour 0 see-through.

**A script** names its font, then has entries:

```
font main                                   # gfx\fonts\main.png: what it's measured in

== keeper face=keeper side=left             # an entry: its name, its face and where it sits
Welcome to the Rusty Anchor! Lines of a     # a paragraph: lines until a blank one, joined
paragraph are joined and wrapped to fit.    #   and wrapped to the box

The next paragraph waits for the player,    # a blank line: a pause, then this scrolls in
then scrolls in under the last.
--                                          # a pause, then a new page
A new page starts with the box empty.

== sign align=center wrap=off               # no face; each line its own, centred
THE RUSTY ANCHOR
No wading in the lobby.
```

- `face=` names a face; the script numbers them in the order they first appear, from 1.
- `side=` is `left`, `right` or `none`: `left` when there's a face, `none` when there isn't.
- `align=center` centres each line; `wrap=off` keeps each script line as one box line, and it's an
  error if one doesn't fit.
- The text beside a face is 184 pixels wide, and 232 with none. A character the font lacks, or a
  word wider than the box, is an error with its line number.

`<name>_text.h` has a number for each entry and face, `DIALOGUE_KEEPER` and `DIALOGUE_FACE_KEEPER`
for `dialogue.txt`, so the game says entries by name.

## In the game

At a load, in forced blank, after `hx_map_load`:

```c
load_whole("main.hxf", PSRAM_OF(FONT_BANK));    /* a font starts a bank */
load_whole("dialogue.hxt", PSRAM_OF(TEXT_BANK));  /* a script too: no entry crosses one */
load_whole("keeper.face", PSRAM_OF(FACE_BANK));
hx_box_init(0x7C00, 0x1000, 0x7FFF, 0x0421);    /* gradient top and bottom, text, shadow */
hx_box_font(FONT_BANK);
hx_box_text((u32) TEXT_BANK << 16);
hx_box_slots(8);                                 /* the face's 9 actors: 8-16 */
```

Then, between `hx_map_frame` and `hx_map_end`:

```c
face = hx_box_say(DIALOGUE_KEEPER);              /* a new page with that entry */
if (face == DIALOGUE_FACE_KEEPER) hx_box_face(FACE_ADDR);
...
hx_box_show(y, lines);                           /* each frame: where, and how open */
st = hx_box_run(held_a ? 4 : 1);                 /* this frame's glyphs */
if (st == HX_BOX_WAIT && pressed_a) hx_box_next();
if (st == HX_BOX_END && pressed_a) close_it();
```

`hx_box_run` returns `HX_BOX_BUSY` while it types, scrolls or clears, `HX_BOX_WAIT` at a pause, and
`HX_BOX_END` when the entry's all shown. Its argument is the glyphs to draw this frame. At 4 or
more it also scrolls 2 pixels a frame instead of 1. `hx_box_face_name(face)` gives a face's name
from the script, so a game with many faces can load each by name.

## How it works

**The canvas** is 7 rows of 30 characters, 2 bits a pixel: 56 lines, a ring. The box shows 48 of
them, 4 lines of 12 pixels, and the ring's spare row is where the next line comes in. Its copy in
WRAM is 3,360 bytes. A glyph is drawn by OR-ing its text and shadow into the copy: the shadow first
clears plane 0, so text over another glyph's shadow still wins. Each glyph row goes through the
cart's multiplier: `(L << 8 | R) * 2^(8 - x & 7)` gives the row's three shifted bytes at once, so
nothing is shifted a bit at a time and nothing is pre-shifted in PSRAM. A glyph takes about 1,500
cycles (an estimate).

**What goes to VRAM** is each ring row's changed columns, as one DMA, through the video queue, up to
60 characters (960 bytes) a frame. A new page clears the whole ring, which takes 4 frames to send,
and the box waits for it before typing.

**Scrolling** is the box's map, not the canvas. The map's rows 1-7 show the ring from its top row
down, and the BG3 scroll on those lines adds the fine scroll, 0-7. The box's scroll HDMA has three
parts now: the top border at row 0, the text at the fine scroll, and the bottom border from map row
8. When the fine scroll passes 7, the ring's top row has left the box: it's cleared, sent, and the
map's rows are rewritten one row on, all in the same vblank as the scroll.

**The face's cutout** is a different map entry: plain fill at priority 0 in the face's 6 columns.
The box's lines show only BG3 and sprites, so the face's sprites, at priority 3, draw over the fill,
and the gradient carries on behind them. The face is 9 16x16 actors, locked and screen-fixed, that move
with the box: each row of them shows once the box is open past that row's top line, so a box sliding
up from the bottom of the screen brings its face up with it. A sprite that wanders into the cutout's columns on the
box's lines would show there too, so give the face the lowest slots: locked actors keep their own
OAM entry, and lower entries are in front.

## What it takes

| What | Where |
|---|---|
| The box's map, 9 rows | VRAM `$0C00-$0D1F` |
| Plain fill, character 420, and canvas characters 0-90 | VRAM `$0D20-$0FFF`: where the old 8x8 font was |
| Canvas characters 91-209 | VRAM `$1C00-$1FB7`: BG2's own tile rows 6 and 7, which `hx-map` no longer uses in a zone |
| The face's tiles | sprite tiles 426-479's 6x6 block, rows 10-15 and columns 10-15 of sprite bank 1 (`$7AA0` on) |
| The face's colours | sprite palette 3 |
| The canvas's copy | 3,360 bytes of WRAM `$7F` |
| HDMA | channels 2-6 while the box shows |

Taking BG2's rows 6 and 7 leaves a zone 47 tiles of BG2's own, less 8 for each row of 16 that BG3's
water takes, and caps the water at 78 different tiles (it was 110). BG2 tiles past that go in the
shared slots, as before.

## Not done yet

- **The dialogue action:** a metatile whose action is dialogue, run by an interact trigger, with an
  entry number for its argument: step 2 of the metatile plan.
- **Text filled in at run time,** like a name or a number: those spans will be laid out by the
  runtime, which means measuring them there.
- **A prompt** at a pause, and faces that talk.
