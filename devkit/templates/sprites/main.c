/* ============================================================
 *  sprites -- pictures on the screen: a scrolling background and two
 *  sprites, from PNG files. Start here for anything with graphics.
 *
 *    hx-new mygame -From sprites
 *    hx-build mygame
 *
 *  gfx\bg\*.png       a background: 256x256, 16 colours, indexed.
 *                     The build makes <name>.pic (tiles), .pal, .map.
 *  gfx\sprites\*.png  a sprite sheet: 128 wide, 16 colours, indexed, cut
 *                     into 16x16 blocks. Colour 0 is see-through.
 *                     The build makes <name>.pic and .pal.
 *
 *  They end up next to the ROM on the card, and hx_load_vram and
 *  hx_load_cgram bring them in by name. Both need the screen off, so a
 *  game loads a scene's graphics, then turns the screen on.
 *
 *  What's on screen: mode 1, BG1 scrolling sideways on its own. The d-pad
 *  moves the ship (sprite 0) and a ball bounces by itself (sprite 1).
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "hx_audio.h"

#define REG(a)      (*(volatile u8 *)(a))
#define REG_INIDISP REG(0x002100)
#define REG_OBSEL   REG(0x002101)
#define REG_BGMODE  REG(0x002105)
#define REG_BG1SC   REG(0x002107)
#define REG_BG12NBA REG(0x00210B)
#define REG_BG1HOFS REG(0x00210D)
#define REG_BG1VOFS REG(0x00210E)
#define REG_TM      REG(0x00212C)

/* where things go in VRAM, as word addresses */
#define BG_MAP   0x0400         /* the map: 32x32, 2 KB */
#define BG_CHR   0x1000         /* the background's tiles */
#define OBJ_CHR  0x4000         /* the sprites' tiles */

/* the sheet's blocks, as tile numbers: 16x16 blocks are 2 tiles apart */
#define TILE_SHIP 0
#define TILE_BALL 2

#define OBJ_FRONT 0x30          /* attribute byte: priority 3, palette 0, no flip */

u16 ship_x, ship_y, ball_x, ball_y, scroll;
s16 ball_dx, ball_dy;
u16 held;

static void put_sprite(u16 n, u16 x, u16 y, u16 tile)
{
    hx_oam[n * 4] = (u8) x;
    hx_oam[n * 4 + 1] = (u8) y;
    hx_oam[n * 4 + 2] = (u8) tile;
    hx_oam[n * 4 + 3] = OBJ_FRONT;
}

static void load_scene(void)
{
    u16 st, i;
    st = hx_load_vram("bg.pic", BG_CHR);
    if (st) hx_fail("BG.PIC", st);
    st = hx_load_vram("bg.map", BG_MAP);
    if (st) hx_fail("BG.MAP", st);
    st = hx_load_cgram("bg.pal", 0);            /* BG palette 0 */
    if (st) hx_fail("BG.PAL", st);
    st = hx_load_vram("sprites.pic", OBJ_CHR);
    if (st) hx_fail("SPRITES.PIC", st);
    st = hx_load_cgram("sprites.pal", 128);     /* sprite palette 0 */
    if (st) hx_fail("SPRITES.PAL", st);

    /* every sprite off the screen, and all small (16x16 here) */
    for (i = 0; i < 128; i++) hx_oam[i * 4 + 1] = 240;
    for (i = 0; i < 32; i++) hx_oam[512 + i] = 0;
}

int main(void)
{
    if (!hx_sig_ok) hx_fail("NO HX-422 CORE", 0);

    /* the screen is off here: crt0 leaves forced blank on */
    REG_BGMODE = 1;
    REG_BG1SC = BG_MAP >> 8;                    /* 32x32 */
    REG_BG12NBA = BG_CHR >> 12;
    REG_OBSEL = (3 << 5) | (OBJ_CHR >> 13);     /* 16x16 small, 32x32 large */
    REG_BG1VOFS = 0xFF;                         /* -1: line 0 of the map is the top line */
    REG_BG1VOFS = 0x03;
    REG_TM = 0x11;                              /* BG1 and sprites */
    load_scene();

    ship_x = 64; ship_y = 112;
    ball_x = 180; ball_y = 40;
    ball_dx = 2; ball_dy = 1;
    put_sprite(0, ship_x, ship_y, TILE_SHIP);
    put_sprite(1, ball_x, ball_y, TILE_BALL);
    hx_wait_vblank();
    REG_INIDISP = 0x0F;                         /* the screen on, full brightness */

    for (;;) {
        hx_wait_vblank();       /* the handler has just uploaded hx_oam */

        /* still vblank: the PPU registers */
        scroll++;
        REG_BG1HOFS = (u8) scroll;
        REG_BG1HOFS = (u8) (scroll >> 8) & 3;

        /* the game */
        held = hx_pad_held[0];
        if ((held & HX_PAD_LEFT) && ship_x > 0) ship_x -= 2;
        if ((held & HX_PAD_RIGHT) && ship_x < 240) ship_x += 2;
        if ((held & HX_PAD_UP) && ship_y > 0) ship_y -= 2;
        if ((held & HX_PAD_DOWN) && ship_y < 208) ship_y += 2;

        ball_x += ball_dx;
        ball_y += ball_dy;
        if (ball_x < 2 || ball_x > 238) ball_dx = -ball_dx;
        if (ball_y < 2 || ball_y > 206) ball_dy = -ball_dy;

        /* drawing: into hx_oam, which goes up at the next vblank */
        put_sprite(0, ship_x, ship_y, TILE_SHIP);
        put_sprite(1, ball_x, ball_y, TILE_BALL);
    }
    return 0;
}
