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
 *  gfx\fonts\main.png the dialogue box's font, and main.txt its characters.
 *  gfx\faces\*.png    48x48 faces for it.
 *  text\dialogue.txt  what it says, laid out by the build: dialogue.hxt, and
 *                     dialogue_text.h with each entry's number.
 *
 *  The d-pad walks, and the pond at the middle of the map is water he wades
 *  through, 8 lines deep near the edge and 16 further in: the tiles he's on
 *  say which, and his sprites change to suit. X slides a dialogue box up with
 *  the script: A carries on at a pause, held it types faster, and at an
 *  entry's end goes on to the next of the conversation, the keeper and Ned
 *  taking turns and then sharing the box; X closes it. X again shows a sign. Y turns the water red from code, L tints
 *  the hero. A with the box closed changes the cell he's on. B held runs
 *  through everything.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "hx_audio.h"
#include "hx_frame.h"
#include "hx_map.h"
#include "dialogue_text.h"

#define REG_INIDISP (*(volatile u8 *)0x002100)

#define MAP_BANK   0xD0                 /* a .hxm loads at a 64 KB boundary */
#define HERO_BANK  0xF0                 /* the characters' frames */
#define BODY_BANK  0xEE                 /* bodies.tab, on a bank, and the bank after it */
#define HERO_PSRAM ((u32) (HERO_BANK - 0xC0) << 16)
#define FONT_BANK  0xF1                 /* the box's font, at a bank */
#define TEXT_BANK  0xF2                 /* its script, at a bank: no entry crosses one */
#define FACE_BANK  0xF3                 /* the faces, 2 KB apart */
#define PSRAM_OF(b) ((u32) ((b) - 0xC0) << 16)
#define FACE_AT(f) (((u32) FACE_BANK << 16) + ((u32) ((f) - 1) << 11))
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
#define SLOT_FACE  8                    /* the box's faces: 18 slots, 8-25 */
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
u16 wade, box_open, box_y, red_water, tinting, box_st, talk;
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

/* Guards march behind the NPC: actors showing its character, so hx_map_char
 * moves all four for one character's DMA. They only need placing */
static void guards(void) {
    u16 x, y;
    x = HX_MAP_X(BODY_NPC);
    y = HX_MAP_Y(BODY_NPC);
    x -= 20;
    HX_CHAR_AT(SLOT_GUARD, x, y);
    x -= 20;
    HX_CHAR_AT(SLOT_GUARD + 2, x, y);
    x -= 20;
    HX_CHAR_AT(SLOT_GUARD + 4, x, y);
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

/* an entry, with any face it wants that its seat doesn't have yet. Faces are
 * numbered as the script first names them, and were loaded in that order */
static void say(u16 entry) {
    u16 f;
    hx_box_say(entry);
    f = hx_box_wants(HX_BOX_LEFT);
    if (f) hx_box_face(HX_BOX_LEFT, f, FACE_AT(f));
    f = hx_box_wants(HX_BOX_RIGHT);
    if (f) hx_box_face(HX_BOX_RIGHT, f, FACE_AT(f));
}

/* X slides the box up from the bottom of the screen. It types while it
 * opens; A carries on past a pause, held it hurries, and at an entry's end
 * goes on to the conversation's next: the box clears and the faces swap in
 * one frame. After the last, or on X, it slides away */
static void dialogue(void) {
    if (!box_open && box_y == 224 && (nw & HX_PAD_X)) {
        box_open = 1;
        say(talk);
    } else if (box_open) {
        if (box_st == HX_BOX_WAIT && (nw & HX_PAD_A)) hx_box_next();
        else if (box_st == HX_BOX_END && (nw & HX_PAD_A) && talk + 1 < DIALOGUE_SIGN) say(++talk);
        else if (box_st == HX_BOX_END && (nw & (HX_PAD_A | HX_PAD_X))) {
            box_open = 0;
            talk = talk < DIALOGUE_SIGN ? DIALOGUE_SIGN : DIALOGUE_KEEPER;
        }
    }
    if (box_open && box_y > BOX_REST) box_y = (u16) (box_y - 4);
    else if (!box_open && box_y < 224) box_y = (u16) (box_y + 4);
    hx_box_show(box_y, (u16) (224 - box_y > 64 ? 64 : 224 - box_y));     /* 0 lines hides it */
    box_st = hx_box_run((held & HX_PAD_A) ? 4 : 1);
}

/* a file, whole, into PSRAM */
static void load_whole(const char *path, u32 psram, const char *what) {
    u32 len;
    HX_MUST(hx_open(0, path, HX_READ), what);
    len = hx_size();
    hx_close(0);
    HX_MUST(hx_asset_load(path, psram, len), what);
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

static void load(void) {
    u16 st;
    REG_INIDISP = 0x80;
    hx_pal_bytes = 512;                 /* all of CGRAM, from hx_palette, every frame */
    HX_MUST(hx_map_load("zone.hxm", MAP_BANK), "ZONE.HXM");
    HX_MUST(hx_asset_load("hero.chr", HERO_PSRAM, (u32) FRAMES * FRAME_SIZE), "HERO.CHR");
    HX_MUST(hx_load_cgram("hero.pal", 128), "HERO.PAL");
    HX_MUST(hx_map_bodies_load("bodies.tab", BODY_BANK), "BODIES.TAB");
    HX_MUST(hx_load_vram("objects.pic", OBJ_CHR), "OBJECTS.PIC");
    HX_MUST(hx_load_cgram("objects.pal", 144), "OBJECTS.PAL");
    pieces_at = hx_data_alloc(24UL);
    if (!pieces_at) hx_fail("NO ROOM FOR FRAMES", 0);
    HX_MUST(hx_data_load("hero.frm", 0UL, 24UL, pieces_at), "HERO.FRM");
    st = hx_load_cgram("hero.pal", 192);           /* palette 4: the same, for the water to tint */
    if (st) { REG_INIDISP = 0x0F; hx_fail("HERO.PAL", st); }
    frames_at = hx_data_alloc((u32) FRM_BYTES * FRM_BLOCKS);
    if (!frames_at) hx_fail("NO ROOM FOR FRAMES", 0);
    HX_MUST(hx_data_load("objects.frm", 0UL, (u32) FRM_BYTES * FRM_BLOCKS, frames_at), "OBJECTS.FRM");
    load_whole("main.hxf", PSRAM_OF(FONT_BANK), "MAIN.HXF");
    load_whole("dialogue.hxt", PSRAM_OF(TEXT_BANK), "DIALOGUE.HXT");
    load_whole("keeper.face", FACE_AT(DIALOGUE_FACE_KEEPER) - 0xC00000UL, "KEEPER.FACE");
    load_whole("ned.face", FACE_AT(DIALOGUE_FACE_NED) - 0xC00000UL, "NED.FACE");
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
    hx_char_actor(SLOT_NPC, CHAR_NPC, ATTR_CHAR, 2, frames_at);
    for (n = 0; n < GUARDS; n++)
        hx_char_actor((u16) (SLOT_GUARD + n * 2), CHAR_NPC, ATTR_CHAR, (u16) (20 + n), frames_at);
    lamp(300, 240);
    HX_MAP_PLACE3(BODY_HERO, SLOT_HERO);
    HX_MAP_PLACE(BODY_NPC, SLOT_NPC);
    guards();
    HX_AE_CAM_X = camx;
    HX_AE_CAM_Y = camy;
    hx_ae_start();

    for (n = 0; n < 16; n++) hero_base[n] = hx_palette[128 + n];
    hx_box_init(0x7C00, 0x1000, 0x7FFF, 0x0421);    /* blue to dark, white text, grey shadow */
    hx_box_font(FONT_BANK);
    hx_box_text((u32) TEXT_BANK << 16);
    hx_box_slots(SLOT_FACE);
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

        HX_MAP_PLACE3(BODY_HERO, SLOT_HERO);
        HX_MAP_PLACE(BODY_NPC, SLOT_NPC);
        guards();
        HX_AE_CAM_X = camx;
        HX_AE_CAM_Y = camy;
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
            if ((nw & HX_PAD_A) && !box_open && box_y == 224) {
                cx = (u16) (px >> 4);
                cy = (u16) (py >> 4);
                c = hx_map_meta(0, 0);          /* the corner's metatile: its ground, nothing solid */
                hx_map_set(cx, cy, c);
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
