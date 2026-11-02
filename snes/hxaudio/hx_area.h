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
const char *hx_zone_music(u16 n, u16 kind);     /* a HX_MUSIC_* track's file name, or 0 */

u16  hx_area_files(void);               /* area.txt's file lines */
u32  hx_area_file(u16 n);               /* its address, for the 65816 and DMA */
u32  hx_area_file_len(u16 n);

#endif
