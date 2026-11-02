/* ============================================================
 *  win2 -- cart test of the window in the runtime: text and pointers with
 *  a window selected, the shorter fast stack, and a real map played from a
 *  hidden window. The town is loaded into windows A and B, with B's copy
 *  tinted, and X switches between them with no card access.
 *
 *  Built on the maps template: copy its gfx folder here.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "hx_audio.h"
#include "hx_frame.h"
#include "hx_map.h"

#define REG_INIDISP (*(volatile u8 *)0x002100)

#define MAP_BANK   0xE0                 /* everything of an area is in its window */
#define HERO_BANK  0xF0
#define BODY_BANK  0xEE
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
    camx = 0;
    camy = 0;
    if (px > 128) camx = (u16) (px - 128);
    if (py > 120) camy = (u16) (py - 120);
    if (camx > mapw - 256) camx = (u16) (mapw - 256);
    if (camy > maph - 224) camy = (u16) (maph - 224);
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

/* an area's files into the selected window */
static void load_area(void) {
    u16 st;
    HX_MUST(hx_map_load("town.hxm", MAP_BANK), "TOWN.HXM");
    HX_MUST(hx_asset_load("hero.chr", hx_psram_addr((const void *) ((u32) HERO_BANK << 16)),
                          (u32) FRAMES * FRAME_SIZE), "HERO.CHR");
    HX_MUST(hx_map_bodies_load("bodies.tab", BODY_BANK), "BODIES.TAB");
}

/* red and blue swapped in the selected window's copy of the BG palette */
static void tint(void) {
    u16 *pal;
    u16 i, c;
    u32 at;
    at = *(u32 *) ((u32) MAP_BANK << 16 | 16);
    at += (u32) MAP_BANK << 16;
    pal = (u16 *) at;
    for (i = 0; i < 128; i++) {
        c = pal[i];
        pal[i] = (u16) ((c & 0x03E0) | ((c & 0x1F) << 10) | ((c >> 10) & 0x1F));
    }
}

static void load(void) {
    u16 st;
    HX_MUST(hx_load_cgram("hero.pal", 128), "HERO.PAL");
    HX_MUST(hx_load_vram("objects.pic", OBJ_CHR), "OBJECTS.PIC");
    HX_MUST(hx_load_cgram("objects.pal", 144), "OBJECTS.PAL");
    frames_at = hx_data_alloc((u32) FRM_BYTES * FRM_BLOCKS);
    if (!frames_at) hx_fail("NO ROOM FOR FRAMES", 0);
    HX_MUST(hx_data_load("objects.frm", 0UL, (u32) FRM_BYTES * FRM_BLOCKS, frames_at), "OBJECTS.FRM");
}

u16 row, total, area, start_win, bad, ae_on;
u32 t0, t_load, t_enter;

static void line(const char *name, u16 n) {
    hx_text_print(1, row, name);
    if (n) { hx_text_print(20, row, "ERR "); hx_text_hex16(24, row, n); }
    else hx_text_print(20, row, "OK");
    total += n;
    row++;
}

static u16 ptr_check(u16 w) {
    u32 a;
    u16 n;
    n = 0;
    HX_WIN = (u8) w;
    a = HX_WIN_PSRAM(w) + 0x123456UL;
    if ((u32) hx_psram_ptr(a) != 0xF23456UL) n++;
    if (hx_psram_addr((const void *) 0xF23456UL) != a) n++;
    HX_WIN = HX_WIN_OWN;
    return n;
}

static u16 fast_check(void) {
    u32 f, m, a;
    u16 n;
    n = 0;
    f = hx_psram_free(HX_PSRAM_FAST);
    m = hx_psram_mark(HX_PSRAM_FAST);
    a = hx_psram_alloc(HX_PSRAM_FAST, f);
    if (!a) n++;
    a += f;
    if (a != 0x1FF800UL) n += 2;
    if (hx_psram_alloc(HX_PSRAM_FAST, 4UL)) n += 4;
    hx_psram_release(HX_PSRAM_FAST, m);
    return n;
}

/* the map on screen, after a load or a window switch */
static void enter_area(void) {
    hx_map_body(BODY_HERO, 976, 800);
    hx_map_body(BODY_NPC, 1072, 620);
    hx_map_radius(BODY_HERO, 6);
    hx_map_radius(BODY_NPC, 6);
    px = 976;
    py = 800;
    hx_map_route(BODY_NPC, npc_route);
    camera();
    if (!ae_on) {
        ae_on = 1;
        hx_ae_init(OBSEL_VAL, HX_AE_OPT_NO_COLLIDE);
        hx_char_actor(SLOT_HERO, 0, ATTR_CHAR, 1, frames_at);
        hx_char_actor(SLOT_NPC, 1, ATTR_CHAR, 2, frames_at);
        lamp(1048, 860);
    }
    HX_MAP_PLACE(BODY_HERO, SLOT_HERO);
    HX_MAP_PLACE(BODY_NPC, SLOT_NPC);
    HX_AE_CAM_X = camx;
    HX_AE_CAM_Y = camy;
    if (ae_on == 1) {
        ae_on = 2;
        hx_ae_start();
    }
    hx_map_goto(camx, camy, camx, camy);
    hx_map_frame(camx, camy, camx, camy);
    hx_map_char(0, (u32) HERO_BANK << 16);
    hx_map_char(1, (u32) HERO_BANK << 16);
    hx_map_end();
    hx_wait_vblank();
    REG_INIDISP = 0x0F;
}

static void switch_area(void) {
    u16 st;
    REG_INIDISP = 0x80;
    area ^= 1;
    HX_WIN = area ? HX_WIN_B : HX_WIN_A;
    HX_MUST(hx_map_enter(MAP_BANK), "ENTER");
    enter_area();
}

int main(void) {
    u16 st, n;
    u32 src;

    start_win = HX_WIN;
    hx_text_init();
    if (hx_sig_ok) hx_text_shadow_on();
    hx_text_print(1, 1, "HX-422 WINDOW RUNTIME");
    hx_text_screen_on();
    if (!hx_sig_ok) hx_fail("NO HX-422 CORE", 0);
    st = hx_boot(0);
    if (st) hx_fail("BOOT FAILED", st);
    if (hx_core_rev < 51) hx_fail("NEEDS CORE REV 0.51", hx_core_rev);

    /* the card, then the same again from memory */
    REG_INIDISP = 0x80;
    load();
    HX_WIN = HX_WIN_B;
    load_area();
    tint();
    HX_WIN = HX_WIN_A;
    t0 = hx_ticks();
    load_area();
    t_load = hx_ticks();
    t_load -= t0;
    t0 = hx_ticks();
    st = hx_map_enter(MAP_BANK);
    t_enter = hx_ticks();
    t_enter -= t0;
    if (st) hx_fail("ENTER", st);

    hx_text_init();
    hx_text_shadow_on();
    hx_text_print(1, 1, "HX-422 WINDOW RUNTIME");
    row = 3;
    bad = 0;
    if (start_win != 1) bad = start_win;
    line("WINDOW AT START", bad);
    HX_WIN = HX_WIN_B;
    line("PRINTED IN WINDOW B", 0);
    HX_WIN = HX_WIN_OWN;
    bad = ptr_check(HX_WIN_OWN);
    bad += ptr_check(HX_WIN_A);
    bad += ptr_check(HX_WIN_B);
    bad += ptr_check(HX_WIN_C);
    bad += ptr_check(HX_WIN_D);
    line("POINTERS", bad);
    line("FAST STACK", fast_check());
    row++;
    hx_text_print(1, row, "LOAD US");
    hx_text_hex16(16, row, (u16) (t_load >> 16));
    hx_text_hex16(20, row, (u16) t_load);
    row++;
    hx_text_print(1, row, "ENTER US");
    hx_text_hex16(16, row, (u16) (t_enter >> 16));
    hx_text_hex16(20, row, (u16) t_enter);
    row += 2;
    hx_text_print(1, row, total ? "FAILED" : "ALL OK");
    row += 2;
    hx_text_print(1, row, "START: THE MAP. X SWITCHES WINDOW");
    hx_text_print(1, row + 1, "RESET THERE, THEN CHECK LINE 1");
    hx_text_screen_on();                /* the map left BG2 and sprites on */
    while (!(hx_pad_held[0] & HX_PAD_START)) hx_wait_vblank();
    hx_wait_vblank();
    hx_wait_vblank();

    REG_INIDISP = 0x80;
    HX_WIN = HX_WIN_A;
    area = 0;
    st = hx_map_enter(MAP_BANK);
    if (st) hx_fail("ENTER", st);
    mapw = (u16) (hx_map_size(0) << 4);
    maph = (u16) (hx_map_size(1) << 4);
    enter_area();

    for (;;) {
        hx_wait_vblank();               /* the list and the OAM went up together */
        hx_frame_begin();
        held = hx_pad_held[0];
        nw = hx_pad_new[0];
        if (nw & HX_PAD_X) {
            switch_area();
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
