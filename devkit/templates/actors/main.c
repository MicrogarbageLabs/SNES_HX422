/* ============================================================
 *  actors -- the actor engine: forty sprites sorted, drawn and collided
 *  by the FPGA, with almost no 65816 time. For a few sprites, the sprites
 *  template's hx_oam is simpler. For a crowd, start here.
 *
 *    hx-new mygame -From actors
 *    hx-build mygame
 *
 *  gfx\actors\*.png  a sheet: 128 wide, 16 colours, indexed, cut into 16x16
 *                    blocks. Colour 0 is see-through. The build makes
 *                    <name>.pic, .pal and <name>.frm, one 40-byte frame
 *                    for each block: the block's opaque pixels are its
 *                    collision mask, and its bottom edge is on the actor's
 *                    y, so an actor stands on its y.
 *
 *  The .frm goes on the cart's second bus, where the engine reads it. An
 *  actor shows block n by pointing frame at frames + n * FRM_BYTES.
 *
 *  What's on screen: the d-pad moves the ship and the balls bounce. The
 *  lower one is on the screen, the further in front it's drawn. A ball the
 *  ship touches turns red, pixel for pixel. CONTACTS counts the touches.
 *  The collider is a core build option (build-fpga -Collide, core rev 0.52):
 *  the default core leaves it out, and the screen says so.
 *
 *  docs\actor-engine.md has the rest: layers, flicker, sort modes, cameras.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "hx_audio.h"
#include "build_id.h"

#define REG_OBSEL  (*(volatile u8 *)0x002101)
#define REG_TM     (*(volatile u8 *)0x00212C)

#define OBJ_CHR    0x4000       /* the sprites' tiles, as a VRAM word address */
#define OBSEL_VAL  0x02         /* 8x8 small, 16x16 large, tiles at $4000 */

#define FRM_FILE   "actors.frm"
#define FRM_BYTES  40           /* each block's frame */
#define FRM_BLOCKS 8            /* the sheet's blocks */

/* the sheet's blocks. 16x16 blocks are 2 tiles apart */
#define BLOCK_SHIP 0
#define BLOCK_BALL 1
#define BLOCK_HIT  2
#define TILE(b)    ((b) * 2)

#define PLAYER     0            /* slot 0; the balls are slots 1 to N_BALLS */
#define N_BALLS    40

/* what each actor is, and what it collides with: bits of layers */
#define LAYER_SHIP 0
#define LAYER_BALL 1
#define HITS_SHIP  0x01
#define HITS_BALL  0x02

/* where feet may go */
#define X_MIN 8
#define X_MAX 247
#define Y_MIN 40
#define Y_MAX 223

s16 ball_x[N_BALLS + 1], ball_y[N_BALLS + 1], ball_dx[N_BALLS + 1], ball_dy[N_BALLS + 1];
s16 ship_x, ship_y;
u32 frames, frame_at;
u16 i, held, contacts, fb;

static void load_sheet(void)
{
    u16 st;
    st = hx_load_vram("actors.pic", OBJ_CHR);
    if (st) hx_fail("ACTORS.PIC", st);
    st = hx_load_cgram("actors.pal", 128);      /* sprite palette 0 */
    if (st) hx_fail("ACTORS.PAL", st);

    frames = hx_data_alloc((u32) FRM_BYTES * FRM_BLOCKS);
    if (!frames) hx_fail("NO ROOM FOR FRAMES", 0);
    st = hx_data_load(FRM_FILE, 0UL, (u32) FRM_BYTES * FRM_BLOCKS, frames);
    if (st) hx_fail("ACTORS.FRM", st);
}

static void actors_setup(void)
{
    hx_ae_init(OBSEL_VAL, 0);

    ship_x = 128;
    ship_y = 128;
    frame_at = frames + (u32) BLOCK_SHIP * FRM_BYTES;
    hx_actor_mask(PLAYER, frame_at);
    hx_act[PLAYER].x = ship_x;
    hx_act[PLAYER].y = ship_y;
    hx_act[PLAYER].flags = HX_AE_F_ACTIVE | 1;  /* draw group 1: sorted with the balls */
    hx_act[PLAYER].layer = LAYER_SHIP;
    hx_act[PLAYER].mask = HITS_BALL;
    hx_act[PLAYER].tile = TILE(BLOCK_SHIP);
    hx_act[PLAYER].attr = 0x30;                 /* priority 3, palette 0 */
    hx_act[PLAYER].size = 1;                    /* large: 16x16 */

    frame_at = frames + (u32) BLOCK_BALL * FRM_BYTES;
    for (i = 1; i <= N_BALLS; i++) {
        ball_x[i] = 12 + i * 5;
        ball_y[i] = Y_MIN + ((i * 37) & 127);
        ball_dx[i] = (i & 1) ? 1 : -1;
        ball_dy[i] = (i & 2) ? 1 : -1;
        hx_actor_mask(i, frame_at);
        hx_act[i].x = ball_x[i];
        hx_act[i].y = ball_y[i];
        hx_act[i].flags = HX_AE_F_ACTIVE | 1;
        hx_act[i].layer = LAYER_BALL;
        hx_act[i].mask = HITS_SHIP;
        hx_act[i].tile = TILE(BLOCK_BALL);
        hx_act[i].attr = 0x30;
        hx_act[i].size = 1;
    }
}

/* last frame's results: hx_frame_begin latched them. A byte per slot from
 * offset 8 says what touched it */
static void read_results(void)
{
    contacts = HX_AE_RES[2] | (HX_AE_RES[3] << 8);
    for (i = 1; i <= N_BALLS; i++)
        hx_act[i].tile = HX_AE_RES[8 + i] ? TILE(BLOCK_HIT) : TILE(BLOCK_BALL);
}

static void move_ship(void)
{
    held = hx_pad_held[0];
    if ((held & HX_PAD_LEFT) && ship_x > X_MIN) ship_x -= 2;
    if ((held & HX_PAD_RIGHT) && ship_x < X_MAX) ship_x += 2;
    if ((held & HX_PAD_UP) && ship_y > Y_MIN) ship_y -= 2;
    if ((held & HX_PAD_DOWN) && ship_y < Y_MAX) ship_y += 2;
    hx_act[PLAYER].x = ship_x;
    hx_act[PLAYER].y = ship_y;
}

static void move_balls(void)
{
    for (i = 1; i <= N_BALLS; i++) {
        ball_x[i] += ball_dx[i];
        ball_y[i] += ball_dy[i];
        if (ball_x[i] <= X_MIN || ball_x[i] >= X_MAX) ball_dx[i] = -ball_dx[i];
        if (ball_y[i] <= Y_MIN || ball_y[i] >= Y_MAX) ball_dy[i] = -ball_dy[i];
        hx_act[i].x = ball_x[i];
        hx_act[i].y = ball_y[i];
    }
}

int main(void)
{
    u16 st, n;

    hx_text_init();
    if (hx_sig_ok) hx_text_shadow_on();
    hx_text_print(2, 1, "ACTORS");
    hx_text_print(22, 1, HX_BUILD);
    if (!hx_sig_ok) hx_fail("NO HX-422 CORE", 0);

    st = hx_boot(0);
    if (st) hx_fail("BOOT FAILED", st);

    /* the screen is still off: the graphics first */
    load_sheet();
    REG_OBSEL = OBSEL_VAL;
    hx_text_print(2, 3, "CONTACTS");
    if (!(HX_AE_STATUS & HX_AE_HAS_COLLIDE)) hx_text_print(2, 5, "NO COLLIDER IN THIS CORE");
    hx_text_screen_on();
    REG_TM = 0x11;                              /* the text and sprites */

    /* The first frame, and only then the engine's OAM: until OAM READY
     * it has nothing to show */
    actors_setup();
    hx_frame_end();
    for (n = 0; n < 30 && !(HX_AE_STATUS & HX_AE_OAM_READY); n++) hx_wait_vblank();
    if (!(HX_AE_STATUS & HX_AE_OAM_READY)) hx_fail("ENGINE NEVER READY", HX_AE_STATUS);
    hx_ae_oam(1);

    for (;;) {
        hx_wait_vblank();               /* the vblank put up last frame's OAM */
        fb = hx_frame_begin();
        if (fb & HX_FB_RESULTS) read_results();
        move_ship();
        move_balls();
        hx_text_hex16(12, 3, contacts);
        hx_frame_end();                 /* GO: the engine sorts, draws and collides */
    }
    return 0;
}
