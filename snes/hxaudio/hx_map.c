/* ============================================================
 *  hx_map.c -- loading an area. The frame's work is in hxrt/map.asm.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "hx_cmd.h"
#include "hx_map.h"
#include "hx_frame.h"

#define REG(a)        (*(volatile u8 *)(a))
#define REG_OBSEL     REG(0x002101)
#define REG_BGMODE    REG(0x002105)
#define REG_BG1SC     REG(0x002107)
#define REG_BG2SC     REG(0x002108)
#define REG_BG12NBA   REG(0x00210B)
#define REG_BG34NBA   REG(0x00210C)
#define REG_BG3SC     REG(0x002109)
#define REG_VMAIN     REG(0x002115)
#define REG_VMADDL    REG(0x002116)
#define REG_VMADDH    REG(0x002117)
#define REG_VMDATAL   REG(0x002118)
#define REG_VMDATAH   REG(0x002119)
#define REG_CGADD     REG(0x002121)
#define REG_CGDATA    REG(0x002122)
#define REG_TM        REG(0x00212C)
#define REG_TS        REG(0x00212D)
#define REG_CGWSEL    REG(0x002130)
#define REG_CGADSUB   REG(0x002131)

#define V_CHR    0x2000
#define V_ZONE   0x1000
#define V_OBJ    0x6000

static u32 far_addr(u16 bank, u32 off) {
    u32 a;
    a = bank;
    a <<= 16;
    a += off;
    return a;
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

static u16 bodies_bank;                 /* a new area starts with clear regions */

void hx_char_actor(u16 slot, u16 n, u16 attr, u16 group, u32 frame) {
    u16 i, tile, s;
    tile = HX_CHAR_TILE(n);
    for (i = 0; i < 2; i++) {
        s = (u16) (slot + i);
        hx_actor_mask(s, frame);
        hx_act[s].flags = HX_AE_F_ACTIVE | 1;
        hx_act[s].tile = (u8) (tile + i * 32);
        hx_act[s].attr = (u8) attr;
        hx_act[s].size = (u8) (1 | (group << 1));   /* large, one flicker group */
    }
    hx_act[slot].z = 8;
    hx_act[slot + 1].z = -8;
}

u16 hx_map_load(const char *path, u16 bank) {
    u32 psram;
    const u8 *h;
    u16 st, i, g, zone;

    psram = (u16) (bank - 0xC0);
    psram <<= 16;
    st = hx_asset_load(path, psram, 134UL);
    if (st) return st;
    h = hx_psram_ptr(psram);
    st = hx_asset_load(path, psram, rd32(h, 48));
    if (st) return st;
    if (hx_map_setup(bank)) return HX_ST_FORMAT;
    hx_vq_begin();                  /* puts the chains in RAM: hx_map_frame doesn't look */
    if (bodies_bank) hx_map_body_tables(bodies_bank);

    zone = rd16(h, 88);
    hx_vram(zone ? V_ZONE : V_CHR, far_addr(bank, rd32(h, 24)), (u16) rd32(h, 28));
    hx_cgram(0, far_addr(bank, rd32(h, 16)), 256);
    if (rd16(h, 38)) hx_vram(rd16(h, 90), far_addr(bank, rd32(h, 32)), rd16(h, 36));

    REG_BG1SC = 0x04;               /* $0400, 32x32 */
    REG_BG2SC = 0x08;               /* $0800 */
    REG_OBSEL = 0x03;               /* 8x8 and 16x16, at $6000 */
    if (zone) {
        REG_BGMODE = 0x79;          /* mode 1, BG3 in front, all three 16x16 */
        REG_BG12NBA = 0x12;         /* BG1 $2000, BG2 $1000: 192 tiles shared */
        REG_BG3SC = 0x00;           /* its tilemap at $0000, with its tiles from $0000 too */
        REG_BG34NBA = 0x00;
        REG_TM = 0x13;              /* BG1, BG2, sprites */
        REG_TS = 0x04;              /* BG3 alone on the sub-screen, to tint what's on the main */
        REG_CGWSEL = 0x02;          /* colour math with the sub-screen */
        REG_CGADSUB = 0x52;         /* half add, on BG2 and sprites: only palettes 4-7 of those */
    } else {
        REG_BGMODE = 0x39;          /* mode 1, BG3 in front, BG1 and BG2 16x16 */
        REG_BG12NBA = 0x22;         /* both $2000 */
        REG_BG34NBA = 0x01;         /* the text's font, at $1000 */
        REG_TM = 0x13;              /* BG1, BG2, sprites: HX_MAP_TEXT_ON adds the text */
    }

    /* characters only stream three rows of their four, in each of four groups */
    REG_VMAIN = 0x80;
    for (g = 0; g < 4; g++) {
        i = (u16) (V_OBJ + 0x300 + g * 0x400);
        REG_VMADDL = (u8) i;
        REG_VMADDH = (u8) (i >> 8);
        for (i = 0; i < 256; i++) { /* a row of 16 characters: 256 words */
            REG_VMDATAL = 0;
            REG_VMDATAH = 0;
        }
    }
    return HX_OK;
}

u16 hx_map_bodies_load(const char *path, u16 bank) {
    u32 psram;
    u16 st;
    psram = (u16) (bank - 0xC0);
    psram <<= 16;
    st = hx_asset_load(path, psram, 0xC000UL);
    if (st) return st;
    bodies_bank = bank;
    hx_map_body_tables(bank);
    return HX_OK;
}

void hx_box_init(u16 top, u16 bottom, u16 text, u16 shadow) {
    u16 i, r, g, b;
    hx_box_font();
    hx_box_setup();
    for (i = 0; i < 64; i++) {
        r = (u16) (((top & 31) * (63 - i) + (bottom & 31) * i) / 63);
        g = (u16) ((((top >> 5) & 31) * (63 - i) + ((bottom >> 5) & 31) * i) / 63);
        b = (u16) ((((top >> 10) & 31) * (63 - i) + ((bottom >> 10) & 31) * i) / 63);
        hx_box_line(i, (u16) (r | (g << 5) | (b << 10)));
    }
    REG_CGADD = 14;                 /* BG3's palette 3: fill, shadow, text */
    REG_CGDATA = (u8) shadow;
    REG_CGDATA = (u8) (shadow >> 8);
    REG_CGDATA = (u8) text;
    REG_CGDATA = (u8) (text >> 8);
    hx_palette[14] = shadow;
    hx_palette[15] = text;
    hx_box_clear();
}

static u16 window(u16 cam, u16 margin, u16 max) {
    cam >>= 4;
    if (cam < margin) return 0;
    cam -= margin;
    if (cam > max) return max;
    return cam;
}

void hx_map_goto(u16 x1, u16 y1, u16 x2, u16 y2) {
    u16 mw, mh;
    mw = (u16) (hx_map_size(0) - 32);
    mh = (u16) (hx_map_size(1) - 32);
    hx_map_seed(0, window(x1, 8, mw), window(y1, 7, mh));
    hx_map_seed(1, window(x2, 8, mw), window(y2, 7, mh));
    hx_map_seed(2, window(x2, 8, mw), window(y2, 7, mh));
}
