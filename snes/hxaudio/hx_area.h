/* ============================================================
 *  hx_area.h -- areas: everything a place in the game needs, in one .hxa
 *  (docs/map-format.md), kept in the PSRAM windows.
 *
 *  Five areas stay in memory. Going back to one is a window switch, with no
 *  card access; going to a new one loads it over the least recently used.
 *  Pin what should never go, such as the world map. Between frames:
 *
 *    st = hx_area_load("city.hxa");            (cached: a window switch)
 *    if (st) hx_fail("CITY.HXA", st);
 *    REG_INIDISP = 0x80;                       (forced blank)
 *    hx_zone_enter(0);
 *    hx_map_room(0);
 *    hx_map_goto(x, y, x, y);
 *
 *  An area needs no base address: it always shows at $E0, so everything in
 *  it is where the tools put it. bodies.tab is the same for every area, so
 *  load it once, below the window: hx_map_bodies_load("bodies.tab", 0xDC).
 *
 *  An exit is a place on a zone's map, and it fires a hook, which says where it
 *  goes. Once a frame, with the player's feet in whole pixels:
 *
 *    hook = HX_ROOM_EXIT(px, py);              (0 nearly always, at no call)
 *    if (hook == DOOR_LOCKED && !has_key) hook = 0;    (the game can stop it)
 *    if (hook) {
 *        st = hx_hook_go(hook);                fades if it says to, then moves
 *        if (st) hx_fail("HOOK", st);
 *        ...hx_hook_x, hx_hook_y and hx_hook_face: put everyone there, the
 *           camera, hx_map_goto, hx_map_frame, hx_map_end, as for any new map
 *        hx_hook_show();
 *    }
 *
 *  A hook needs no load unless it's to an area that isn't kept. It's numbered by
 *  its line in area.txt, from 1. Arriving on an exit doesn't fire it.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef HX_AREA_H
#define HX_AREA_H

#include "hx422.h"

#define HX_AREAS        5               /* the windows */
#define HX_AREA_BANK    0xE0            /* where the selected one shows */

#define HX_MUSIC_MAP     0              /* a zone's four tracks */
#define HX_MUSIC_BATTLE  1
#define HX_MUSIC_MIDBOSS 2
#define HX_MUSIC_BOSS    3

u16  hx_area_load(const char *path);    /* selects it, from the card if it isn't kept; HX_OK or a status */
u16  hx_area_pin(const char *path);     /* that, and it's never evicted */
void hx_area_unpin(const char *path);
u16  hx_area_cached(const char *path);  /* 1: hx_area_load needs no card */
u16  hx_area_window(void);              /* HX_WIN_* of the selected area */

u16  hx_area_zones(void);               /* how many, in the selected area */
u32  hx_zone_header(u16 n);             /* its map's header, for the 65816 */
u16  hx_zone_enter(u16 n);              /* forced blank: hx_map_enter on it; HX_OK or a status */
u16  hx_zone_now(void);                 /* the zone entered, or 0xFFFF */
const char *hx_zone_music(u16 n, u16 kind);     /* a HX_MUSIC_* track's file name, or 0 */

u16  hx_area_files(void);               /* area.txt's file lines */
u32  hx_area_file(u16 n);               /* its address, for the 65816 and DMA */
u32  hx_area_file_len(u16 n);

/* The call only happens when (x, y) has reached another cell. */
extern u16 hx_exit_px, hx_exit_py;
#define HX_ROOM_EXIT(x, y) ((((x) ^ hx_exit_px) | ((y) ^ hx_exit_py)) & 0xFFF0 ? hx_room_exit((x), (y)) : 0)
u16  hx_room_exit(u16 x, u16 y);        /* a hook, on reaching its exit; else 0. Use HX_ROOM_EXIT */
u16  hx_area_hooks(void);               /* how many, in the selected area */
u16  hx_hook_go(u16 n);                 /* ends in forced blank; HX_OK or a status */
void hx_hook_show(void);                /* the screen back, after hx_hook_go and redrawing */
extern u16 hx_hook_x, hx_hook_y;        /* where it arrives, in pixels */
extern u16 hx_hook_face;                /* 0 down, 1 up, 2 right, 3 left */

#endif
