/* ============================================================
 *  hx_area.c -- the areas kept in the PSRAM windows: an LRU over five
 *  slots, each a window, and reading a .hxa's directory (hx_area.h).
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "hx_cmd.h"
#include "hx_map.h"
#include "hx_area.h"

#ifdef HX_WINDOWS

#define NAME_MAX_LEN 32
#define DIR_ZONES    16
#define ZONE_BYTES   16
#define FILE_BYTES   8
#define HOOK_BYTES   12
#define ZONE_NONE    0xFFFF
#define REG_INIDISP  (*(volatile u8 *)0x002100)

static const u8 slot_win[HX_AREAS] = { HX_WIN_OWN, HX_WIN_A, HX_WIN_B, HX_WIN_C, HX_WIN_D };
static char slot_name[HX_AREAS][NAME_MAX_LEN];      /* "" = empty */
static u16 slot_used[HX_AREAS], slot_pin[HX_AREAS], area_clock, area_slot;
static u16 zone_now, exit_w, exit_h, exit_last, hook_fade;
static u32 exit_at;
static char hook_name[NAME_MAX_LEN];

u16 hx_exit_px, hx_exit_py;
u16 hx_hook_x, hx_hook_y, hx_hook_face;

static const u8 *dir(void) {
    return (const u8 *) ((u32) HX_AREA_BANK << 16);
}

static u16 rd16(const u8 *p, u16 at) {
    return (u16) (p[at] | ((u16) p[at + 1] << 8));
}

static u32 rd32(const u8 *p, u16 at) {
    u32 v;
    v = rd16(p, (u16) (at + 2));
    v <<= 16;
    v += rd16(p, at);
    return v;
}

static u16 same(const char *a, const char *b) {
    u16 i;
    for (i = 0; a[i] == b[i]; i++)
        if (!a[i]) return 1;
    return 0;
}

static u16 find(const char *path) {
    u16 i;
    for (i = 0; i < HX_AREAS; i++)
        if (slot_name[i][0] && same(slot_name[i], path)) return i;
    return HX_AREAS;
}

static u16 victim(void) {
    u16 i, best, age, oldest;
    best = HX_AREAS;
    oldest = 0;
    for (i = 0; i < HX_AREAS; i++) {
        if (!slot_name[i][0]) return i;
        if (slot_pin[i]) continue;
        age = (u16) (area_clock - slot_used[i]);    /* survives the clock wrapping */
        if (best == HX_AREAS || age > oldest) {
            best = i;
            oldest = age;
        }
    }
    return best;
}

/* a lookup after this one only notes where the player is: arriving on an exit
 * doesn't fire it, leaving it and coming back does */
static void exits_rearm(void) {
    hx_exit_px = 0xFFFF;
    exit_last = 0xFFFF;
}

static void leave_zone(void) {
    zone_now = ZONE_NONE;
    exit_at = 0;
}

static void select(u16 i) {
    if (i != area_slot) leave_zone();
    area_slot = i;
    slot_used[i] = ++area_clock;
    HX_WIN = slot_win[i];
}

/* the card, into slot i. A failure leaves it empty and the last area selected */
static u16 fill(u16 i, const char *path) {
    u32 at, size;
    u16 st, n, last;
    const u8 *d;

    for (n = 0; path[n]; n++) ;
    if (n >= NAME_MAX_LEN) return HX_ST_RANGE;
    last = area_slot;
    slot_name[i][0] = 0;
    slot_pin[i] = 0;
    at = HX_WIN_PSRAM(slot_win[i]);
    HX_WIN = slot_win[i];
    d = dir();
    st = hx_asset_load(path, at, 16UL);
    if (!st) {
        if (d[0] != 'H' || d[1] != 'X' || d[2] != 'A' || d[3] != '1') st = HX_ST_FORMAT;
    }
    if (!st) {
        size = rd32(d, 4);
        if (size > 0x200000UL) st = HX_ST_FORMAT;
    }
    if (!st) st = hx_asset_load(path, at, size);
    if (st) {
        HX_WIN = slot_win[last];
        return st;
    }
    leave_zone();                   /* what was here is gone, even if it was this slot */
    for (n = 0; path[n]; n++) slot_name[i][n] = path[n];
    slot_name[i][n] = 0;
    select(i);
    return HX_OK;
}

u16 hx_area_load(const char *path) {
    u16 i;
    i = find(path);
    if (i < HX_AREAS) {
        select(i);
        return HX_OK;
    }
    i = victim();
    if (i == HX_AREAS) return HX_ST_RANGE;  /* every one pinned */
    return fill(i, path);
}

u16 hx_area_pin(const char *path) {
    u16 st;
    st = hx_area_load(path);
    if (!st) slot_pin[area_slot] = 1;
    return st;
}

void hx_area_unpin(const char *path) {
    u16 i;
    i = find(path);
    if (i < HX_AREAS) slot_pin[i] = 0;
}

u16 hx_area_cached(const char *path) {
    return (u16) (find(path) < HX_AREAS);
}

u16 hx_area_window(void) {
    return slot_win[area_slot];
}

u16 hx_area_zones(void) {
    return rd16(dir(), 8);
}

static u16 zone_at(u16 n) {
    return (u16) (DIR_ZONES + n * ZONE_BYTES);
}

static u16 file_at(u16 n) {
    return (u16) (DIR_ZONES + rd16(dir(), 8) * ZONE_BYTES + n * FILE_BYTES);
}

u32 hx_zone_header(u16 n) {
    u32 a;
    a = rd16(dir(), zone_at(n));
    a += (u32) HX_AREA_BANK << 16;
    return a;
}

u16 hx_zone_enter(u16 n) {
    u16 st;
    if (n >= hx_area_zones()) return HX_ST_RANGE;
    st = hx_map_enter_at(HX_AREA_BANK, rd16(dir(), zone_at(n)));
    if (st) return st;
    zone_now = n;
    exit_at = rd32(dir(), (u16) (zone_at(n) + 10));
    if (exit_at) exit_at += (u32) HX_AREA_BANK << 16;
    exit_w = hx_map_size(0);
    exit_h = hx_map_size(1);
    exits_rearm();
    return HX_OK;
}

u16 hx_zone_now(void) {
    return zone_now;
}

u16 hx_room_exit(u16 x, u16 y) {
    u32 a;
    u16 cx, cy, v, armed;
    hx_exit_px = x;
    hx_exit_py = y;
    if (!exit_at) return 0;
    cx = (u16) (x >> 4);
    cy = (u16) (y >> 4);
    v = 0;
    if (cx < exit_w && cy < exit_h) {
        a = (u32) cy * exit_w;
        a += exit_at;
        a += cx;
        v = *(const u8 *) a;
    }
    armed = (u16) (exit_last != 0xFFFF);
    if (v == exit_last) return 0;
    exit_last = v;
    return armed ? v : 0;
}

u16 hx_area_hooks(void) {
    return rd16(dir(), 12);
}

static u16 hook_at(u16 n) {
    return (u16) (DIR_ZONES + rd16(dir(), 8) * ZONE_BYTES + rd16(dir(), 10) * FILE_BYTES + (n - 1) * HOOK_BYTES);
}

u16 hx_hook_go(u16 n) {
    const u8 *d;
    u16 at, area, zone, room, i, st;

    if (!n || n > hx_area_hooks()) return HX_ST_RANGE;
    d = dir();
    at = hook_at(n);
    area = rd16(d, at);
    zone = rd16(d, (u16) (at + 2));
    room = rd16(d, (u16) (at + 4));
    hx_hook_x = rd16(d, (u16) (at + 6));
    hx_hook_y = rd16(d, (u16) (at + 8));
    hx_hook_face = d[at + 10];
    hook_fade = d[at + 11];
    hook_name[0] = 0;
    if (area) {                     /* a copy: the name's in the window that's about to change */
        for (i = 0; d[area + i]; i++) hook_name[i] = (char) d[area + i];
        hook_name[i] = 0;
    }

    if (hook_fade)
        for (i = 15; i > 0; i--) {
            hx_wait_vblank();
            REG_INIDISP = (u8) (i - 1);
        }
    REG_INIDISP = 0x80;

    if (hook_name[0] && !same(hook_name, slot_name[area_slot])) {
        st = hx_area_load(hook_name);
        if (st) return st;
    }
    if (zone == ZONE_NONE) zone = zone_now;
    if (zone != zone_now) {
        st = hx_zone_enter(zone);
        if (st) return st;
    }
    if (room != 0xFFFF) {
        st = hx_map_room(room);
        if (st) return st;
    }
    exits_rearm();
    return HX_OK;
}

void hx_hook_show(void) {
    u16 i;
    if (hook_fade) {
        for (i = 1; i < 16; i++) {
            hx_wait_vblank();
            REG_INIDISP = (u8) i;
        }
    } else {
        hx_wait_vblank();
        REG_INIDISP = 0x0F;
    }
}

const char *hx_zone_music(u16 n, u16 kind) {
    u16 at;
    at = rd16(dir(), (u16) (zone_at(n) + 2 + kind * 2));
    if (!at) return 0;
    return (const char *) (dir() + at);
}

u16 hx_area_files(void) {
    return rd16(dir(), 10);
}

u32 hx_area_file(u16 n) {
    u32 a;
    a = rd32(dir(), file_at(n));
    a += (u32) HX_AREA_BANK << 16;
    return a;
}

u32 hx_area_file_len(u16 n) {
    return rd32(dir(), (u16) (file_at(n) + 4));
}

#endif
