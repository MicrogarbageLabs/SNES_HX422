/* ============================================================
 *  hx422_m1 — the hardware multiplier (core rev 0.35).
 *
 *  Checks every product the multiplier offers against a shift-and-add
 *  multiply done here on the 65816, which shares nothing with the
 *  hardware or the compiler's own multiply:
 *    - EDGES: 12 edge operands (0, 1, -1, -32768, 32767, ...) against
 *      each other, every view (unsigned, signed, both >> 8 and >> 16);
 *    - RANDOM: 64 pairs from an LFSR every frame, forever.
 *  Then times 256 multiplies three ways: the hardware, the compiler's
 *  32-bit multiply, and the shift-and-add.
 *
 *  Pass: EDGES FAIL 0000 and RANDOM FAIL 0000 while RANDOM OK counts up.
 *  A failure shows the operands, what the hardware gave and what it should.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "build_id.h"

u16 edge_ok, edge_fail, rnd_ok, rnd_fail;
u16 lfsr;
u16 bad_a, bad_b, bad_what;
u32 bad_got, bad_want;
u32 t_hw, t_cc, t_sw;
s32 sink;

static const u16 edges[12] = {
    0x0000, 0x0001, 0xFFFF, 0x8000, 0x7FFF, 0x0002,
    0x0100, 0x00FF, 0x8001, 0xFF00, 0x5555, 0xAAAA
};

static void halt(void) {
    for (;;) hx_wait_vblank();
}

static u32 soft_mulu(u16 a, u16 b) {
    u32 r = 0, x = a;
    while (b) {
        if (b & 1) r += x;
        x <<= 1;
        b >>= 1;
    }
    return r;
}

static u32 soft_muls(u16 a, u16 b) {
    u16 neg = 0;
    u32 r;
    if (a & 0x8000) { a = (u16)(0 - a); neg ^= 1; }
    if (b & 0x8000) { b = (u16)(0 - b); neg ^= 1; }
    r = soft_mulu(a, b);
    return neg ? (u32)0 - r : r;
}

static u16 next(void) {
    lfsr = (lfsr >> 1) ^ ((u16)(0 - (lfsr & 1)) & 0xB400);
    return lfsr;
}

static u16 note(u16 what, u16 a, u16 b, u32 got, u32 want) {
    if (got == want) return 0;
    bad_what = what; bad_a = a; bad_b = b; bad_got = got; bad_want = want;
    return 1;
}

/* all six views of one pair; returns how many were wrong */
static u16 check(u16 a, u16 b, u16 all) {
    u32 wu = soft_mulu(a, b), ws = soft_muls(a, b);
    u16 f;
    HX_MUL_A = a;
    HX_MUL_B = b;
    f = note(1, a, b, HX_MUL_U32, wu);
    f += note(2, a, b, HX_MUL_S32, ws);
    if (all) {
        f += note(3, a, b, HX_MUL_U_88, (u16)(wu >> 8));
        f += note(4, a, b, HX_MUL_U_HI, (u16)(wu >> 16));
        f += note(5, a, b, (u16)HX_MUL_S_88, (u16)(ws >> 8));
        f += note(6, a, b, (u16)HX_MUL_S_HI, (u16)(ws >> 16));
    }
    return f;
}

static void show_bad(void) {
    if (!bad_what) return;
    hx_text_print(1, 9, "LAST BAD");
    hx_text_hex8(10, 9, bad_what);
    hx_text_hex16(13, 9, bad_a);
    hx_text_hex16(18, 9, bad_b);
    hx_text_print(1, 10, "GOT");
    hx_text_hex16(6, 10, (u16)(bad_got >> 16));
    hx_text_hex16(10, 10, (u16)bad_got);
    hx_text_print(16, 10, "WANT");
    hx_text_hex16(21, 10, (u16)(bad_want >> 16));
    hx_text_hex16(25, 10, (u16)bad_want);
}

static void timings(void) {
    u32 t0;
    u16 i, a = 0x1234, b = 0xFEDC;

    t0 = hx_ticks();
    for (i = 0; i < 256; i++) sink = HX_MULS(a + i, b);
    t_hw = hx_ticks() - t0;

    t0 = hx_ticks();
    for (i = 0; i < 256; i++) sink = (s32)(s16)(a + i) * (s32)(s16)b;
    t_cc = hx_ticks() - t0;

    t0 = hx_ticks();
    for (i = 0; i < 256; i++) sink = (s32)soft_muls(a + i, b);
    t_sw = hx_ticks() - t0;
}

int main(void) {
    u16 i, j;

    hx_text_init();
    if (hx_sig_ok) hx_text_shadow_on();
    hx_text_print(1, 1, "M1 HARDWARE MULTIPLY");
    hx_text_print(22, 1, HX_BUILD);
    hx_text_screen_on();

    if (!hx_sig_ok || hx_core_rev < 35) {
        hx_text_print(1, 3, "NEEDS CORE REV 0.35+   REV");
        hx_text_hex8(28, 3, hx_core_rev);
        halt();
    }

    for (i = 0; i < 12; i++)
        for (j = 0; j < 12; j++) {
            if (check(edges[i], edges[j], 1)) edge_fail++;
            else edge_ok++;
        }

    timings();

    hx_text_print(1, 3, "EDGES   OK");
    hx_text_hex16(12, 3, edge_ok);
    hx_text_print(17, 3, "FAIL");
    hx_text_hex16(22, 3, edge_fail);
    hx_text_print(1, 4, "RANDOM  OK");
    hx_text_print(17, 4, "FAIL");

    hx_text_print(1, 6, "256 MULS, US IN HEX   HW");
    hx_text_hex16(26, 6, (u16)t_hw);
    hx_text_print(1, 7, "    C");
    hx_text_hex16(7, 7, (u16)t_cc);
    hx_text_print(13, 7, "SHIFT ADD");
    hx_text_hex16(23, 7, (u16)t_sw);
    show_bad();

    lfsr = 0xACE1;
    for (;;) {
        for (i = 0; i < 64; i++) {
            if (check(next(), next(), 0)) rnd_fail++;
            else rnd_ok++;
        }
        hx_text_hex16(12, 4, rnd_ok);
        hx_text_hex16(22, 4, rnd_fail);
        show_bad();
        hx_wait_vblank();
    }
    return 0;
}
