/* ============================================================
 *  hx_map.h -- an overhead map: two scrolling layers of 16x16 tiles sharing
 *  a tileset, animated tiles and streamed characters, from a .hxm
 *  (docs/map-format.md). Each cell is a metatile: what every layer draws
 *  there, its collision, attribute and action.
 *
 *  At a loading screen, in forced blank:
 *
 *    st = hx_map_load("town.hxm", 0xD0);       (a bank: 64 KB boundary)
 *    if (st) hx_fail("TOWN.HXM", st);
 *    hx_map_goto(x, y, x, y);
 *    hx_map_frame(x, y, x, y);                 (so the first vblank has the scroll)
 *    hx_map_end();
 *    hx_wait_vblank();
 *
 *  Then each frame, after the game's logic:
 *
 *    if (!hx_map_frame(x, y, x, y)) {          (x, y: the camera, in pixels)
 *        hx_map_char(0, frame_address);        (only when its frame changes)
 *        hx_map_end();
 *    }
 *    hx_wait_vblank();
 *
 *  Tiles and characters take turns, four a cycle, so one vblank sends a row
 *  and a column of each layer, a quarter of the animated tiles, and one group
 *  of 8 characters, whose frames all land together: a group moves in unison.
 *  hx_map_phases says how many groups: 4 (32 characters at 15 fps), the
 *  default, 2 (16 at 30), or 1 (8 at 60). A frame takes the group's next turn.
 *  Print text before hx_map_end: a text upload holds it all back a vblank.
 *
 *  A camera moves at most 16 pixels a frame. Further is a hx_map_goto, in
 *  forced blank. Characters are 16x24: sprite tiles n * 2 and n * 2 + 32
 *  (bank 0 of sprites, at VRAM $6000), two 16x16 sprites, and groups past the
 *  first go 64 tiles on: each a block of 4 rows. Past 8 characters, so, put
 *  objects in sprite bank 1. Their frames can't cross a bank.
 *
 *  A character is a place in VRAM, not a person: any number of actors can show
 *  character n by using its tiles, and hx_map_char then moves all of them for
 *  the price of one. A crowd of guards is one frame, or two or three to vary
 *  them, and flipping an actor's attr gives it the other facing for nothing.
 *
 *  Past 8 different characters in unison, use pages: hx_map_pages(4) makes
 *  characters 0-15 double-buffered, in all four groups of sprite bank 0, so put
 *  objects in bank 1. New frames go to the page you can't see, as many vblanks
 *  as that takes, then hx_map_flip shows all 16 in one frame. Every flip, on its
 *  turn, at most 15 fps; hx_map_pages(2) makes it 30. Each frame:
 *
 *    if (!hx_map_flip_waiting()) {
 *        hx_map_page_char(n, frame_address);   (those that change, not all 16)
 *        hx_map_flip(first, count);            (those actors' slots, all together)
 *    }
 *
 *  Those actors must show characters of this set: the flip toggles bit 7 of
 *  their tiles. One you write yourself adds hx_map_page(). A character changed
 *  on one page is sent to the other after the flip, so it costs two sends. With
 *  pages on, don't use hx_map_char or hx_map_char_now.
 *
 *  As actors, a character is two adjacent slots (hx_char_actor sets them up)
 *  with the same flicker group:
 *  the upper with z = 8, the lower with z = -8, so they sort on the same feet
 *  (hx_map_place keeps them together). Give everything the same sprite
 *  priority, 2: bg1 then draws over it and bg2 under it. To walk behind
 *  something tall, make it an actor standing at its base.
 *
 *  In a zone, a character that wades is three: a 16x16 and two 8x8s. Sprites on
 *  palettes 4-7 are tinted by the water and 0-3 aren't, so which pieces use
 *  which says how deep it is. The zone template shows it: the 16x16 and the
 *  two 8x8s swap between tiles 0 + 32,33 and 16 + 0,1, for 8 or 16 lines.
 *
 *  Text can go over the map on BG3: HX_MAP_TEXT_ON turns it on. It uses
 *  colours 1-3 of palette 0, so leave those free in the art, or set them
 *  after the load.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#ifndef HX_MAP_H
#define HX_MAP_H

#include "hx422.h"

#define HX_MAP_LAYER1 0         /* bg1.png, over the characters */
#define HX_MAP_LAYER2 1         /* bg2.png, under them */
#define HX_MAP_LAYER3 2         /* bg3.png, in a zone: the water */
#define HX_MAP_TEXT_ON()  (*(volatile u8 *)0x00212C = 0x17)
#define HX_CHAR_TILE(n)   ((u16) (((n) & 7) * 2 + ((n) >> 3) * 64))     /* its upper piece: the lower is 32 on */

u16  hx_map_load(const char *path, u16 bank);   /* forced blank; HX_OK or a status; the PPU set up for it */
u16  hx_map_enter(u16 bank);                    /* the same, for a map already in memory: no card, so a window switch */
u16  hx_map_enter_at(u16 bank, u16 at);         /* its header at bank:at, its offsets from the bank: a zone of a .hxa */
void hx_map_goto(u16 x1, u16 y1, u16 x2, u16 y2);   /* forced blank: fills the tilemaps around (x2, y2) */

/* Rooms: a rectangle of the map that the camera stays inside, from map.txt's
 * room lines. A map starts with the whole map as its bounds. Going into one:
 *
 *    hx_map_room(n);                           (forced blank: it's a jump)
 *    HX_MAP_CAMERA(camx, camy, px, py);
 *    hx_map_goto(camx, camy, camx, camy);
 *
 * Each frame, HX_MAP_CAMERA puts the camera on (x, y), held inside the bounds.
 * A room narrower or shorter than the screen stays centred, so the map shows
 * around it: hx-map says how many cells, and packed rooms need that much blank
 * between them. Only the camera is bound: walls keep a character in a room. */
#define HX_CAM_FOCUS_X 128              /* how far from the screen's corner (x, y) sits */
#define HX_CAM_FOCUS_Y 120
extern u16 hx_cam_l, hx_cam_t, hx_cam_r, hx_cam_b, hx_cam_fx, hx_cam_fy;
#define HX_MAP_CAMERA(cx, cy, x, y) do { \
    (cx) = hx_cam_l; \
    if ((x) > hx_cam_fx) { \
        (cx) = (u16) ((x) - HX_CAM_FOCUS_X); \
        if ((cx) > hx_cam_r) (cx) = hx_cam_r; \
    } \
    (cy) = hx_cam_t; \
    if ((y) > hx_cam_fy) { \
        (cy) = (u16) ((y) - HX_CAM_FOCUS_Y); \
        if ((cy) > hx_cam_b) (cy) = hx_cam_b; \
    } \
} while (0)
void hx_map_bounds(u16 left, u16 top, u16 right, u16 bottom);   /* in pixels: right and bottom are just outside */
u16  hx_map_rooms(void);                        /* how many */
u16  hx_map_room(u16 n);                        /* its bounds; HX_OK, or HX_ST_RANGE */

u16  hx_map_frame(u16 x1, u16 y1, u16 x2, u16 y2);  /* 0, or 1: last frame's list is still waiting, so skip this one.
                                                       The tilemaps follow (x2, y2); BG1 scrolls by (x1, y1) */
void hx_map_char(u16 n, u32 src);               /* character 0-31's new 192-byte frame, on its group's turn */
void hx_map_char_now(u16 n, u32 src);           /* at the next vblank, for the player: one a frame */
void hx_map_phases(u16 n);                      /* 1, 2 or 4 groups of 8 characters take turns */
void hx_map_pages(u16 n);                       /* 2 or 4: two pages of 16 characters, a flip at most every n frames. 0 off */
void hx_map_page_char(u16 n, u32 src);          /* character 0-15's new frame, on the hidden page */
void hx_map_flip(u16 first, u16 count);         /* those actors go to the hidden page when it's all up, between frame and end */
u16  hx_map_flip_waiting(void);                 /* 1 until that's happened */
u16  hx_map_page(void);                         /* 0 or 128: add to a character's tile you write yourself */
void hx_map_set(u16 x, u16 y, u16 m);           /* gives a cell metatile m, between frame and end */
void hx_map_end(void);                          /* last: the list goes at the next waited vblank */

/* Bodies: up to 16 positions, 13.3 fixed point, each one point at its feet:
 * hx-map grows the map's shapes by the footprint, so all bodies share it.
 * Against each other they're circles: give one a radius and hx_map_move slides
 * it around the others the same frame, with no square roots: the tables
 * in bodies.tab have them. Two radii can add up to 63. A body only stops for
 * what it moves into: a standing one stays where it is. Bodies far apart cost
 * nothing: the map is cut into 64-pixel regions, and each knows who's near.
 * HX_PX(2) is 2 pixels a frame. */
#define HX_PX(n)     ((s16) ((n) * 8))
#define HX_MAP_BODIES 16
u16  hx_map_bodies_load(const char *path, u16 bank);   /* bodies.tab, in forced blank, before any radius. It uses this bank and the next */
void hx_map_radius(u16 n, u16 r);               /* its radius against other bodies; 0, the default: none */
void hx_map_body_tables(u16 bank);              /* inside hx_map_bodies_load */
void hx_map_regions_clear(void);                /* inside hx_map_enter */
void hx_map_body(u16 n, u16 x, u16 y);          /* puts it there, in whole pixels */
void hx_map_move(u16 n, s16 vx, s16 vy);        /* moves it, sliding around the map's shapes */
u16  hx_map_x(u16 n);                           /* where it is, in whole pixels */
u16  hx_map_y(u16 n);
void hx_map_place(u16 n, u16 slot);             /* writes it to actors slot and slot + 1: a character */
void hx_map_place3(u16 n, u16 slot);            /* and to slot + 2: a character that wades */

/* The same with no call, for the frame loop: about 12 cycles a read, where
 * hx_map_x is 65, and 48 a place, where hx_map_place is 127. n and slot must be
 * constants for HX_MAP_PLACE: plain numbers or #defines of them, no casts. */
extern u16 hx_map_bx[16], hx_map_by[16];
#define HX_MAP_X(n)  (hx_map_bx[n] >> 3)
#define HX_MAP_Y(n)  (hx_map_by[n] >> 3)
#define HX_STR_(x)   #x
#define HX_STR(x)    HX_STR_(x)
#define HX_MAP_WHOLE "\n lsr a\n lsr a\n lsr a\n"
#define HX_ACT_STA(s, off)  " sta.l $3400+16*(" HX_STR(s) ")+" #off "\n"
#define HX_MAP_PLACE(n, s) asm( \
    "lda.l hx_map_bx+2*(" HX_STR(n) ")" HX_MAP_WHOLE HX_ACT_STA(s, 0) HX_ACT_STA(s, 16) \
    " lda.l hx_map_by+2*(" HX_STR(n) ")" HX_MAP_WHOLE HX_ACT_STA(s, 2) HX_ACT_STA(s, 18))
#define HX_MAP_PLACE3(n, s) asm( \
    "lda.l hx_map_bx+2*(" HX_STR(n) ")" HX_MAP_WHOLE HX_ACT_STA(s, 0) HX_ACT_STA(s, 16) HX_ACT_STA(s, 32) \
    " lda.l hx_map_by+2*(" HX_STR(n) ")" HX_MAP_WHOLE HX_ACT_STA(s, 2) HX_ACT_STA(s, 18) HX_ACT_STA(s, 34))

/* a character with no body, at a place: with a constant slot, four long stores */
#define HX_CHAR_AT(s, px, py) do { hx_act[s].x = (px); hx_act[(s) + 1].x = (px); \
    hx_act[s].y = (py); hx_act[(s) + 1].y = (py); } while (0)
/* one more character's actors: slot and slot + 1, showing character n, sharing a
 * flicker group. frame is a block of hx_data_load'd .frm records. In set-up */
void hx_char_actor(u16 slot, u16 n, u16 attr, u16 group, u32 frame);

/* Routes: an NPC follows steps, and loops. It never slides: if something's in the
 * way it waits, keeping its place, and carries on when the way is clear, and
 * the player still slides around it. frames 0 ends the list. A route is any
 * const table, and mustn't cross a bank. */
typedef struct {
    s16 vx, vy;         /* a frame's move, in 13.3: HX_PX(1) */
    u16 frames;         /* how many frames */
    u16 tag;            /* the game's own: which way it faces, say */
} hx_route;
void hx_map_route(u16 n, const hx_route *r);    /* body n follows r, from its start */
u16  hx_map_route_step(u16 n);                  /* a frame of it: 0 if it waited, or the step's tag + 1 */

/* Liquids, in a zone: BG3's palettes 0-2, 3 colours each, are in hx_liquid[]
 * (hx_liquid[1-3], [5-7], [9-11]), and go to CGRAM every frame. map.txt's
 * cycle, sparkle and frame lines write there on their own. To drive one from
 * the game, hold it and write what you like, any frame; release it and its
 * timeline carries on. */
void hx_map_liquid_hold(u16 palette, u16 on);   /* 1: the game has it; 0: its timeline does */

/* The dialogue box, in a zone (docs/dialogue.md): 9 rows of BG3 over
 * everything, the full width, with a border and a colour gradient behind its
 * text. The text is a canvas of the box's own characters, so a font has as
 * many glyphs as a language needs, each its own width, and the box types a
 * few glyphs a frame and scrolls up a pixel at a time to make room for more.
 * Faces are 48x48 sprites in cutouts: two seats, left and right, so two
 * speakers can take turns or both show. Clearing text or swapping faces takes
 * one frame. hx-map -Text (devkit) lays a script out for its box, so nothing
 * is measured here.
 *
 * At a load, in forced blank, after hx_map_load, with the font (.hxf) loaded
 * at a bank and the script (.hxt) anywhere:
 *
 *    hx_box_init(0x7C00, 0x1000, 0x7FFF, 0x0421);
 *    hx_box_font(FONT_BANK);
 *    hx_box_text(TEXT_ADDR);
 *    hx_box_slots(8);                          (the faces' 18 actors: 8-25)
 *
 * Then, between hx_map_frame and hx_map_end:
 *
 *    hx_box_say(DIALOGUE_KEEPER);              (an entry, on a clear box)
 *    f = hx_box_wants(HX_BOX_LEFT);            (a face it needs there, not loaded: 0 if none)
 *    if (f) hx_box_face(HX_BOX_LEFT, f, that_face's_address);
 *    (and the same for HX_BOX_RIGHT)
 *    ...each frame:
 *    hx_box_show(y, lines);                    (where, and how open: 64 is all)
 *    st = hx_box_run(fast ? 4 : 1);            (glyphs this frame)
 *    if (st == HX_BOX_WAIT && pressed) hx_box_next();
 *
 * It takes HDMA channels 2-6 while it shows, sprite palettes 2 and 3, the
 * 6x12 block of sprite tiles at row 10, column 4 of bank 1, and 18 actor
 * slots, locked, for the faces: give them the lowest slots so they're in
 * front. BG3's palette 3 is the box's. Colours are BGR555. */
#define HX_BOX_BUSY    0                        /* typing, scrolling or clearing */
#define HX_BOX_WAIT    1                        /* at a pause: hx_box_next carries on */
#define HX_BOX_END     2                        /* all of it shown */
#define HX_BOX_NONE    0                        /* the seats an entry shows: bits */
#define HX_BOX_LEFT    1
#define HX_BOX_RIGHT   2
#define HX_BOX_BOTH    3
void hx_box_init(u16 top, u16 bottom, u16 text, u16 shadow);    /* forced blank, after hx_map_load */
void hx_box_font(u16 bank);                     /* a .hxf, loaded at a 64 KB boundary */
void hx_box_text(u32 at);                       /* a .hxt, loaded at at */
void hx_box_slots(u16 first);                   /* the faces' actors: left first to first + 8, right to + 17. 0 unless told */
u16  hx_box_say(u16 entry);                     /* a new page with that entry: the seats it wants a face loaded in */
u16  hx_box_wants(u16 seat);                    /* the face the entry wants in HX_BOX_LEFT or RIGHT, if not there: 0 if none */
const char *hx_box_face_name(u16 face);         /* the face's name in the script, for loading it */
void hx_box_face(u16 seat, u16 face, u32 src);  /* a .face into a seat, at this vblank; it stays till replaced */
void hx_box_show(u16 y, u16 lines);             /* its top line, and how many of its 64 show: 0 hides it */
u16  hx_box_run(u16 glyphs);                    /* this frame's typing and scrolling: HX_BOX_* */
void hx_box_next(void);                         /* past a pause */
void hx_map_cgram(u16 index, u32 src, u16 len); /* colours to CGRAM at this vblank: one a frame */

/* A cell is a metatile: everything about it, from what each layer draws to
 * what it does, is the metatile's. All of these are 0 past the map's edge. */
u16  hx_map_meta(u16 x, u16 y);                 /* its metatile */
u16  hx_map_cell(u16 layer, u16 x, u16 y);      /* what a layer draws there: a tilemap entry */
u16  hx_map_attr(u16 x, u16 y);                 /* its attribute: its tiles' attr bits, or'd */
u16  hx_map_action(u16 x, u16 y);               /* its action: in an area, an exit's hook */
u16  hx_map_shape_at(u16 x, u16 y);             /* its collision type, 0 = nothing solid */
u16  hx_map_size(u16 which);                    /* 0 width, 1 height, in cells */

u16  hx_map_setup(u16 bank, u16 at);                    /* inside hx_map_load */
void hx_map_seed(u16 l, u16 t);                 /* inside hx_map_goto */

#endif
