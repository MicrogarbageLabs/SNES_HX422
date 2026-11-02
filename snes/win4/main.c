/* ============================================================
 *  win4 -- cart test of areas: .hxa files, the LRU over the five windows,
 *  pinning, a zone's music and files, and playing zones from an area.
 *
 *  gfx and assets are generated: see docs/bringup.md.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "hx_audio.h"
#include "hx_frame.h"
#include "hx_map.h"
#include "hx_area.h"

#define REG_INIDISP (*(volatile u8 *)0x002100)

#define BODY_BANK  0xDC                 /* one bodies.tab for the game, below the window */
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

static const char *const name[7] = {
    "", "a1.hxa", "a2.hxa", "a3.hxa", "a4.hxa", "a5.hxa", "a6.hxa",
};

u16 row, total, zone, bad, ae_on;
u32 t0, t_switch, t_load, t_enter, hero;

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

/* selected area i is really that file */
static u16 marked(u16 i) {
    const u8 *p;
    p = (const u8 *) hx_area_file(0);
    return (u16) (*p != 0x40 + i);
}

static u16 same_str(const char *a, const char *b) {
    u16 i;
    if (!a) return 0;
    for (i = 0; a[i] == b[i]; i++)
        if (!a[i]) return 1;
    return 0;
}

static u16 fill_check(void) {
    u16 i, n, seen;
    n = 0;
    seen = 0;
    for (i = 1; i <= 5; i++) {
        if (hx_area_load(name[i])) n += 16;
        n += marked(i);
        seen |= (u16) (1 << hx_area_window());
    }
    if (seen != 0xF2) n += 256;         /* windows 1, 4, 5, 6, 7 */
    for (i = 1; i <= 5; i++) if (!hx_area_cached(name[i])) n += 256;
    return n;
}

static u16 lru_check(void) {
    u16 n;
    n = 0;
    t0 = hx_ticks();
    if (hx_area_load(name[2])) n += 16; /* the oldest is now a1 */
    t_switch = hx_ticks();
    t_switch -= t0;
    n += marked(2);
    if (hx_area_pin(name[1])) n += 16;  /* so a3 goes, not a1 */
    n += marked(1);
    if (hx_area_load(name[6])) n += 16;
    n += marked(6);
    if (!hx_area_cached(name[1])) n += 256;
    if (!hx_area_cached(name[2])) n += 256;
    if (hx_area_cached(name[3])) n += 256;
    if (!hx_area_cached(name[4])) n += 256;
    if (!hx_area_cached(name[5])) n += 256;
    if (!hx_area_cached(name[6])) n += 256;
    return n;
}

static u16 pin_check(void) {
    u16 n;
    n = 0;
    hx_area_pin(name[2]);
    hx_area_pin(name[4]);
    hx_area_pin(name[5]);
    hx_area_pin(name[6]);               /* all five, and a6 selected */
    if (hx_area_load(name[3]) != HX_ST_RANGE) n += 16;
    n += marked(6);
    hx_area_unpin(name[2]);
    hx_area_unpin(name[4]);
    hx_area_unpin(name[5]);
    hx_area_unpin(name[6]);
    return n;
}

static u16 fail_check(void) {
    u16 n;
    n = 0;
    if (hx_area_load("nope.hxa") == HX_OK) n += 16;
    n += marked(6);                     /* still a6 */
    if (hx_area_cached("nope.hxa")) n += 256;
    hx_area_unpin(name[1]);
    return n;
}

static u16 city_check(void) {
    u16 n;
    n = 0;
    if (hx_area_zones() != 2) n++;
    if (!same_str(hx_zone_music(0, HX_MUSIC_MAP), "theme.wav")) n += 2;
    if (!same_str(hx_zone_music(0, HX_MUSIC_BATTLE), "battle.wav")) n += 2;
    if (!same_str(hx_zone_music(0, HX_MUSIC_MIDBOSS), "midboss.wav")) n += 2;
    if (!same_str(hx_zone_music(0, HX_MUSIC_BOSS), "boss.wav")) n += 2;
    if (!same_str(hx_zone_music(1, HX_MUSIC_MAP), "theme.wav")) n += 16;
    if (hx_zone_music(1, HX_MUSIC_BATTLE)) n += 16;
    if (hx_area_files() != 1) n += 256;
    if (hx_area_file_len(0) != 2304UL) n += 256;
    return n;
}

/* zone 1 gets red and blue swapped, in the window: each keeps its own map */
static void tint(void) {
    u16 *pal;
    u16 i, c;
    u32 base, at;
    base = (u32) hx_zone_bank(1) << 16;
    at = *(u32 *) (base + 16);
    at += base;
    pal = (u16 *) at;
    for (i = 0; i < 128; i++) {
        c = pal[i];
        pal[i] = (u16) ((c & 0x03E0) | ((c & 0x1F) << 10) | ((c >> 10) & 0x1F));
    }
}

static void enter_zone(void) {
    hx_map_body(BODY_HERO, 976, 800);
    hx_map_body(BODY_NPC, 1072, 620);
    hx_map_radius(BODY_HERO, 6);
    hx_map_radius(BODY_NPC, 6);
    px = 976;
    py = 800;
    hx_map_route(BODY_NPC, npc_route);
    camera();
    if (!ae_on) {
        hx_ae_init(OBSEL_VAL, HX_AE_OPT_NO_COLLIDE);
        hx_char_actor(SLOT_HERO, 0, ATTR_CHAR, 1, frames_at);
        hx_char_actor(SLOT_NPC, 1, ATTR_CHAR, 2, frames_at);
        lamp(1048, 860);
    }
    HX_MAP_PLACE(BODY_HERO, SLOT_HERO);
    HX_MAP_PLACE(BODY_NPC, SLOT_NPC);
    HX_AE_CAM_X = camx;
    HX_AE_CAM_Y = camy;
    if (!ae_on) {
        ae_on = 1;
        hx_ae_start();
    }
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
    zone ^= 1;
    st = hx_zone_enter(zone);
    if (st) hx_fail("ZONE", st);
    enter_zone();
}

int main(void) {
    u16 st, n, e1, e2, e3, e4, e5;
    u32 src;

    hx_text_init();
    if (hx_sig_ok) hx_text_shadow_on();
    hx_text_print(1, 1, "HX-422 AREAS");
    hx_text_screen_on();
    if (!hx_sig_ok) hx_fail("NO HX-422 CORE", 0);
    st = hx_boot(0);
    if (st) hx_fail("BOOT FAILED", st);
    if (hx_core_rev < 51) hx_fail("NEEDS CORE REV 0.51", hx_core_rev);
    hx_wait_vblank();

    e1 = fill_check();
    e2 = lru_check();
    e3 = pin_check();
    e4 = fail_check();

    REG_INIDISP = 0x80;
    load();
    t0 = hx_ticks();
    st = hx_area_load("city.hxa");
    t_load = hx_ticks();
    t_load -= t0;
    if (st) hx_fail("CITY.HXA", st);
    e5 = city_check();
    tint();
    hero = hx_area_file(0);
    t0 = hx_ticks();
    st = hx_zone_enter(0);
    t_enter = hx_ticks();
    t_enter -= t0;
    if (st) hx_fail("ZONE", st);

    hx_text_init();
    hx_text_shadow_on();
    hx_text_print(1, 1, "HX-422 AREAS");
    row = 3;
    line("FIVE WINDOWS", e1);
    line("LRU", e2);
    line("ALL PINNED", e3);
    line("MISSING FILE", e4);
    line("CITY DIRECTORY", e5);
    row++;
    time_line("SWITCH US", t_switch);
    time_line("LOAD US", t_load);
    time_line("ENTER US", t_enter);
    row++;
    hx_text_print(1, row, total ? "FAILED" : "ALL OK");
    row += 2;
    hx_text_print(1, row, "START: THE MAP. X: THE OTHER ZONE");
    hx_text_screen_on();
    while (!(hx_pad_held[0] & HX_PAD_START)) hx_wait_vblank();
    hx_wait_vblank();
    hx_wait_vblank();

    REG_INIDISP = 0x80;
    zone = 0;
    st = hx_zone_enter(0);
    if (st) hx_fail("ZONE", st);
    mapw = (u16) (hx_map_size(0) << 4);
    maph = (u16) (hx_map_size(1) << 4);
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
