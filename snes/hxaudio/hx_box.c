/* ============================================================
 *  hx_box.c -- the dialogue box's text and face (docs/dialogue.md). The
 *  canvas, the glyphs and the box's HDMA are in hxrt/map.asm.
 *
 *  A script's entry is a run of 16-bit words that hx-text laid out: a glyph
 *  number, a new line at a pixel ($8000 | x), a pause ($FFFE), a new page
 *  ($FFFD) or the end ($FFFF). Lines go down the box's four, then each new
 *  one scrolls the text up 12 pixels first, a pixel or two a frame.
 *
 *  A cleared character isn't sent: the box's map shows plain fill there
 *  until a glyph lands on it, and then the character and its map entry go up
 *  in the same vblank. So a page clears in one frame, and faces swap in one.
 *  There are two seats for faces, left and right, each with its own sprites,
 *  tiles and colours, so two speakers can take turns or share the box.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "hx_cmd.h"
#include "hx_map.h"
#include "hx_frame.h"

/* map.asm */
extern u16 hx_box_fine, hx_box_side, hx_box_fbank;
extern u8 hx_box_dmin[8], hx_box_dmax[8];
void hx_box_vram(void);
void hx_box_setup(void);
void hx_box_line(u16 line, u16 colour);
void hx_box_frame(void);
void hx_box_ring(u16 top);
void hx_box_clear_row(u16 r);
u16  hx_box_glyph(u16 g, u16 x, u16 y);
u16  hx_box_send(u16 t, u16 n);
void hx_box_live(u16 r, u16 c, u16 n);
void hx_box_place(u16 y, u16 lines);

#define REG(a)        (*(volatile u8 *)(a))
#define REG_CGADD     REG(0x002121)
#define REG_CGDATA    REG(0x002122)

#define RING     7          /* rows of 30 characters, 56 lines */
#define SPLIT    91         /* ring characters before VRAM jumps to BG2's rows */
#define LINE     12         /* a line of text, in pixels */
#define LINES    4          /* lines the box shows */
#define BUDGET   60         /* characters sent a frame: 960 bytes */
/* the seats: left at sprite tile 426 (bank 1, row 10, column 10) and palette
 * 3, right at tile 420 (column 4) and palette 2 */
static const u16 seat_vram[2] = { 0x7AA0, 0x7A40 };
static const u16 seat_pal[2]  = { 176, 160 };
static const u8  seat_tile[2] = { 170, 164 };
static const u8  seat_attr[2] = { 0x37, 0x35 };    /* priority 3, its palette, sprite bank 1 */
static const u16 seat_x[2]    = { 8, 200 };

/* a 16x16 sprite with its top left on (x, y), and no mask */
static const u8 face_frm[8] = { 16, 16, 0, 0, 0, 0, 0, 0 };

static u32 text_at, frm_at;
static const u16 *op;
static u16 st, pen, line_y, vis, sc, scroll_left;
static u16 face_side, face_slot, face_shown, box_y, box_lines, fk;
static u16 face_in[2], face_want[2];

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

/* what changed in the canvas, up to BUDGET characters, by the queue, and
 * the map entries that show them */
static void upload(void) {
    u16 r, a, n, t, k, sent, all;
    sent = 0;
    for (r = 0; r < RING; r++) {
        a = hx_box_dmin[r];
        if (a > hx_box_dmax[r]) continue;
        n = (u16) (hx_box_dmax[r] - a + 1);
        if (sent + n > BUDGET) return;
        sent += n;
        all = n;
        t = (u16) (r * 30 + a);
        if (t < SPLIT && t + n > SPLIT) {
            k = (u16) (SPLIT - t);
            if (hx_box_send(t, k)) return;
            t = SPLIT;
            n -= k;
        }
        if (hx_box_send(t, n)) return;      /* the queue's full: next frame */
        hx_box_live(r, a, all);
        hx_box_dmin[r] = 255;
        hx_box_dmax[r] = 0;
    }
}

/* every ring row back to fill, the scroll back to the top: the map shows
 * plain fill everywhere at the next vblank */
static void page(void) {
    u16 r;
    for (r = 0; r < RING; r++) hx_box_clear_row(r);
    sc = 0;
    hx_box_fine = 0;
    vis = 0;
    scroll_left = 0;
    hx_box_ring(0);
}

/* the text up a pixel. Past a row, the row that left the top is cleared
 * before it comes round at the bottom, in the same vblank as the map */
static void step(void) {
    u16 r;
    sc++;
    if (sc == RING * 8) sc = 0;
    hx_box_fine = sc & 7;
    if (!(sc & 7)) {
        r = sc >> 3;
        hx_box_clear_row(r ? (u16) (r - 1) : (u16) (RING - 1));
        hx_box_ring(r);
    }
}

/* each seat's 9 sprites, moving with the box: a row shows once the box is
 * open past its top line, so sliding up from the screen's bottom brings the
 * faces up with it, and nothing ever sits below line 224 to wrap round */
static void face_place(void) {
    u16 s, i, j, x0, y0, on, seat;
    if (!face_side && !face_shown) return;
    face_shown = face_side;
    y0 = (u16) (box_y + 8);
    fk = face_slot;
    for (s = 0; s < 2; s++) {
        seat = (u16) (face_side & (1 << s));
        x0 = seat_x[s];
        for (i = 0; i < 3; i++)
        for (j = 0; j < 3; j++) {
            on = seat && face_in[s] && 8 + (i << 4) < box_lines;
            hx_act[fk].x = (s16) (x0 + (j << 4));
            hx_act[fk].y = (s16) (y0 + (i << 4));
            hx_act[fk].z = 0;
            hx_act[fk].frame = (u16) frm_at;
            hx_act[fk].frame_hi = (u8) (frm_at >> 16);
            hx_act[fk].flags = on ? (HX_AE_F_ACTIVE | HX_AE_F_FIXED | HX_AE_F_LOCKED | HX_AE_F_PINNED) : 0;
            hx_act[fk].layer = 0;
            hx_act[fk].mask = 0;
            hx_act[fk].tile = (u8) (seat_tile[s] + (i << 5) + (j << 1));
            hx_act[fk].attr = seat_attr[s];
            hx_act[fk].size = 1;
            fk++;
        }
    }
}

void hx_box_init(u16 top, u16 bottom, u16 text, u16 shadow) {
    u16 i, r, g, b;
    hx_box_vram();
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
    st = HX_BOX_END;
    face_side = 0;
    face_shown = 0;
    face_slot = 0;
    hx_box_side = 0;
    hx_box_fine = 0;
    sc = 0;
    vis = 0;
    scroll_left = 0;
    face_in[0] = 0;
    face_in[1] = 0;
    face_want[0] = 0;
    face_want[1] = 0;
    hx_box_frame();
    hx_box_ring(0);
    frm_at = hx_data_alloc(8UL);
    if (frm_at) {
        hx_data_copy(hx_psram_addr(face_frm), frm_at, 8);
        hx_data_flush();
    }
}

void hx_box_font(u16 bank) {
    hx_box_fbank = bank;
}

void hx_box_text(u32 at) {
    text_at = at;
}

void hx_box_slots(u16 first) {
    face_slot = first;
}

u16 hx_box_say(u16 n) {
    const u8 *h;
    h = (const u8 *) text_at;
    op = (const u16 *) (text_at + rd32(h, (u16) (8 + (n << 2))));
    face_side = op[0];
    face_want[0] = op[1];
    face_want[1] = op[2];
    op += 3;
    hx_box_side = face_side;
    page();
    st = HX_BOX_BUSY;
    face_place();
    return (u16) ((hx_box_wants(HX_BOX_LEFT) ? HX_BOX_LEFT : 0) | (hx_box_wants(HX_BOX_RIGHT) ? HX_BOX_RIGHT : 0));
}

u16 hx_box_wants(u16 seat) {
    u16 s;
    s = seat == HX_BOX_RIGHT ? 1 : 0;
    if (!(face_side & seat) || face_want[s] == face_in[s]) return 0;
    return face_want[s];
}

const char *hx_box_face_name(u16 face) {
    const u8 *h;
    h = (const u8 *) text_at;
    return (const char *) (text_at + rd32(h, (u16) (8 + ((rd16(h, 4) + face - 1) << 2))));
}

void hx_box_face(u16 seat, u16 face, u32 src) {
    u16 r, s;
    const u16 *p;
    s = seat == HX_BOX_RIGHT ? 1 : 0;
    for (r = 0; r < 6; r++)
        hx_vq_add((u16) (seat_vram[s] + (r << 8)), src + (u32) (r * 192), 192, HX_VQ_WORDS);
    if (hx_pal_bytes > 24) {
        p = (const u16 *) (src + 1152UL);
        for (r = 0; r < 16; r++) hx_palette[seat_pal[s] + r] = p[r];
    } else {
        hx_map_cgram(seat_pal[s], src + 1152UL, 32);
    }
    face_in[s] = face;
    face_place();
}

void hx_box_show(u16 y, u16 lines) {
    hx_box_place(y, lines);
    box_y = y;
    box_lines = lines;
    face_place();
}

u16 hx_box_run(u16 glyphs) {
    u16 w, steps;
    if (st == HX_BOX_BUSY) {
        if (scroll_left) {
            steps = glyphs >= 4 ? 2 : 1;
            while (steps && scroll_left) {
                step();
                scroll_left--;
                steps--;
            }
            if (!scroll_left) vis = LINES - 1;
        } else {
            while (glyphs) {
                w = *op;
                if (w < 0x8000) {
                    op++;
                    if (w) pen += hx_box_glyph(w, pen, line_y);
                    glyphs--;
                } else if (w < 0xFFF0) {
                    if (vis == LINES) {         /* the box is full: up a line first */
                        scroll_left = LINE;
                        break;
                    }
                    line_y = (u16) (sc + vis * LINE);
                    if (line_y >= RING * 8) line_y -= RING * 8;
                    vis++;
                    pen = w & 0x7FFF;
                    op++;
                } else if (w == 0xFFFE) {
                    op++;
                    st = HX_BOX_WAIT;
                    break;
                } else if (w == 0xFFFD) {
                    op++;
                    page();
                    break;
                } else {
                    st = HX_BOX_END;
                    break;
                }
            }
        }
    }
    upload();
    return st;
}

void hx_box_next(void) {
    if (st == HX_BOX_WAIT) st = HX_BOX_BUSY;
}
