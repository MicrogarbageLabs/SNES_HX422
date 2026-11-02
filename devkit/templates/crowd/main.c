/* ============================================================
 *  crowd -- 16 different characters, all changing in the same frame. One
 *  vblank has room for 8, so frames go to a page that can't be seen, over as
 *  many vblanks as it takes, then one flip shows them all. The town is the
 *  maps template's.
 *
 *    hx-new mygame -From crowd
 *    hx-build mygame
 *
 *  gfx\maps\town\     as the maps template.
 *  gfx\chars\*.png    16x24 frames. The build makes hero.chr and hero.pal.
 *  gfx\actors\*.png   the lamp post, in sprite bank 1: pages fill bank 0.
 *
 *  The d-pad walks, and 14 characters march on the spot, each on its own frames,
 *  in step. R changes them from 15 flips a second to 30. The hero and the
 *  NPC are on the pages too, so they change on a flip like everyone else.
 *
 *  The crowd has no bodies, so it collides with nothing. Give one a body as
 *  the NPC has, up to 16 in all, if it needs to.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "hx_audio.h"
#include "hx_frame.h"
#include "hx_map.h"

#define REG_INIDISP (*(volatile u8 *)0x002100)

#define MAP_BANK   0xD0                 /* a .hxm loads at a 64 KB boundary */
#define HERO_BANK  0xF0                 /* the characters' frames */
#define BODY_BANK  0xEE                 /* bodies.tab, on a bank, and the bank after it */
#define HERO_PSRAM ((u32) (HERO_BANK - 0xC0) << 16)
#define FRAMES     12
#define FRAME_SIZE 192
#define WALK_RATE  8                    /* vblanks on each frame of a step */

#define OBSEL_VAL  0x03                 /* 8x8 and 16x16, at $6000: hx_map_load's */
#define OBJ_CHR    0x7000               /* resident sprites: bank 1, as pages take all of bank 0 */
#define OBJ_TILE   0
#define FRM_BYTES  40
#define FRM_BLOCKS 2

#define BODY_HERO  0
#define BODY_NPC   1

#define SLOT_HERO  0                    /* a character is two slots */
#define SLOT_NPC   2
#define SLOT_CROWD 4
#define CROWD      14                   /* characters 2-15 */
#define PAGED      (SLOT_CROWD + CROWD * 2)     /* the flip moves slots 0 to here */
#define SLOT_LAMP  PAGED

#define ATTR_CHAR  0x20                 /* priority 2, sprite palette 0 */
#define ATTR_LAMP  0x23                 /* priority 2, sprite palette 1, bank 1 */

u16 camx, camy, mapw, maph, px, py;     /* in pixels */
u16 facing, step, tick, moved, frame;
u16 npc_frame, npc_step, npc_tick;
u16 fast, flips, beat;

/* the NPC's walk: tags are the facing, as the hero's */
static const hx_route npc_route[] = {
    { HX_PX(1), 0, 80, 2 },
    { 0, HX_PX(-1), 60, 1 },
    { HX_PX(-1), 0, 80, 3 },
    { 0, HX_PX(1), 60, 0 },
    { 0, 0, 0, 0 }
};
static const u8 pace[4] = { 0, 1, 0, 2 };   /* a walk's frames */
u16 held, nw, cx, cy, c;
u32 frames_at;

static void walk(void) {
    s16 vx, vy;

    vx = 0;
    vy = 0;
    moved = 0;
    if (held & HX_PAD_LEFT) { vx = HX_PX(-2); facing = 3; moved = 1; }
    else if (held & HX_PAD_RIGHT) { vx = HX_PX(2); facing = 2; moved = 1; }
    if (held & HX_PAD_UP) { vy = HX_PX(-2); facing = 1; moved = 1; }
    else if (held & HX_PAD_DOWN) { vy = HX_PX(2); facing = 0; moved = 1; }
    /* A diagonal stays at 2 pixels on each axis, a little faster than walking
     * straight. The screen scrolls in whole pixels, so 1.4 a frame would come
     * out as 1, 1, 2, 1, 1, 2 and the map would shudder: while the camera
     * follows him, keep steady speeds whole. Subpixels are for what isn't
     * steady: speeding up, slowing down, slopes. */

    if (held & HX_PAD_B) {              /* running through everything */
        px = HX_MAP_X(BODY_HERO);
        py = HX_MAP_Y(BODY_HERO);
        if (vx > 0 && px < mapw - 16) px += 6;
        if (vx < 0 && px >= 16) px -= 6;
        if (vy > 0 && py < maph - 8) py += 6;
        if (vy < 0 && py >= 24) py -= 6;
        hx_map_body(BODY_HERO, px, py);
    } else hx_map_move(BODY_HERO, vx, vy);

    if (moved) {
        if (++tick >= WALK_RATE) { tick = 0; step = (u16) ((step + 1) & 3); }
    } else step = 0;
    px = HX_MAP_X(BODY_HERO);
    py = HX_MAP_Y(BODY_HERO);
}

/* along its route: it waits if someone's in the way, and carries on */
static void wander(void) {
    u16 t;
    t = hx_map_route_step(BODY_NPC);
    if (!t) return;                     /* waiting: it keeps the frame it's on */
    if (++npc_tick >= WALK_RATE) { npc_tick = 0; npc_step ^= 1; }
    npc_frame = (u16) ((t - 1) * 3 + npc_step);
}

/* from his whole-pixel position, so the hero and map round together */
static void camera(void) {
    camx = 0;
    camy = 0;
    if (px > 128) camx = (u16) (px - 128);
    if (py > 120) camy = (u16) (py - 120);
    if (camx > mapw - 256) camx = (u16) (mapw - 256);
    if (camy > maph - 224) camy = (u16) (maph - 224);
}

/* two rows, facing every way */
static void crowd(void) {
    u16 n, s, x, y;
    for (n = 0; n < CROWD; n++) {
        s = (u16) (SLOT_CROWD + n * 2);
        hx_char_actor(s, (u16) (n + 2), ATTR_CHAR, (u16) (20 + n), frames_at);
        x = (u16) (880 + (n & 6) * 14 + (n & 1) * 8);
        y = (u16) (740 + (n >> 3) * 40 + (n & 1) * 20);
        HX_CHAR_AT(s, x, y);
    }
}

/* Once a flip: everyone's next frame, to the hidden page, however many vblanks
 * that takes. A character that hasn't changed can be left out */
static void new_frames(void) {
    u16 n, p;
    u32 src;
    if (hx_map_flip_waiting()) return;
    flips++;
    beat = (u16) (fast ? flips : flips >> 1);
    p = pace[beat & 3];
    src = (u32) HERO_BANK << 16;
    hx_map_page_char(0, src + (u16) (frame * FRAME_SIZE));
    hx_map_page_char(1, src + (u16) (npc_frame * FRAME_SIZE));
    for (n = 0; n < CROWD; n++)
        hx_map_page_char((u16) (n + 2), src + (u16) (((n & 3) * 3 + p) * FRAME_SIZE));
    hx_map_flip(0, PAGED);
}

static void lamp(u16 x, u16 y) {
    u16 i;
    for (i = 0; i < 2; i++) {
        hx_actor_mask((u16) (SLOT_LAMP + i), frames_at);
        hx_act[SLOT_LAMP + i].x = (s16) x;
        hx_act[SLOT_LAMP + i].y = (s16) y;
        hx_act[SLOT_LAMP + i].flags = HX_AE_F_ACTIVE | 1;
        hx_act[SLOT_LAMP + i].tile = (u8) (OBJ_TILE + i * 2);
        hx_act[SLOT_LAMP + i].attr = ATTR_LAMP;
        hx_act[SLOT_LAMP + i].size = (u8) (1 | (3 << 1));
    }
    hx_act[SLOT_LAMP].z = 16;
}

static void load(void) {
    u16 st;
    REG_INIDISP = 0x80;
    HX_MUST(hx_map_load("town.hxm", MAP_BANK), "TOWN.HXM");
    HX_MUST(hx_asset_load("hero.chr", HERO_PSRAM, (u32) FRAMES * FRAME_SIZE), "HERO.CHR");
    HX_MUST(hx_load_cgram("hero.pal", 128), "HERO.PAL");
    HX_MUST(hx_map_bodies_load("bodies.tab", BODY_BANK), "BODIES.TAB");
    HX_MUST(hx_load_vram("objects.pic", OBJ_CHR), "OBJECTS.PIC");
    HX_MUST(hx_load_cgram("objects.pal", 144), "OBJECTS.PAL");
    frames_at = hx_data_alloc((u32) FRM_BYTES * FRM_BLOCKS);
    if (!frames_at) hx_fail("NO ROOM FOR FRAMES", 0);
    HX_MUST(hx_data_load("objects.frm", 0UL, (u32) FRM_BYTES * FRM_BLOCKS, frames_at), "OBJECTS.FRM");
}

int main(void) {
    u16 st, n;

    hx_text_init();
    hx_text_print(1, 1, "LOADING");
    hx_text_screen_on();
    if (!hx_sig_ok) hx_fail("NO HX-422 CORE", 0);
    st = hx_boot(0);
    if (st) hx_fail("BOOT FAILED", st);
    hx_wait_vblank();
    load();

    mapw = (u16) (hx_map_size(0) << 4);
    maph = (u16) (hx_map_size(1) << 4);
    hx_map_pages(4);                    /* a flip every 4 frames, at most */
    hx_map_body(BODY_HERO, 976, 800);
    hx_map_body(BODY_NPC, 1072, 620);
    hx_map_radius(BODY_HERO, 6);        /* the footprint's half width */
    hx_map_radius(BODY_NPC, 6);
    px = 976;
    py = 800;
    hx_map_route(BODY_NPC, npc_route);
    camera();

    hx_ae_init(OBSEL_VAL, HX_AE_OPT_NO_COLLIDE);
    hx_char_actor(SLOT_HERO, 0, ATTR_CHAR, 1, frames_at);
    hx_char_actor(SLOT_NPC, 1, ATTR_CHAR, 2, frames_at);
    crowd();
    lamp(1048, 860);
    HX_MAP_PLACE(BODY_HERO, SLOT_HERO);
    HX_MAP_PLACE(BODY_NPC, SLOT_NPC);
    HX_AE_CAM_X = camx;
    HX_AE_CAM_Y = camy;
    hx_ae_start();

    hx_map_goto(camx, camy, camx, camy);
    do {                                /* the first page, before the screen comes on */
        if (!hx_map_frame(camx, camy, camx, camy)) {
            new_frames();
            hx_map_end();
        }
        hx_frame_end();
        hx_wait_vblank();
    } while (hx_map_flip_waiting());
    REG_INIDISP = 0x0F;

    for (;;) {
        hx_wait_vblank();               /* the list and the OAM went up together */
        hx_frame_begin();
        held = hx_pad_held[0];
        nw = hx_pad_new[0];
        walk();
        wander();
        camera();

        HX_MAP_PLACE(BODY_HERO, SLOT_HERO);
        HX_MAP_PLACE(BODY_NPC, SLOT_NPC);
        HX_AE_CAM_X = camx;
        HX_AE_CAM_Y = camy;

        frame = (u16) (facing * 3 + (step == 1 ? 1 : step == 3 ? 2 : 0));
        if (!hx_map_frame(camx, camy, camx, camy)) {
            if (nw & HX_PAD_R) {
                fast ^= 1;
                hx_map_pages(fast ? 2 : 4);
            }
            new_frames();
            if (nw & HX_PAD_A) {
                cx = (u16) (px >> 4);
                cy = (u16) (py >> 4);
                c = hx_map_cell(HX_MAP_LAYER2, 0, 0);
                hx_map_set(HX_MAP_LAYER2, cx, cy, c);
                hx_map_shape(cx, cy, 0);    /* and nothing solid there now */
            }
            hx_map_end();
        }
        hx_frame_end();                 /* the engine draws for the next vblank */
    }
    return 0;
}
