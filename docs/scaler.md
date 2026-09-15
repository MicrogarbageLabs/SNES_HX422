# HX-422 image scaler (T15)

Status: **proposed and optional. Nothing is built.** It's built last, and only if the refit after
T14 leaves room in the budget.

The scaler scales and rotates an image from PSRAM into SNES tiles, clipped to a destination box.
Each image is one job, queued like a copy and run in the frame's release. The result can go up to
VRAM in the same frame's staged upload.

## What it does

For every pixel of the destination box, it works backwards to a source pixel through an affine
map. That's the same maths as Mode 7. Two fixed-point accumulators step per pixel, so there's no
multiply in the pixel loop.

- **Sampling is nearest-neighbour.** SNES pixels are palette indices, so there's nothing to blend.
- **Clipping:** a destination pixel that maps outside the source comes out as colour 0, which is
  transparent. A rotated image therefore stays inside the destination box, with transparent
  corners.
- **Box size:** the box has to be big enough for the rotated image's bounding box. A 45×45 image
  fits a 64×64 box at any angle (45 × √2 ≈ 64). Anything beyond the box is clipped.
- **Flips** are just negative scales, so they cost nothing.
- **The pivot** is a point in the source, placed at the centre of the destination box.

## Formats

- **Source:** chunky, one byte per pixel (a palette index), emitted by the asset tool.
  - The stride is a power of two (32, 64, 128 or 256 pixels), so the address is a shift, not a
    multiply.
  - With 8 MB, a byte per pixel costs nothing that matters.
- **Destination:** SNES tiles, 4bpp (sprites and most background modes) or 8bpp (Modes 3 and 4).
  - The engine packs each 8-pixel row into bitplanes as it goes.
  - Tile rows are written back to back. The game uploads each tile row to its place in VRAM with
    `hx_vram`: 4 uploads for a 32×32 sprite, 8 for a 64×64.
  - The destination can be PSRAM or the 2 KB BRAM scratch. Output in the scratch can be read straight
    back by the 65816, even during a release.

## Setup

The job carries the inverse matrix and the origin. `hx_scale_rotate()` computes them from the
angle and scale on the 65816, once per image rather than per pixel.
- **With the math unit (T13):** a few register reads.
- **Without it:** a sine table plus the SNES's own divider.

## Speed (estimate)

- **Reads:** one PSRAM read per destination pixel, through a one-word cache, since neighbouring
  destination pixels mostly land on neighbouring source pixels.
- **Box sizes:** a 32×32 box is 1,024 pixels and a 64×64 box is 4,096.
- **Time:** at an assumed 100 ns per read, that's about 0.1 ms and 0.4 ms of the release. On top
  of that it writes 512 bytes or 2 KB of tiles.
- **So per frame:** a handful of large rotated sprites, or many small ones. T15 measures the real
  figures.

## Cost (estimate)

- **Size:** about **600–1,000 LE** and **1 M9K**, for the tile packer and the output buffer. There
  are no multipliers in the pixel loop.
- **Estimates run low:** my collider estimate came in at about half the real figure, so treat this
  as a floor.
- **Budget:** the projected full core goes to 9,700–12,100 LE (63–79%). The top of that range is
  where fitting at 96 MHz gets hard, which is why the scaler waits for T14's measured refit.
- **If room is tight,** there's a lever: the collider's `ROW_W = 32` option roughly halves its row
  datapath, at the cost of limiting actor masks to 32 pixels wide.

## API

```c
typedef struct {
    hx_addr src;              /* chunky source, one byte per pixel */
    u16 src_w, src_h;         /* source size in pixels */
    u16 src_shift;            /* log2 of the source stride in pixels */
    s16 pivot_x, pivot_y;     /* rotation centre in the source */
    hx_addr dst;              /* SNES tiles out, tile rows back to back */
    u16 dst_tw, dst_th;       /* destination box in tiles */
    u16 bpp;                  /* 4 or 8 */
    u16 angle;                /* 65536 = one turn */
    s16 scale_x, scale_y;     /* 8.8 fixed point: 256 = 1.0; negative flips */
} hx_blit;

void hx_scale_rotate(const hx_blit *b);   /* queued; runs in the next hx_frame() */
```

Several can be queued in one frame; each is one job.

## Gate (T15)

- **Offline:**
  - a C golden model of the same inverse map, bit-exact including rounding and clipping;
  - a co-sim across angles, scales, flips and box sizes, with negative controls;
  - a standalone fit at 96 MHz.
- **On the cart:** a sprite spins and zooms continuously, and the ROM compares its output tiles
  against the model's for recorded frames.
