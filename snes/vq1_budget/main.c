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
 *                        zone's liquid palettes: the true worst case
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
    u16 block, strips, chars, lone;
} testcase;

static const testcase cases[] = {
    { "EMPTY     ",    0, 0, 0,  0 },
    { "1K        ", 1024, 0, 0,  0 },
    { "3K        ", 3072, 0, 0,  0 },
    { "4K        ", 4096, 0, 0,  0 },
    { "5K        ", 5120, 0, 0,  0 },
    { "5.5K      ", 5632, 0, 0,  0 },
    { "6K        ", 6144, 0, 0,  0 },
    { "4S        ",    0, 4, 0,  0 },
    { "6C        ",    0, 0, 6,  0 },
    { "12T       ",    0, 0, 0, 12 },
    { "3K 4S 6C  ", 3072, 4, 6,  0 },
    { "3K 8S 6C  ", 3072, 8, 6,  0 },
    { "3K 12S 6C ", 3072, 12, 6, 0 },
    { "3K 13S 6C ", 3072, 13, 6, 0 },
    { "4K 4S 3C  ", 4096, 4, 3,  0 },
    { "5K 4S     ", 5120, 4, 0,  0 }
};
#define CASES 16

u8 src_a[SRC_SIZE], src_b[SRC_SIZE];

/* one row's list, kept to check it afterwards */
u16 e_vram[HX_VQ_MAX], e_off[HX_VQ_MAX], e_len[HX_VQ_MAX], e_vmain[HX_VQ_MAX];
u16 e_n, used;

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
            entry(V_CHARS + (i << 5) + (r << 8), 64, HX_VQ_WORDS);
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
    for (i = 0; i < e_n; i++) {
        a = base;
        a += e_off[i];
        hx_vq_add(e_vram[i], a, e_len[i], e_vmain[i]);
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
    hx_text_screen_on();
    hx_wait_vblank();
    REG_INIDISP = 0x80;         /* direct text: only in forced blank */

    for (c = 0; c < CASES; c++) {
        y = (u16) (5 + c);
        hx_text_print(1, y, cases[c].name);
        hx_wait_vblank();
        REG_INIDISP = 0x0F;
        make_list(&cases[c]);
        worst = 0;
        flip = 0;
        for (f = 0; f < 64; f++) {
            flip = (u16) (f & 1);
            queue(flip);
            hx_wait_vblank();
            line = hx_vq_end_line();
            if (line < 100) line += 262;        /* wrapped: past vblank */
            if (f >= 4 && line > worst) worst = line;
        }
        REG_INIDISP = 0x80;
        bad = lost(flip);
        print3(13, y, worst);
        print3(18, y, worst < 262 ? (u16) (262 - worst) : 0);
        hx_text_print(23, y, bad ? "LOST" : "OK");
    }
    hx_text_print(1, 22, "DONE");
    hx_wait_vblank();
    REG_INIDISP = 0x0F;
    for (;;) hx_wait_vblank();
    return 0;
}
