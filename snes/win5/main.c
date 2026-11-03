/* ============================================================
 *  win5 -- cart test of asset packs and tight packing: two zones of different
 *  sizes on one pack, a third on a pack of its own in the other VRAM layout,
 *  and all of it packed into one .hxa.
 *
 *  gfx is generated: run mk_gfx.py. See docs/bringup.md.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "hx_audio.h"
#include "hx_frame.h"
#include "hx_map.h"
#include "hx_area.h"

#define REG_INIDISP (*(volatile u8 *)0x002100)
#define REG_CGADD   (*(volatile u8 *)0x002121)
#define REG_CGDATA  (*(volatile u8 *)0x002122)

#define BODY_BANK  0xDC                 /* one bodies.tab for the game, below the window */
#define ZONES      3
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
    HX_MUST(hx_load_cgram("hero.pal", 128), "HERO.PAL");
    HX_MUST(hx_map_bodies_load("bodies.tab", BODY_BANK), "BODIES.TAB");
    HX_MUST(hx_load_vram("objects.pic", OBJ_CHR), "OBJECTS.PIC");
    HX_MUST(hx_load_cgram("objects.pal", 144), "OBJECTS.PAL");
    frames_at = hx_data_alloc((u32) FRM_BYTES * FRM_BLOCKS);
    if (!frames_at) hx_fail("NO ROOM FOR FRAMES", 0);
    HX_MUST(hx_data_load("objects.frm", 0UL, (u32) FRM_BYTES * FRM_BLOCKS, frames_at), "OBJECTS.FRM");
}

/* where things start in each zone: hero, NPC, lamp */
static const u16 start[ZONES][6] = {
    { 976, 800, 1072, 620, 1048, 860 },
    { 208, 288, 304, 108, 280, 348 },
    { 240, 200, 400, 160, 300, 240 },
};

u16 row, total, zone, ae_on;
u32 t0, t_load, t_first, t_again, hero;

static void line(const char *n, u16 e) {
    hx_text_print(1, row, n);
    if (e) { hx_text_print(20, row, "ERR "); hx_text_hex16(24, row, e); }
    else hx_text_print(20, row, "OK");
    total += e;
    row++;
}

static void time_line(const char *n, u32 t) {
    hx_text_print(1, row, n);
    hx_text_hex16(16, row, (u16) (t >> 16));
    hx_text_hex16(20, row, (u16) t);
    row++;
}

static u32 field(u16 n, u16 at) {
    return *(u32 *) (hx_zone_header(n) + at);
}

/* the tiles and tables are one copy for the pack, and another pack's aren't */
static u16 pack_check(void) {
    u16 n;
    n = 0;
    if (hx_area_zones() != ZONES) n += 256;
    if (field(0, 24) != field(1, 24)) n++;      /* tiles */
    if (field(0, 68) != field(1, 68)) n++;      /* collision tables */
    if (field(0, 16) != field(1, 16)) n++;      /* palette */
    if (field(0, 24) == field(2, 24)) n += 16;
    if (field(0, 68) == field(2, 68)) n += 16;
    if (field(0, 20) != field(1, 20)) n++;      /* metatile records */
    if (field(0, 20) == field(2, 20)) n += 16;
    if (field(0, 40) == field(1, 40)) n += 16;  /* the metatile maps are their own */
    return n;
}

/* a metatile map that isn't on a bank, and every pack's records on one: the
 * strips read the records by the low word alone */
static u16 tight_check(void) {
    u16 z, n;
    n = 1;
    for (z = 0; z < ZONES; z++) {
        if ((u16) field(z, 40)) n &= 2;
        if ((u16) field(z, 20)) n |= 2;
    }
    return n;
}

static u16 same_str(const char *a, const char *b) {
    u16 i;
    if (!a) return 0;
    for (i = 0; a[i] == b[i]; i++)
        if (!a[i]) return 1;
    return 0;
}

static u16 music_check(void) {
    u16 n;
    n = 0;
    if (!same_str(hx_zone_music(0, HX_MUSIC_BOSS), "boss.wav")) n++;
    if (!same_str(hx_zone_music(1, HX_MUSIC_MAP), "theme.wav")) n += 2;
    if (!same_str(hx_zone_music(2, HX_MUSIC_MAP), "harbor.wav")) n += 2;
    if (hx_zone_music(2, HX_MUSIC_BATTLE)) n += 16;
    return n;
}

/* The test's zones look alike, so each gets colours of its own, in CGRAM and not
 * in the file: north and streets share a palette. Streets are as drawn, north
 * swaps red and blue, harbor red and green past its liquids. Forced blank. */
static void zone_colours(void) {
    const u16 *pal;
    u32 at;
    u16 i, c;
    if (!zone) return;
    at = field(zone, 16);
    at += (u32) HX_AREA_BANK << 16;
    pal = (const u16 *) at;
    i = zone == 1 ? 1 : 16;
    REG_CGADD = (u8) i;
    for (; i < 128; i++) {
        c = pal[i];
        if (zone == 1) c = (u16) ((c & 0x03E0) | ((c & 0x1F) << 10) | ((c >> 10) & 0x1F));
        else c = (u16) ((c & 0x7C00) | ((c & 0x1F) << 5) | ((c >> 5) & 0x1F));
        REG_CGDATA = (u8) c;
        REG_CGDATA = (u8) (c >> 8);
    }
}

static void enter_zone(void) {
    px = start[zone][0];
    py = start[zone][1];
    mapw = (u16) (hx_map_size(0) << 4);
    maph = (u16) (hx_map_size(1) << 4);
    hx_map_body(BODY_HERO, px, py);
    hx_map_body(BODY_NPC, start[zone][2], start[zone][3]);
    hx_map_radius(BODY_HERO, 6);
    hx_map_radius(BODY_NPC, 6);
    if (!zone) hx_map_route(BODY_NPC, npc_route);
    camera();
    if (!ae_on) {
        hx_ae_init(OBSEL_VAL, HX_AE_OPT_NO_COLLIDE);
        hx_char_actor(SLOT_HERO, 0, ATTR_CHAR, 1, frames_at);
        hx_char_actor(SLOT_NPC, 1, ATTR_CHAR, 2, frames_at);
    }
    lamp(start[zone][4], start[zone][5]);
    HX_MAP_PLACE(BODY_HERO, SLOT_HERO);
    HX_MAP_PLACE(BODY_NPC, SLOT_NPC);
    HX_AE_CAM_X = camx;
    HX_AE_CAM_Y = camy;
    if (!ae_on) {
        ae_on = 1;
        hx_ae_start();
    }
    zone_colours();
    hx_map_goto(camx, camy, camx, camy);
    hx_map_frame(camx, camy, camx, camy);
    hx_map_char(0, hero);
    hx_map_char(1, hero);
    hx_map_end();
    hx_wait_vblank();
    REG_INIDISP = 0x0F;
}

static void next_zone(void) {
    u16 st;
    REG_INIDISP = 0x80;
    zone = (u16) ((zone + 1) % ZONES);
    st = hx_zone_enter(zone);
    if (st) hx_fail("ZONE", st);
    enter_zone();
}

int main(void) {
    u16 st, n, e1, e2, e3, e4;
    u32 src;

    hx_text_init();
    if (hx_sig_ok) hx_text_shadow_on();
    hx_text_print(1, 1, "HX-422 ASSET PACKS");
    hx_text_screen_on();
    if (!hx_sig_ok) hx_fail("NO HX-422 CORE", 0);
    st = hx_boot(0);
    if (st) hx_fail("BOOT FAILED", st);
    if (hx_core_rev < 51) hx_fail("NEEDS CORE REV 0.51", hx_core_rev);
    hx_wait_vblank();

    REG_INIDISP = 0x80;
    load();
    t0 = hx_ticks();
    st = hx_area_load("city.hxa");
    t_load = hx_ticks();
    t_load -= t0;
    if (st) hx_fail("CITY.HXA", st);
    hero = hx_area_file(0);
    e1 = pack_check();
    e2 = tight_check();
    e3 = music_check();

    t0 = hx_ticks();
    st = hx_zone_enter(1);
    t_first = hx_ticks();
    t_first -= t0;
    if (st) hx_fail("ZONE", st);
    e4 = (u16) (hx_map_rooms() != 2);
    if (hx_map_size(0) != 64) e4 += 2;
    if (hx_map_room(1)) e4 += 16;
    if (hx_cam_l != 128 || hx_cam_t != 64) e4 += 16;
    t0 = hx_ticks();
    st = hx_zone_enter(1);
    t_again = hx_ticks();
    t_again -= t0;
    if (st) hx_fail("ZONE", st);

    hx_text_init();
    hx_text_shadow_on();
    hx_text_print(1, 1, "HX-422 ASSET PACKS");
    row = 3;
    line("SHARED PACK", e1);
    line("TIGHT TILEMAPS", e2);
    line("MUSIC NAMES", e3);
    line("A ZONE'S ROOMS", e4);
    row++;
    time_line("LOAD US", t_load);
    time_line("FIRST ENTER US", t_first);
    time_line("NEXT ENTER US", t_again);
    row++;
    hx_text_print(1, row, total ? "FAILED" : "ALL OK");
    row += 2;
    hx_text_print(1, row, "START: THE MAP. X: THE NEXT ZONE");
    hx_text_screen_on();
    while (!(hx_pad_held[0] & HX_PAD_START)) hx_wait_vblank();
    hx_wait_vblank();
    hx_wait_vblank();

    REG_INIDISP = 0x80;
    zone = 0;
    st = hx_zone_enter(0);
    if (st) hx_fail("ZONE", st);
    enter_zone();

    for (;;) {
        hx_wait_vblank();               /* the list and the OAM went up together */
        hx_frame_begin();
        held = hx_pad_held[0];
        nw = hx_pad_new[0];
        if (nw & HX_PAD_X) {
            next_zone();
            hx_frame_end();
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
                src = hero;
                src += (u16) (frame * FRAME_SIZE);
                hx_map_char_now(0, src);
            }
            if (npc_frame != npc_old) {
                npc_old = npc_frame;
                src = hero;
                src += (u16) (npc_frame * FRAME_SIZE);
                hx_map_char(1, src);
            }
            if (nw & HX_PAD_A) {
                cx = (u16) (px >> 4);
                cy = (u16) (py >> 4);
                c = hx_map_meta(0, 0);          /* the corner's metatile: its ground, nothing solid */
                hx_map_set(cx, cy, c);
            }
            hx_map_end();
        }
        hx_frame_end();                 /* the engine draws for the next vblank */
    }
    return 0;
}
