/* ============================================================
 *  zone -- a town or dungeon in the zone layout: BG1 and BG2 share 192 tiles
 *  and have 64 each of their own, and BG3 is water you can wade through,
 *  blended over everything. The rest is the maps template.
 *
 *    hx-new mygame -From zone
 *    hx-build mygame
 *
 *  gfx\maps\zone\     bg1.png over the characters, bg2.png under them, bg3.png
 *                     the water, and map.txt (docs\map-format.md).
 *                     The build makes zone.hxm.
 *  gfx\chars\*.png    16x24 frames. The build makes hero.chr and hero.pal.
 *  gfx\actors\*.png   the lamp post: resident sprites, for the actor engine.
 *
 *  The d-pad walks, and the pond at the middle of the map is water he wades
 *  through, 8 lines deep near the edge and 16 further in: the tiles he's on
 *  say which, and his sprites change to suit. X slides a dialogue box up and
 *  down, Y turns the water red from code, L tints the hero. B held runs through everything.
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
#define BOX_REST   156                  /* its top line, open */
#define FRM_BYTES  40
#define FRM_BLOCKS 2

#define BODY_HERO  0
#define BODY_NPC   1

#define SLOT_HERO  0                    /* the hero is three slots, to wade; others two */
#define SLOT_NPC   3
#define SLOT_LAMP  5
#define SLOT_GUARD 32                   /* three more showing the NPC: see guards() */
#define GUARDS     3
#define CHAR_NPC   1

#define ATTR_CHAR  0x20                 /* priority 2, sprite palette 0 */
#define ATTR_LAMP  0x22                 /* priority 2, sprite palette 1 */
#define ATTR_WET   0x28                 /* priority 2, sprite palette 4: the water tints it */

#define WADE_SHALLOW 2                  /* tile attributes: map.txt */
#define WADE_DEEP    4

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
u32 frames_at, pieces_at;
u16 wade, box_open, box_y, red_water, tinting;
u16 hero_base[16];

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

/* Guards march behind the NPC: actors showing its character, so hx_map_char
 * moves all four for one character's DMA. They only need placing */
static void guards(void) {
    u16 n, s, x, y;
    x = hx_map_x(BODY_NPC);
    y = hx_map_y(BODY_NPC);
    for (n = 0; n < GUARDS; n++) {
        s = (u16) (SLOT_GUARD + n * 2);
        x = (u16) (x - 20);
        hx_act[s].x = x;
        hx_act[s + 1].x = x;
        hx_act[s].y = y;
        hx_act[s + 1].y = y;
    }
}

/* Y: the game takes the water and turns it red, a little at a time, from code.
 * Y again hands it back to its timeline */
static void one_channel(u16 *c, u16 want, u16 mask, u16 unit) {
    if ((*c & mask) < want) *c += unit;
    else if ((*c & mask) > want) *c -= unit;
}

static void blood(void) {
    u16 i;
    if (nw & HX_PAD_Y) {
        red_water ^= 1;
        hx_map_liquid_hold(0, red_water);
    }
    if (!red_water || (hx_frames & 7)) return;
    for (i = 1; i <= 3; i++) {
        one_channel(&hx_liquid[i], 20, 0x001F, 0x0001);     /* red up */
        one_channel(&hx_liquid[i], 0, 0x03E0, 0x0020);      /* green out */
        one_channel(&hx_liquid[i], 0, 0x7C00, 0x0400);      /* blue out */
    }
}

/* L held: the hero's whole palette goes red, a step a frame, and back after.
 * Any colour can do this any frame: all of hx_palette goes up each vblank */
static void tint(void) {
    u16 i, *c;
    u16 l = (u16) (hx_pad_held[0] & HX_PAD_L);
    if (l) tinting = 40;
    if (!tinting) return;
    if (!l) tinting--;
    c = &hx_palette[129];
    for (i = 1; i < 16; i++, c++) {
        one_channel(c, l ? 31 : (u16) (hero_base[i] & 0x001F), 0x001F, 0x0001);
        one_channel(c, l ? 0 : (u16) (hero_base[i] & 0x03E0), 0x03E0, 0x0020);
        one_channel(c, l ? 0 : (u16) (hero_base[i] & 0x7C00), 0x7C00, 0x0400);
    }
}

/* X slides the box up from the bottom of the screen, and back */
static void dialogue(void) {
    if (nw & HX_PAD_X) box_open ^= 1;
    if (box_open && box_y > BOX_REST) box_y = (u16) (box_y - 4);
    else if (!box_open && box_y < 224) box_y = (u16) (box_y + 4);
    else return;
    hx_box_show(box_y, (u16) (224 - box_y > 64 ? 64 : 224 - box_y));
}

/* The hero is a 16x16 and two 8x8s, from the three rows of his streamed frame.
 * Out of the water or shallow: the 16x16 is rows 0-1 and the 8x8s row 2. Deep:
 * the 8x8s are row 0 and the 16x16 rows 1-2. Sprites on palette 4 are tinted
 * by the water, so whichever piece is under it uses that. */
static void pose(u16 depth) {
    u16 big_attr, small_attr;
    big_attr = ATTR_CHAR;
    small_attr = ATTR_CHAR;
    if (depth == 2) big_attr = ATTR_WET;
    if (depth == 1) small_attr = ATTR_WET;
    hx_act[SLOT_HERO].attr = (u8) big_attr;
    hx_act[SLOT_HERO + 1].attr = (u8) small_attr;
    hx_act[SLOT_HERO + 2].attr = (u8) small_attr;
    if (depth == 2) {
        hx_act[SLOT_HERO].tile = 16;
        hx_act[SLOT_HERO].z = 0;
        hx_act[SLOT_HERO + 1].tile = 0;
        hx_act[SLOT_HERO + 2].tile = 1;
        hx_act[SLOT_HERO + 1].z = 16;
        hx_act[SLOT_HERO + 2].z = 16;
    } else {
        hx_act[SLOT_HERO].tile = 0;
        hx_act[SLOT_HERO].z = 8;
        hx_act[SLOT_HERO + 1].tile = 32;
        hx_act[SLOT_HERO + 2].tile = 33;
        hx_act[SLOT_HERO + 1].z = 0;
        hx_act[SLOT_HERO + 2].z = 0;
    }
}

static void hero(void) {
    u16 i;
    u32 at;
    at = pieces_at;
    for (i = 0; i < 3; i++) {
        hx_actor_mask((u16) (SLOT_HERO + i), at);
        at += 8;
        hx_act[SLOT_HERO + i].flags = HX_AE_F_ACTIVE | 1;
        hx_act[SLOT_HERO + i].size = (u8) ((i ? 0 : 1) | (1 << 1));
    }
    pose(0);
}

/* what he stands on says how far in he is */
static void wading(void) {
    u16 a, depth;
    a = hx_map_attr((u16) (px >> 4), (u16) (py >> 4));
    depth = 0;
    if (a & WADE_SHALLOW) depth = 1;
    if (a & WADE_DEEP) depth = 2;
    if (depth != wade) { wade = depth; pose(depth); }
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
    hx_pal_bytes = 512;                 /* all of CGRAM, from hx_palette, every frame */
    st = hx_map_load("zone.hxm", MAP_BANK);
    if (st) { REG_INIDISP = 0x0F; hx_fail("ZONE.HXM", st); }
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
    pieces_at = hx_data_alloc(24UL);
    if (!pieces_at) { REG_INIDISP = 0x0F; hx_fail("NO ROOM FOR FRAMES", 0); }
    st = hx_data_load("hero.frm", 0UL, 24UL, pieces_at);
    if (st) { REG_INIDISP = 0x0F; hx_fail("HERO.FRM", st); }
    st = hx_load_cgram("hero.pal", 192);           /* palette 4: the same, for the water to tint */
    if (st) { REG_INIDISP = 0x0F; hx_fail("HERO.PAL", st); }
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
    hx_map_body(BODY_HERO, 240, 200);
    hx_map_body(BODY_NPC, 400, 160);
    hx_map_radius(BODY_HERO, 6);        /* the footprint's half width */
    hx_map_radius(BODY_NPC, 6);
    px = 240;
    py = 200;
    hx_map_route(BODY_NPC, npc_route);
    camera();

    hx_ae_init(OBSEL_VAL, HX_AE_OPT_NO_COLLIDE);
    hero();
    character(SLOT_NPC, HX_CHAR_TILE(CHAR_NPC), 2);
    for (n = 0; n < GUARDS; n++)
        character((u16) (SLOT_GUARD + n * 2), HX_CHAR_TILE(CHAR_NPC), (u16) (20 + n));
    lamp(300, 240);
    hx_map_place3(BODY_HERO, SLOT_HERO);
    hx_map_place(BODY_NPC, SLOT_NPC);
    guards();
    cameras();
    hx_frame_end();
    for (n = 0; n < 30 && !(HX_AE_STATUS & HX_AE_OAM_READY); n++) hx_wait_vblank();
    if (!(HX_AE_STATUS & HX_AE_OAM_READY)) { REG_INIDISP = 0x0F; hx_fail("ENGINE NEVER READY", HX_AE_STATUS); }
    hx_ae_oam(1);

    for (n = 0; n < 16; n++) hero_base[n] = hx_palette[128 + n];
    hx_box_init(0x7C00, 0x1000, 0x7FFF, 0x0421);    /* blue to dark, white text, grey shadow */
    hx_box_print(1, 0, "THE WATER'S ONLY DEEP");
    hx_box_print(1, 1, "IN THE MIDDLE.");
    hx_box_print(1, 3, "X OPENS AND CLOSES THIS.");
    hx_map_goto(camx, camy, camx, camy);
    hx_map_frame(camx, camy, camx, camy);
    hx_map_char(0, (u32) HERO_BANK << 16);
    hx_map_char(1, (u32) HERO_BANK << 16);
    hx_map_end();
    hx_wait_vblank();
    REG_INIDISP = 0x0F;
    box_y = 224;

    for (;;) {
        hx_wait_vblank();               /* the list and the OAM went up together */
        hx_frame_begin();
        held = hx_pad_held[0];
        nw = hx_pad_new[0];
        walk();
        wander();
        camera();

        hx_map_place3(BODY_HERO, SLOT_HERO);
        hx_map_place(BODY_NPC, SLOT_NPC);
        guards();
        cameras();
        wading();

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
            dialogue();
            blood();
            tint();
            hx_map_end();
        }
        hx_frame_end();                 /* the engine draws for the next vblank */
    }
    return 0;
}
