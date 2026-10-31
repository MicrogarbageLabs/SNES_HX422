/* ============================================================
 *  maps -- an overhead town: two scrolling layers of 16x16 tiles sharing a
 *  tileset, animated water and torches, and a 16x24 hero whose frames stream
 *  to VRAM as they change. Start here for an RPG.
 *
 *    hx-new mygame -From maps
 *    hx-build mygame
 *
 *  gfx\maps\town\     bg1.png over the hero, bg2.png under him, map.txt for
 *                     the animations and attributes (docs\map-format.md).
 *                     The build makes town.hxm.
 *  gfx\chars\*.png    16x24 frames. The build makes hero.chr and hero.pal.
 *
 *  The d-pad walks, and water, walls, trees and torches stop him: bit 1 of
 *  their tiles' attribute, from solid.png. B held runs, through everything.
 *  A swaps the tile under him for the one at the map's corner, to show a
 *  map can change.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "hx_audio.h"
#include "hx_map.h"

#define REG(a)      (*(volatile u8 *)(a))
#define REG_INIDISP REG(0x002100)

#define MAP_BANK   0xD0                 /* a .hxm loads at a 64 KB boundary */
#define HERO_BANK  0xF0                 /* the hero's frames */
#define HERO_PSRAM ((u32) (HERO_BANK - 0xC0) << 16)
#define FRAMES     12
#define FRAME_SIZE 192
#define WALK_RATE  8                    /* vblanks on each frame of a step */

#define OBJ_PRI2   0x20                 /* over bg2, under bg1: the map's priorities */

u16 px, py, camx, camy, mapw, maph;     /* in pixels */
u16 facing, step, tick, moved, frame, oldframe;
u16 held, nw, cx, cy, c;

/* can the hero stand here? His feet are the bottom 8 lines */
static u16 solid(u16 x, u16 y) {
    return hx_map_attr((u16) ((x + 3) >> 4), (u16) ((y + 16) >> 4)) & 1
         | hx_map_attr((u16) ((x + 12) >> 4), (u16) ((y + 16) >> 4)) & 1
         | hx_map_attr((u16) ((x + 3) >> 4), (u16) ((y + 23) >> 4)) & 1
         | hx_map_attr((u16) ((x + 12) >> 4), (u16) ((y + 23) >> 4)) & 1;
}

static void walk(void) {
    u16 nx, ny, speed, ghost;
    ghost = held & HX_PAD_B;
    speed = ghost ? 6 : 2;
    nx = px;
    ny = py;
    moved = 0;
    if (held & HX_PAD_LEFT) { facing = 3; moved = 1; if (nx >= speed) nx -= speed; }
    else if (held & HX_PAD_RIGHT) { facing = 2; moved = 1; if (nx + 16 + speed < mapw) nx += speed; }
    if (ghost || !solid(nx, py)) px = nx;
    if (held & HX_PAD_UP) { facing = 1; moved = 1; if (ny >= speed) ny -= speed; }
    else if (held & HX_PAD_DOWN) { facing = 0; moved = 1; if (ny + 24 + speed < maph) ny += speed; }
    if (ghost || !solid(px, ny)) py = ny;

    if (moved) {
        if (++tick >= WALK_RATE) { tick = 0; step = (u16) ((step + 1) & 3); }
    } else step = 0;
}

static void camera(void) {
    camx = 0;
    camy = 0;
    if (px > 120) camx = (u16) (px - 120);
    if (py > 100) camy = (u16) (py - 100);
    if (camx > mapw - 256) camx = (u16) (mapw - 256);
    if (camy > maph - 224) camy = (u16) (maph - 224);
}

/* two 16x16 sprites, tiles 0 and 32: three rows of the character's slot */
static void draw_hero(void) {
    u16 sx, sy;
    sx = (u16) (px - camx);
    sy = (u16) (py - camy);
    hx_oam[0] = (u8) sx;
    hx_oam[1] = (u8) (sy - 1);
    hx_oam[2] = 0;
    hx_oam[3] = OBJ_PRI2;
    hx_oam[4] = (u8) sx;
    hx_oam[5] = (u8) (sy + 15);
    hx_oam[6] = 32;
    hx_oam[7] = OBJ_PRI2;
}

int main(void) {
    u16 st, i;
    u32 src;

    hx_text_init();
    hx_text_print(1, 1, "LOADING");
    hx_text_screen_on();
    if (!hx_sig_ok) hx_fail("NO HX-422 CORE", 0);

    hx_wait_vblank();
    REG_INIDISP = 0x80;
    st = hx_map_load("town.hxm", MAP_BANK);
    if (st) { REG_INIDISP = 0x0F; hx_fail("TOWN.HXM", st); }
    st = hx_asset_load("hero.chr", HERO_PSRAM, (u32) FRAMES * FRAME_SIZE);
    if (st) { REG_INIDISP = 0x0F; hx_fail("HERO.CHR", st); }
    st = hx_load_cgram("hero.pal", 128);
    if (st) { REG_INIDISP = 0x0F; hx_fail("HERO.PAL", st); }

    /* every other sprite off the screen; the hero's two are large */
    for (i = 2; i < 128; i++) hx_oam[i * 4 + 1] = 240;
    hx_oam[512] = 0x0A;
    for (i = 513; i < 544; i++) hx_oam[i] = 0;

    mapw = (u16) (hx_map_size(0) << 4);
    maph = (u16) (hx_map_size(1) << 4);
    px = 976;
    py = 800;
    camera();
    hx_map_goto(camx, camy, camx, camy);
    hx_map_frame(camx, camy, camx, camy);
    hx_map_char(0, (u32) HERO_BANK << 16);
    hx_map_end();
    draw_hero();
    hx_wait_vblank();
    REG_INIDISP = 0x0F;

    oldframe = 0;
    for (;;) {
        held = hx_pad_held[0];
        nw = hx_pad_new[0];
        walk();
        camera();
        draw_hero();

        frame = (u16) (facing * 3 + (step == 1 ? 1 : step == 3 ? 2 : 0));
        if (!hx_map_frame(camx, camy, camx, camy)) {
            if (frame != oldframe) {
                oldframe = frame;
                src = (u32) HERO_BANK << 16;
                src += (u16) (frame * FRAME_SIZE);
                hx_map_char(0, src);
            }
            if (nw & HX_PAD_A) {
                cx = (u16) ((px + 8) >> 4);
                cy = (u16) ((py + 20) >> 4);
                c = hx_map_cell(HX_MAP_LAYER2, 0, 0);
                hx_map_set(HX_MAP_LAYER2, cx, cy, c);
            }
            hx_map_end();
        }
        hx_wait_vblank();
    }
    return 0;
}
