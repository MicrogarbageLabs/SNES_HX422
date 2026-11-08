/* ============================================================
 *  hx422_c3 -- C3: the 3D core, step 1 (docs/3d-core.md): swap it in
 *  (fpga_hx422_3d.bi3, build-fpga -Core3D, in this ROM's folder), check
 *  it's a 3D core, write and read back every byte of its windows, check
 *  what it keeps from the 2D core (the multiplier, the mixer, the ARM),
 *  and swap back.
 *
 *  Rows (OK or NO, then a value):
 *    2D CORE       $2808 isn't '3' (the mark only the 3D core has)
 *    TO 3D         the swap, its ms
 *    3D MARK       '3' 'D' at $2808, $3C20 bit 7; the value: the interface revision
 *    TABLE 2K      $3400-$3BFF, the sprite table (no slot MOVES: the engine would move it)
 *    PAGE          $3C21-$3C2F and $3CF0-$3CFF, apart
 *    TABLES 2K     $32:6000-$67FF, presets to animation state
 *    RESULTS       $32:6800-$69FF, all 0 (read-only until the engine)
 *    MULTIPLIER    $3C30: 1234 x 5678 (hex), unsigned and signed
 *    AUDIO         hx_audio_init on the 3D core, the mixer on
 *    PING          the ARM
 *    TO 2D         the swap back (the game's own core), its ms
 *    2D AGAIN      the mark gone, the signature back
 *    PING          the ARM, again
 *  Pass: every row OK, ALL OK at the bottom (green). The first failure
 *  shows the address and the byte read, then the byte wanted.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "hx422_int.h"
#include "hx_audio.h"
#include "hx_internal.h"
#include "build_id.h"

#define REG(a)        (*(volatile u8 *)(a))
#define REG_INIDISP   REG(0x002100)
#define REG_HVBJOY    REG(0x004212)
#define REG_CGADD     REG(0x002121)
#define REG_CGDATA    REG(0x002122)

u16 fails;
u32 bad_at;
u8 bad_got, bad_want;

static void bprint(u16 x, u16 y, const char *t) {
    REG_INIDISP = 0x8F; hx_text_print(x, y, t); REG_INIDISP = 0x0F;
}
static void bhex16(u16 x, u16 y, u16 v) {
    REG_INIDISP = 0x8F; hx_text_hex16(x, y, v); REG_INIDISP = 0x0F;
}
static void bdec4(u16 x, u16 y, u16 v) {
    if (v > 9999) v = 9999;
    REG_INIDISP = 0x8F; hx_text_dec2(x, y, v / 100); hx_text_dec2(x + 2, y, v % 100); REG_INIDISP = 0x0F;
}

static void backdrop(u16 c) {
    while (REG_HVBJOY & 0x80) ;
    while (!(REG_HVBJOY & 0x80)) ;
    REG_CGADD = 0;
    REG_CGDATA = (u8)c;
    REG_CGDATA = (u8)(c >> 8);
}

static void step(u16 row, u16 ok, u16 v) {
    bprint(24, row, ok ? "OK" : "NO");
    bhex16(27, row, v);
    if (!ok) fails++;
}

/* the patterns: a byte per window and position. What the engine changes on its own is left
 * alone, so a core that already steps the world (the PC emulator's; later the cart's) still
 * reads back what was written: a slot's flags without MOVES (it would move the slot), an
 * animation state's control without RESTART (the core clears it) */
static u8 pat(u16 i, u16 w) {
    u8 v = (u8)(i * 37 + (i >> 8) * 13 + w * 101);
    if (w == 1 && (i & 31) == 17) v &= 0xBF;
    if (w == 4 && i >= 0x500 && i < 0x600 && (i & 3) == 1) v &= 0xFD;
    return v;
}

/* write n bytes at p with window w's pattern, read them back; the bad ones counted */
static u16 window(volatile u8 *p, u32 base, u16 n, u16 w) {
    u16 i, bad = 0;
    u8 g;
    for (i = 0; i < n; i++) p[i] = pat(i, w);
    for (i = 0; i < n; i++) {
        g = p[i];
        if (g != pat(i, w)) {
            if (!bad && !fails) { bad_at = base + i; bad_got = g; bad_want = pat(i, w); }
            bad++;
        }
    }
    return bad;
}

int main(void) {
    u16 s, ms, e, i;
    u32 pu;
    s32 ps;
    volatile u8 *tbl, *pg, *pg2, *inp, *res;

    tbl = (volatile u8 *)0x003400UL;
    pg  = (volatile u8 *)0x003C21UL;
    pg2 = (volatile u8 *)0x003CF0UL;
    inp = (volatile u8 *)0x326000UL;
    res = (volatile u8 *)0x326800UL;

    hx_text_init();
    hx_text_print(1, 1, "HX422 C3 THE 3D CORE");
    hx_text_print(22, 1, HX_BUILD);
    if (!hx_sig_ok || hx_core_rev < 60) {
        hx_text_print(1, 3, "NEEDS THE HX-422 CORE 0.60");
        hx_text_screen_on();
        for (;;) hx_wait_vblank();
    }
    hx_text_print(1, 3,  "2D CORE");
    hx_text_print(1, 4,  "TO 3D        MS");
    hx_text_print(1, 5,  "3D MARK");
    hx_text_print(1, 6,  "TABLE 2K");
    hx_text_print(1, 7,  "PAGE");
    hx_text_print(1, 8,  "TABLES 2K");
    hx_text_print(1, 9,  "RESULTS");
    hx_text_print(1, 10, "MULTIPLIER");
    hx_text_print(1, 11, "AUDIO");
    hx_text_print(1, 12, "PING");
    hx_text_print(1, 13, "TO 2D        MS");
    hx_text_print(1, 14, "2D AGAIN");
    hx_text_print(1, 15, "PING");
    hx_text_screen_on();
    backdrop(0x5000);                        /* blue: running */

    step(3, REG(0x002808) != '3', REG(0x002808));

    /* ---- into the 3D core ---- */
    s = hx_core_swap("fpga_hx422_3d.bi3", &ms);
    bdec4(8, 4, ms);
    step(4, s == 0 && hx_sig_ok && hx_core_rev >= 60, s);
    step(5, REG(0x002808) == '3' && REG(0x002809) == 'D' && (REG(0x003C20) & 0x80) != 0,
         ((u16)REG(0x00280A) << 8) | REG(0x00280B));

    e = window(tbl, 0x003400UL, 2048, 1);
    step(6, e == 0, e);
    e = window(pg, 0x003C21UL, 15, 2);
    e += window(pg2, 0x003CF0UL, 16, 3);
    for (i = 0; i < 15; i++) if (pg[i] != pat(i, 2)) e++;   /* the upper half didn't land on the lower */
    step(7, e == 0, e);
    e = window(inp, 0x326000UL, 2048, 4);
    step(8, e == 0, e);
    e = 0;
    for (i = 0; i < 512; i++) { res[i] = 0x5A; if (res[i]) e++; }
    step(9, e == 0, e);

    REG(0x003C30) = 0x34; REG(0x003C31) = 0x12;     /* A = $1234 */
    REG(0x003C32) = 0x78; REG(0x003C33) = 0x56;     /* B = $5678 */
    pu = (u32)REG(0x003C34) | ((u32)REG(0x003C35) << 8) | ((u32)REG(0x003C36) << 16) | ((u32)REG(0x003C37) << 24);
    ps = (s32)((u32)REG(0x003C38) | ((u32)REG(0x003C39) << 8) | ((u32)REG(0x003C3A) << 16) | ((u32)REG(0x003C3B) << 24));
    step(10, pu == 0x06260060UL && ps == 0x06260060L, (u16)(pu >> 16));

    REG(0x003C72) = 5;                       /* a fresh core: the SRAM's access length is the game's */
    s = hx_audio_init();
    step(11, s == 0 && (REG(0x003C99) & 1), s);
    step(12, hx_ping(0x1234) == 0xCBED, hx_cmd_status);

    /* ---- and back ---- */
    s = hx_core_swap("", &ms);
    bdec4(8, 13, ms);
    step(13, s == 0 && hx_sig_ok && hx_core_rev >= 60, s);
    step(14, REG(0x002808) != '3', REG(0x002808));
    step(15, hx_ping(0x4321) == 0xDEBC, hx_cmd_status);

    if (fails == 0) {
        bprint(1, 18, "ALL OK");
        backdrop(0x03E0);
    } else {
        bprint(1, 18, "FAILS");
        bhex16(8, 18, fails);
        if (bad_at) {
            bprint(1, 19, "AT");
            bhex16(4, 19, (u16)(bad_at >> 16));
            bhex16(8, 19, (u16)bad_at);
            bhex16(14, 19, ((u16)bad_got << 8) | bad_want);
        }
        backdrop(0x001F);
    }
    for (;;) hx_wait_vblank();
    return 0;
}
