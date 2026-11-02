/* ============================================================
 *  win3 -- cart test of rooms: the camera's bounds, a room's table in the
 *  .hxm, small rooms staying centred, and what a room change costs.
 *
 *  Built on the maps template: copy its gfx folder here and add to
 *  gfx\maps\town\map.txt
 *
 *    room 52 40 30 24
 *    room 60 44 16 14
 *    room 58 46 10 8
 *    room 0 0 128 96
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
    HX_MAP_CAMERA(camx, camy, px, py);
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

#define ROOMS 4
static const u16 want[ROOMS][4] = {     /* the camera's least x, y and most x, y */
    { 832, 640, 1056, 800 },            /* bigger than the screen */
    { 960, 704, 960, 704 },             /* exactly a screen: it can't move */
    { 880, 688, 880, 688 },             /* smaller: centred */
    { 0, 0, 1792, 1312 },               /* the whole map */
};
static const u16 spawn[ROOMS][2] = {
    { 976, 800 }, { 1088, 816 }, { 1008, 800 }, { 976, 800 },
};

u16 row, total, room, bad;
u32 t0, t_goto;

static void line(const char *name, u16 n) {
    hx_text_print(1, row, name);
    if (n) { hx_text_print(20, row, "ERR "); hx_text_hex16(24, row, n); }
    else hx_text_print(20, row, "OK");
    total += n;
    row++;
}

static u16 limits(u16 l, u16 t, u16 r, u16 b) {
    u16 n;
    n = 0;
    if (hx_cam_l != l) n++;
    if (hx_cam_t != t) n++;
    if (hx_cam_r != r) n++;
    if (hx_cam_b != b) n++;
    return n;
}

static u16 room_checks(void) {
    u16 i, n;
    n = 0;
    for (i = 0; i < ROOMS; i++) {
        if (hx_map_room(i)) n += 16;
        n += limits(want[i][0], want[i][1], want[i][2], want[i][3]);
    }
    if (hx_map_room(ROOMS) == HX_OK) n += 256;
    return n;
}

static u16 cam_check(u16 x, u16 y, u16 wx, u16 wy) {
    u16 cx, cy;
    HX_MAP_CAMERA(cx, cy, x, y);
    return (u16) ((cx != wx) + (cy != wy));
}

static u16 camera_checks(void) {
    u16 n;
    hx_map_room(0);
    n = cam_check(0, 0, 832, 640);              /* held at the near corner */
    n += cam_check(960, 760, 832, 640);         /* the last place still held */
    n += cam_check(961, 761, 833, 641);
    n += cam_check(1000, 800, 872, 680);        /* free */
    n += cam_check(2000, 2000, 1056, 800);      /* held at the far corner */
    hx_map_room(2);
    n += cam_check(1000, 800, 880, 688);        /* a small room never moves */
    n += cam_check(0, 0, 880, 688);
    n += cam_check(2000, 2000, 880, 688);
    hx_map_bounds(0, 0, 160, 128);              /* small, at the map's corner */
    n = (u16) (n + limits(0, 0, 0, 0) * 16);
    hx_map_bounds(16, 16, 176, 144);
    n = (u16) (n + limits(0, 0, 0, 0) * 256);
    return n;
}

static void go_room(u16 n) {
    room = n;
    hx_map_room(room);
    px = spawn[room][0];
    py = spawn[room][1];
    hx_map_body(BODY_HERO, px, py);
    camera();
}

int main(void) {
    u16 st, n;
    u32 src;

    hx_text_init();
    if (hx_sig_ok) hx_text_shadow_on();
    hx_text_print(1, 1, "HX-422 ROOMS");
    hx_text_screen_on();
    if (!hx_sig_ok) hx_fail("NO HX-422 CORE", 0);
    st = hx_boot(0);
    if (st) hx_fail("BOOT FAILED", st);
    hx_wait_vblank();
    REG_INIDISP = 0x80;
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
    go_room(1);

    /* a room change is this, in forced blank */
    t0 = hx_ticks();
    hx_map_goto(camx, camy, camx, camy);
    t_goto = hx_ticks();
    t_goto -= t0;
    n = hx_map_rooms();
    bad = room_checks();
    st = camera_checks();

    hx_text_init();
    hx_text_shadow_on();
    hx_text_print(1, 1, "HX-422 ROOMS");
    row = 3;
    line("HOW MANY", (u16) (n != ROOMS));
    line("ROOM TABLE", bad);
    line("CAMERA", st);
    row++;
    hx_text_print(1, row, "GOTO US");
    hx_text_hex16(16, row, (u16) (t_goto >> 16));
    hx_text_hex16(20, row, (u16) t_goto);
    row += 2;
    hx_text_print(1, row, total ? "FAILED" : "ALL OK");
    row += 2;
    hx_text_print(1, row, "START: THE MAP. Y: THE NEXT ROOM");
    hx_text_screen_on();
    while (!(hx_pad_held[0] & HX_PAD_START)) hx_wait_vblank();
    hx_wait_vblank();
    hx_wait_vblank();

    REG_INIDISP = 0x80;
    st = hx_map_enter(MAP_BANK);
    if (st) hx_fail("ENTER", st);
    hx_map_body(BODY_HERO, 976, 800);
    hx_map_body(BODY_NPC, 1072, 620);
    hx_map_radius(BODY_HERO, 6);
    hx_map_radius(BODY_NPC, 6);
    hx_map_route(BODY_NPC, npc_route);
    go_room(0);

    hx_ae_init(OBSEL_VAL, HX_AE_OPT_NO_COLLIDE);
    hx_char_actor(SLOT_HERO, 0, ATTR_CHAR, 1, frames_at);
    hx_char_actor(SLOT_NPC, 1, ATTR_CHAR, 2, frames_at);
    lamp(1048, 860);
    HX_MAP_PLACE(BODY_HERO, SLOT_HERO);
    HX_MAP_PLACE(BODY_NPC, SLOT_NPC);
    HX_AE_CAM_X = camx;
    HX_AE_CAM_Y = camy;
    hx_ae_start();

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
        if (nw & HX_PAD_Y) {
            REG_INIDISP = 0x80;
            go_room((u16) ((room + 1) & 3));
            HX_MAP_PLACE(BODY_HERO, SLOT_HERO);
            HX_AE_CAM_X = camx;
            HX_AE_CAM_Y = camy;
            hx_map_goto(camx, camy, camx, camy);
            hx_map_frame(camx, camy, camx, camy);
            hx_map_end();
            hx_frame_end();
            hx_wait_vblank();
            REG_INIDISP = 0x0F;
            continue;
        }
        walk();
        wander();
        camera();

        HX_MAP_PLACE(BODY_HERO, SLOT_HERO);
        HX_MAP_PLACE(BODY_NPC, SLOT_NPC);
        HX_AE_CAM_X = camx;
        HX_AE_CAM_Y = camy;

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
