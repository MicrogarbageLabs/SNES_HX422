/* ============================================================
 *  hx_map.h -- an overhead map: two scrolling layers of 16x16 tiles sharing
 *  a tileset, animated tiles and streamed characters, from a .hxm
 *  (docs/map-format.md).
 *
 *  At a loading screen, in forced blank:
 *
 *    st = hx_map_load("town.hxm", 0xD0);       (a bank: 64 KB boundary)
 *    if (st) hx_fail("TOWN.HXM", st);
 *    hx_map_goto(x, y, x, y);
 *    hx_map_frame(x, y, x, y);                 (so the first vblank has the scroll)
 *    hx_map_end();
 *    hx_wait_vblank();
 *
 *  Then each frame, after the game's logic:
 *
 *    if (!hx_map_frame(x, y, x, y)) {          (x, y: each layer's camera, in pixels)
 *        hx_map_char(0, frame_address);        (only when its frame changes)
 *        hx_map_end();
 *    }
 *    hx_wait_vblank();
 *
 *  What that sends in one vblank, at most: the block, a row and a column on
 *  both layers, six characters. It's been measured to fit with 24 animated
 *  tiles, so print text before hx_map_end: a text upload holds characters
 *  back a frame, and the block too if strips are going.
 *
 *  A camera moves at most 16 pixels a frame. Further is a hx_map_goto, in
 *  forced blank. Characters are 16x24: sprite tiles n * 2 and n * 2 + 32
 *  (bank 0 of sprites, at VRAM $6000), two 16x16 sprites. Their frames can't
 *  cross a bank.
 *
 *  Text can go over the map on BG3: HX_MAP_TEXT_ON turns it on. It uses
 *  colours 1-3 of palette 0, so leave those free in the art, or set them
 *  after the load.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#ifndef HX_MAP_H
#define HX_MAP_H

#include "hx422.h"

#define HX_MAP_LAYER1 0         /* bg1.png, over the characters */
#define HX_MAP_LAYER2 1         /* bg2.png, under them */
#define HX_MAP_TEXT_ON()  (*(volatile u8 *)0x00212C = 0x17)

u16  hx_map_load(const char *path, u16 bank);   /* forced blank; HX_OK or a status; the PPU set up for it */
void hx_map_goto(u16 x1, u16 y1, u16 x2, u16 y2);   /* forced blank: fills the tilemaps around the cameras */

u16  hx_map_frame(u16 x1, u16 y1, u16 x2, u16 y2);  /* 0, or 1: last frame's list is still waiting, so skip this one */
void hx_map_char(u16 n, u32 src);               /* character 0-5's new 192-byte frame */
void hx_map_set(u16 layer, u16 x, u16 y, u16 cell);  /* changes a cell, between frame and end */
void hx_map_end(void);                          /* last: the list goes at the next waited vblank */

u16  hx_map_cell(u16 layer, u16 x, u16 y);      /* a cell, 0 past the edge */
u16  hx_map_attr(u16 x, u16 y);                 /* both layers' tile attributes, or'd */
u16  hx_map_size(u16 which);                    /* 0 width, 1 height, in cells */

u16  hx_map_setup(u16 bank);                    /* inside hx_map_load */
void hx_map_seed(u16 layer, u16 l, u16 t);      /* inside hx_map_goto */

#endif
