/* ============================================================
 *  maps -- an overhead town: two scrolling layers of 16x16 tiles sharing a
 *  tileset, animated water and torches, and 16x24 characters whose frames
 *  stream to VRAM as they change. Start here for an RPG.
 *
 *    hx-new mygame -From maps
 *    hx-build mygame
 *
 *  gfx\maps\town\     bg1.png over the characters, bg2.png under them, and
 *                     map.txt for animations, shapes and attributes
 *                     (docs\map-format.md). The build makes town.hxm.
 *  gfx\chars\*.png    16x24 frames. The build makes hero.chr and hero.pal.
 *  gfx\actors\*.png   the lamp post: resident sprites, for the actor engine.
 *
 *  The d-pad walks. Water, walls and round things stop him, and a curve
 *  steers him around it: walk into a boulder off centre, along the pond's
 *  corners or into the yard's. Trees keep their canopy over him on bg1.
 *  The lamp post is two actors, so the depth sort draws him behind it from
 *  the north and in front of it from the south. Someone walks a route nearby:
 *  stand in their way and they wait, then carry on when the way is clear.
 *  He slides around them as he does a stump, the same frame they touch.
 *
 *  B held runs through everything. A swaps the tile under him for the one
 *  at the map's corner, to show a map can change.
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
#define OBJ_CHR    0x6400               /* resident sprites, past the streamed rows */
#define OBJ_TILE   64
#define FRM_BYTES  40
#define FRM_BLOCKS 2

#define BODY_HERO  0
#define BODY_NPC   1

#define SLOT_HERO  0                    /* a character is two slots */
#define SLOT_NPC   2
#define SLOT_LAMP  4

#define ATTR_CHAR  0x20                 /* priority 2, sprite palette 0 */
#define ATTR_LAMP  0x22                 /* priority 2, sprite palette 1 */

u16 camx, camy, mapw, maph, px, py;     /* in pixels */
u16 facing, step, tick, moved, frame, oldframe;
u16 npc_frame, npc_old, npc_step, npc_tick;

/* the NPC's walk: tags are the facing, as the hero's */
static const hx_route npc_route[] = {
    { HX_PX(1), 0, 80, 2 },
    { 0, HX_PX(-1), 60, 1 },
    { HX_PX(-1), 0, 80, 3 },
    { 0, HX_PX(1), 60, 0 },
    { 0, 0, 0, 0 }
};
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
        px = hx_map_x(BODY_HERO);
        py = hx_map_y(BODY_HERO);
        if (vx > 0 && px < mapw - 16) px += 6;
        if (vx < 0 && px >= 16) px -= 6;
        if (vy > 0 && py < maph - 8) py += 6;
        if (vy < 0 && py >= 24) py -= 6;
        hx_map_body(BODY_HERO, px, py);
    } else hx_map_move(BODY_HERO, vx, vy);

    if (moved) {
        if (++tick >= WALK_RATE) { tick = 0; step = (u16) ((step + 1) & 3); }
    } else step = 0;
    px = hx_map_x(BODY_HERO);
    py = hx_map_y(BODY_HERO);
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

/* a character: the upper piece and the lower, on the same feet */
static void character(u16 slot, u16 tile, u16 group) {
    u16 i;
    for (i = 0; i < 2; i++) {
        hx_actor_mask((u16) (slot + i), frames_at);
        hx_act[slot + i].flags = HX_AE_F_ACTIVE | 1;
        hx_act[slot + i].tile = (u8) (tile + i * 32);
        hx_act[slot + i].attr = ATTR_CHAR;
        hx_act[slot + i].size = (u8) (1 | (group << 1));    /* large, one flicker group */
    }
    hx_act[slot].z = 8;
    hx_act[slot + 1].z = -8;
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

static void cameras(void) {
    HX_AE_CAM_X = camx;
    HX_AE_CAM_Y = camy;
}

static void load(void) {
    u16 st;
    REG_INIDISP = 0x80;
    st = hx_map_load("town.hxm", MAP_BANK);
    if (st) { REG_INIDISP = 0x0F; hx_fail("TOWN.HXM", st); }
    st = hx_asset_load("hero.chr", HERO_PSRAM, (u32) FRAMES * FRAME_SIZE);
    if (st) { REG_INIDISP = 0x0F; hx_fail("HERO.CHR", st); }
    st = hx_load_cgram("hero.pal", 128);
    if (st) { REG_INIDISP = 0x0F; hx_fail("HERO.PAL", st); }
    st = hx_map_bodies_load("bodies.tab", BODY_BANK);
    if (st) { REG_INIDISP = 0x0F; hx_fail("BODIES.TAB", st); }
    st = hx_load_vram("objects.pic", OBJ_CHR);
    if (st) { REG_INIDISP = 0x0F; hx_fail("OBJECTS.PIC", st); }
    st = hx_load_cgram("objects.pal", 144);
    if (st) { REG_INIDISP = 0x0F; hx_fail("OBJECTS.PAL", st); }
    frames_at = hx_data_alloc((u32) FRM_BYTES * FRM_BLOCKS);
    if (!frames_at) { REG_INIDISP = 0x0F; hx_fail("NO ROOM FOR FRAMES", 0); }
    st = hx_data_load("objects.frm", 0UL, (u32) FRM_BYTES * FRM_BLOCKS, frames_at);
    if (st) { REG_INIDISP = 0x0F; hx_fail("OBJECTS.FRM", st); }
}

int main(void) {
    u16 st, n;
    u32 src;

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
    hx_map_body(BODY_HERO, 976, 800);
    hx_map_body(BODY_NPC, 1072, 620);
    hx_map_radius(BODY_HERO, 6);        /* the footprint's half width */
    hx_map_radius(BODY_NPC, 6);
    px = 976;
    py = 800;
    hx_map_route(BODY_NPC, npc_route);
    camera();

    hx_ae_init(OBSEL_VAL, HX_AE_OPT_NO_COLLIDE);
    character(SLOT_HERO, 0, 1);
    character(SLOT_NPC, 2, 2);
    lamp(1048, 860);
    hx_map_place(BODY_HERO, SLOT_HERO);
    hx_map_place(BODY_NPC, SLOT_NPC);
    cameras();
    hx_frame_end();
    for (n = 0; n < 30 && !(HX_AE_STATUS & HX_AE_OAM_READY); n++) hx_wait_vblank();
    if (!(HX_AE_STATUS & HX_AE_OAM_READY)) { REG_INIDISP = 0x0F; hx_fail("ENGINE NEVER READY", HX_AE_STATUS); }
    hx_ae_oam(1);

    hx_map_goto(camx, camy, camx, camy);
    hx_map_frame(camx, camy, camx, camy);
    hx_map_char(0, (u32) HERO_BANK << 16);
    hx_map_char(1, (u32) HERO_BANK << 16);
    hx_map_end();
    hx_wait_vblank();
    REG_INIDISP = 0x0F;

    for (;;) {
        hx_wait_vblank();               /* the list and the OAM went up together */
        hx_frame_begin();
        held = hx_pad_held[0];
        nw = hx_pad_new[0];
        walk();
        wander();
        camera();

        hx_map_place(BODY_HERO, SLOT_HERO);
        hx_map_place(BODY_NPC, SLOT_NPC);
        cameras();

        frame = (u16) (facing * 3 + (step == 1 ? 1 : step == 3 ? 2 : 0));
        if (!hx_map_frame(camx, camy, camx, camy)) {
            if (frame != oldframe) {
                oldframe = frame;
                src = (u32) HERO_BANK << 16;
                src += (u16) (frame * FRAME_SIZE);
                hx_map_char_now(0, src);
            }
            if (npc_frame != npc_old) {
                npc_old = npc_frame;
                src = (u32) HERO_BANK << 16;
                src += (u16) (npc_frame * FRAME_SIZE);
                hx_map_char(1, src);
            }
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
