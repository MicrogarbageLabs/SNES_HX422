/* ============================================================
 *  hx422_vq1 -- what fits in vblank through the video queue.
 *
 *  Each row runs one list for a second with the screen on, as a game would:
 *  OAM, then the list, from PSRAM, with the scroll after it. Then it stops
 *  the screen, reads VRAM back and compares every byte.
 *
 *    the row's list      K = KB of animated block, S = strips, C = 16x24
 *                        characters at 3 DMAs each, T = lone 16x16 tiles.
 *                        8S is 4S as map.asm can send it: each strip split
 *                        in two where it wraps the tilemap. 12S is that on
 *                        three layers, and 13S adds a DMA the size of a
 *                        zone's liquid palettes: the true worst case. 17T is
 *                        as many lone tiles as map.asm sends in a vblank,
 *                        two DMAs each, and 24T is past that, to see how far.
 *                        E4 blanks 4 lines top and bottom, and P sends the
 *                        whole 512-byte palette as well. 6T 8C P is a turn of
 *                        tiles and a group of characters, and 9C the hero too
 *    END                 the latest scanline it finished on; 262+ is past
 *                        the end of vblank
 *    LEFT                lines of vblank to spare, about 164 B each
 *    OK / LOST           whether all of it reached VRAM
 *
 *  Pass: the design's rows read OK, and LOST appears only once the list is
 *  too big, with END at 262 or more. Bytes = LEFT x 164 is what's spare.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "build_id.h"

#define REG(a)       (*(volatile u8 *)(a))
#define REG_INIDISP  REG(0x002100)
#define REG_VMAIN    REG(0x002115)
#define REG_VMADDL   REG(0x002116)
#define REG_VMADDH   REG(0x002117)
#define REG_VMDATAL  REG(0x002139)
#define REG_VMDATAH  REG(0x00213A)

#define SRC_SIZE 8192
#define CART_RAM 0xC80000UL     /* the default cart RAM bank */

/* where each kind goes: all outside the text's map and font */
#define V_BLOCK  0x2000
#define V_LONE   0x4000
#define V_ROWS   0x6000
#define V_COLS   0x6400
#define V_CHARS  0x7000

typedef struct {
    const char *name;
    u16 block, strips, chars, lone, ext, pal;
} testcase;

static const testcase cases[] = {
    { "EMPTY     ",    0, 0, 0,  0, 0, 0 },
    { "3K        ", 3072, 0, 0,  0, 0, 0 },
    { "5.5K      ", 5632, 0, 0,  0, 0, 0 },
    { "6K        ", 6144, 0, 0,  0, 0, 0 },
    { "4S        ",    0, 4, 0,  0, 0, 0 },
    { "6C        ",    0, 0, 6,  0, 0, 0 },
    { "12T       ",    0, 0, 0, 12, 0, 0 },
    { "3K 13S 6C ", 3072, 13, 6, 0, 0, 0 },
    { "17T 13S 6C",    0, 13, 6, 17, 0, 0 },
    { "24T 13S 6C",    0, 13, 6, 24, 0, 0 },
    { "E4 6K     ", 6144, 0, 0,  0, 4, 0 },
    { "E4 7K     ", 7168, 0, 0,  0, 4, 0 },
    { "E4 17T  P ",    0, 13, 6, 17, 4, 1 },
    { "E4 21T  P ",    0, 13, 6, 21, 4, 1 },
    { "E4 24T    ",    0, 13, 6, 24, 4, 0 },
    { "E4 24T  P ",    0, 13, 6, 24, 4, 1 },
    { "6T 8C P   ",    0, 12, 8,  6, 0, 1 },
    { "6T 9C P   ",    0, 12, 9,  6, 0, 1 }
};
#define CASES 18

u8 src_a[SRC_SIZE], src_b[SRC_SIZE];

/* one row's list, kept to check it afterwards */
u16 e_vram[HX_VQ_MAX], e_off[HX_VQ_MAX], e_len[HX_VQ_MAX], e_vmain[HX_VQ_MAX];
u16 e_n, used;

extern u8 hx_vq_opts;

u16 full;

static void entry(u16 vram, u16 len, u16 vmain)
{
    e_vram[e_n] = vram;
    e_off[e_n] = used;
    e_len[e_n] = len;
    e_vmain[e_n] = vmain;
    e_n++;
    used += len;
}

static void make_list(const testcase *c)
{
    u16 i, r, n;
    e_n = 0;
    used = 0;
    if (c->block) entry(V_BLOCK, c->block, HX_VQ_WORDS);
    n = c->strips > 4 ? 32 : 64;
    for (i = 0; i < c->strips; i++) {
        if (i & 1) entry(V_COLS + (i >> 1), n, HX_VQ_COLUMN);
        else entry(V_ROWS + (i << 5), n, HX_VQ_WORDS);
    }
    for (i = 0; i < c->chars; i++)
        for (r = 0; r < 3; r++)
            entry(V_CHARS + ((i & 7) << 5) + ((i >> 3) << 10) + (r << 8), 64, HX_VQ_WORDS);
    for (i = 0; i < c->lone; i++)
        for (r = 0; r < 2; r++)
            entry(V_LONE + ((i & 7) << 5) + ((i >> 3) << 9) + (r << 8), 64, HX_VQ_WORDS);
}

static void queue(u16 flip)
{
    u16 i;
    u32 base, a;
    base = CART_RAM;
    if (flip) base += (u16) src_b;
    else base += (u16) src_a;
    while (hx_vq_begin()) hx_wait_vblank();
    if (hx_pal_bytes > 24) hx_vq_opts |= 0x10;
    for (i = 0; i < e_n; i++) {
        a = base;
        a += e_off[i];
        if (hx_vq_add(e_vram[i], a, e_len[i], e_vmain[i])) full = 1;
    }
    hx_vq_scroll(0, 0x3FF, 0, 0x3FF);
    hx_vq_arm();
}

/* in forced blank: every byte of the list against what it was sent */
static u16 lost(u16 flip)
{
    u16 i, j, n, off, bad = 0;
    const u8 *s;
    if (flip) s = src_b;
    else s = src_a;
    for (i = 0; i < e_n; i++) {
        off = e_off[i];
        n = e_len[i];
        REG_VMAIN = (u8) e_vmain[i];
        REG_VMADDL = (u8) e_vram[i];
        REG_VMADDH = (u8) (e_vram[i] >> 8);
        j = REG_VMDATAL;            /* the dummy read */
        j = REG_VMDATAH;
        for (j = 0; j < n; j += 2) {
            if (REG_VMDATAL != s[off + j]) bad++;
            if (REG_VMDATAH != s[off + j + 1]) bad++;
        }
    }
    REG_VMAIN = 0x80;
    return bad;
}

static void print3(u16 x, u16 y, u16 v)
{
    char b[4];
    b[0] = (char) ('0' + (v / 100) % 10);
    b[1] = (char) ('0' + (v / 10) % 10);
    b[2] = (char) ('0' + v % 10);
    b[3] = 0;
    hx_text_print(x, y, b);
}

int main(void)
{
    u16 c, f, i, line, worst, bad, flip, y;

    hx_text_init();
    hx_text_print(1, 1, "VQ1 ENTERED PARTWAY");
    hx_text_print(24, 1, HX_BUILD);
    hx_text_print(1, 3, "LIST        END  LEFT");
    if (!hx_sig_ok) { hx_text_screen_on(); hx_fail("NO HX-422 CORE", 0); }

    for (i = 0; i < SRC_SIZE; i++) {
        src_a[i] = (u8) (i ^ (i >> 8));
        src_b[i] = (u8) ~src_a[i];
    }
    hx_palette[0] = 0;
    for (i = 1; i < 256; i++) hx_palette[i] = 0x7FFF;
    hx_text_screen_on();
    hx_wait_vblank();
    REG_INIDISP = 0x80;         /* direct text: only in forced blank */

    for (c = 0; c < CASES; c++) {
        y = (u16) (5 + c);
        hx_text_print(1, y, cases[c].name);
        hx_wait_vblank();
        REG_INIDISP = 0x0F;
        make_list(&cases[c]);
        hx_pal_bytes = cases[c].pal ? 512 : 24;
        if (cases[c].ext) hx_vblank_extend(cases[c].ext, 0x0F);
        worst = 0;
        flip = 0;
        full = 0;
        for (f = 0; f < 64; f++) {
            flip = (u16) (f & 1);
            queue(flip);
            hx_wait_vblank();
            line = hx_vq_end_line();
            if (line < 100) line += 262;        /* wrapped: past vblank */
            if (f >= 4 && line > worst) worst = line;
        }
        if (cases[c].ext) hx_vblank_extend(0, 0x80);
        else REG_INIDISP = 0x80;
        hx_pal_bytes = 24;
        bad = lost(flip);
        print3(13, y, worst);
        i = (u16) (262 + cases[c].ext);     /* the picture comes back at line N */
        print3(18, y, worst < i ? (u16) (i - worst) : 0);
        hx_text_print(23, y, full ? "FULL" : bad ? "LOST" : "OK");
    }
    hx_text_print(1, 24, "DONE");
    hx_wait_vblank();
    REG_INIDISP = 0x0F;
    for (;;) hx_wait_vblank();
    return 0;
}
