/* ============================================================
 *  hx422_f1 — F1 gate ROM: the staging copier (core rev 0.31).
 *
 *  The copier fills the 8,704-byte DMA window ($30:6000-7FFF and
 *  $31:6000-61FF) from PSRAM, which is how the FMV player will feed each
 *  vblank. Checked:
 *
 *    - one copy is byte-exact through the whole window, from a source in
 *      the ring's banks that crosses a 64 KB boundary, and how long it took;
 *    - a second copy replaces all of the first;
 *    - a minute of copies, alternating sources, with the CPU's own ROM
 *      reads checked between them;
 *    - the SNES DMA reads the window into VRAM correctly (what the player
 *      does with it);
 *    - copies running over and over while the card reads a 256 KB file into
 *      PSRAM: both the window and the file must come out exact, and the
 *      retry count must say the SD DMA really did interrupt copies.
 *
 *  Phase colours: 1 red seed, 2 green single copies, 3 yellow the long
 *  loop, 4 magenta VRAM, 5 orange with the card, 6 cyan verdict, 7 black.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "build_id.h"

#define REG_INIDISP   (*(volatile u8 *)0x002100)
#define REG_HVBJOY    (*(volatile u8 *)0x004212)
#define REG_CGADD     (*(volatile u8 *)0x002121)
#define REG_CGDATA    (*(volatile u8 *)0x002122)
#define REG_VMAIN     (*(volatile u8 *)0x002115)
#define REG_VMADD     (*(volatile u16 *)0x002116)
#define REG_VMDATARDL (*(volatile u8 *)0x002139)
#define REG_VMDATARDH (*(volatile u8 *)0x00213A)
#define REG_MDMAEN    (*(volatile u8 *)0x00420B)
#define REG_DMAP2     (*(volatile u8 *)0x004320)
#define REG_BBAD2     (*(volatile u8 *)0x004321)
#define REG_A1T2      (*(volatile u16 *)0x004322)
#define REG_A1B2      (*(volatile u8 *)0x004324)
#define REG_DAS2      (*(volatile u16 *)0x004325)

#define P_A      0x40FE00UL      /* the ring's banks, across a 64 KB step */
#define P_B      0x523402UL      /* somewhere else */
#define P_FILE   0x600000UL      /* where the card's file lands */
#define FILE_LEN 262144UL        /* long enough for hundreds of copies */
#define ROUNDS   600             /* about a minute */
#define VRAM_AT  0x4000          /* clear of the text layer */

u16 fails;
u16 frame_count;

/* Assigned in main: 816-tcc drops the bank from a static pointer
 * initialiser, and indexing doesn't carry into the bank, so the seed for A
 * is written through two pointers either side of the 64 KB step. */
static u8 *a_lo;                 /* $40:FE00, the first 512 bytes */
static u8 *a_hi;                 /* $41:0000, the rest */
static u8 *b_src;
static u8 *w0;                   /* window bytes 0-8191 */
static u8 *w1;                   /* window bytes 8192-8703 */
static u8 *romp;
static u8 *fbank[4];

static u8 patA(u16 i) { return (u8)(i * 5 + 1 + (i >> 8)); }
static u8 patB(u16 i) { return (u8)((i * 7) ^ (i >> 8) ^ 0x3C); }
static u8 pat(u16 which, u16 i) { return which ? patB(i) : patA(i); }
/* the card's file: byte b*65536 + j, as build-rom.ps1 writes it */
static u8 fpat(u16 b, u16 j) { return (u8)((j * 11 + 5 + b * 29) ^ (j >> 8)); }

static void blanked_print(u16 x, u16 y, const char *t) {
    REG_INIDISP = 0x8F; tm_print(x, y, t); REG_INIDISP = 0x0F;
}
static void blanked_hex16(u16 x, u16 y, u16 v) {
    REG_INIDISP = 0x8F; tm_hex16(x, y, v); REG_INIDISP = 0x0F;
}
static void blanked_hex8(u16 x, u16 y, u16 v) {
    REG_INIDISP = 0x8F; tm_hex8(x, y, v); REG_INIDISP = 0x0F;
}
static void verdict(u16 y, u16 ok) {
    blanked_print(27, y, ok ? "OK" : "NO");
    if (!ok) fails++;
}

static void backdrop(u16 c) {
    while (REG_HVBJOY & 0x80) ;
    while (!(REG_HVBJOY & 0x80)) ;
    REG_CGADD = 0;
    REG_CGDATA = (u8)c;
    REG_CGDATA = (u8)(c >> 8);
}

static void phase(u16 n) {
    static const u16 col[8] = { 0x1400, 0x001F, 0x03E0, 0x03FF,
                                0x7C1F, 0x021F, 0x7FE0, 0x0000 };
    blanked_print(1, 2, "PHASE");
    blanked_hex8(7, 2, n);
    backdrop(col[n]);
}

/* every byte of the window against source `which` */
static u16 window_errs(u16 which) {
    u16 i, e = 0;
    for (i = 0; i < 8192; i++) if (w0[i] != pat(which, i)) e++;
    for (i = 0; i < 512; i++)  if (w1[i] != pat(which, 8192 + i)) e++;
    return e;
}


/* diag: the first bad sample anywhere in phase 3, read twice more */
u16 fb_set, fb_round, fb_idx, fb_which, cur_round;
u8  fb_got, fb_want, fb_re1, fb_re2;

static u8 win_byte(u16 i) { return i < 8192 ? w0[i] : w1[i - 8192]; }

static u16 window_sample_diag(u16 which) {
    u16 i, e = 0;
    u8 g;
    for (i = 0; i < 8704; i += 8) {
        g = win_byte(i);
        if (g != pat(which, i)) {
            e++;
            if (!fb_set) {
                fb_set = 1; fb_round = cur_round; fb_idx = i; fb_which = which;
                fb_got = g; fb_want = pat(which, i);
                fb_re1 = win_byte(i); fb_re2 = win_byte(i);
            }
        }
    }
    return e;
}

static u16 rom_sum(void) {
    u16 i, s = 0;
    for (i = 0; i < 2048; i++) s += romp[i];
    return s;
}

/* The player's path: DMA the window into VRAM (8,192 bytes from the first
 * bank, 512 from the second, as two channels' runs), then read VRAM back. */
static u16 vram_errs(u16 which) {
    u16 i, e = 0;
    u8 lo, hi;

    hx_wait_vblank();                    /* the handler is done for a frame */
    REG_INIDISP = 0x8F;
    REG_VMAIN = 0x80;
    REG_VMADD = VRAM_AT;
    REG_DMAP2 = 0x01;                    /* two registers, A to B */
    REG_BBAD2 = 0x18;                    /* $2118/$2119 */
    REG_A1T2  = 0x6000;
    REG_A1B2  = 0x30;
    REG_DAS2  = 8192;
    REG_MDMAEN = 0x04;
    REG_VMADD = VRAM_AT + 4096;
    REG_A1T2  = 0x6000;
    REG_A1B2  = 0x31;
    REG_DAS2  = 512;
    REG_MDMAEN = 0x04;

    REG_VMADD = VRAM_AT;
    lo = REG_VMDATARDL;                  /* discard a whole word: the first */
    hi = REG_VMDATARDH;                  /* pair repeats the prefetch */
    for (i = 0; i < 4352; i++) {
        lo = REG_VMDATARDL;
        hi = REG_VMDATARDH;
        if (lo != pat(which, i * 2) || hi != pat(which, i * 2 + 1)) {
            if (e == 0) {
                blanked_hex16(1, 13, i);
                REG_INIDISP = 0x8F;
                tm_hex8(6, 13, lo);  tm_hex8(9, 13, hi);
                tm_hex8(12, 13, pat(which, i * 2)); tm_hex8(15, 13, pat(which, i * 2 + 1));
            }
            e++;
        }
    }
    REG_INIDISP = 0x0F;
    return e;
}

int main(void) {
    u16 i, b, e, e2, want_sum, round, data_errs, rom_errs, stuck, us;
    u16 bad_a, bad_b, reread;
    u32 t0, t1;

    a_lo  = (u8 *)0x40FE00UL;
    a_hi  = (u8 *)0x410000UL;
    b_src = (u8 *)0x523402UL;
    w0    = (u8 *)0x306000UL;
    w1    = (u8 *)0x316000UL;
    romp  = (u8 *)0xC08000UL;
    fbank[0] = (u8 *)0x600000UL;
    fbank[1] = (u8 *)0x610000UL;
    fbank[2] = (u8 *)0x620000UL;
    fbank[3] = (u8 *)0x630000UL;

    tm_setup();
    tm_print(1, 1, "F1 BUILD");
    tm_print(10, 1, HX_BUILD);
    if (!hx_sig_ok || hx_core_rev < 31) {
        tm_print(1, 3, "NEEDS CORE 0 31 STAGING COPIER");
        tm_print(1, 4, "CORE REV");
        tm_dec2(10, 4, hx_core_rev);
        tm_screen_on();
        for (;;) ;
    }
    tm_print(1, 3, "CORE REV");
    tm_dec2(10, 3, hx_core_rev);
    tm_print(1, 5,  "COPY US");
    tm_print(1, 6,  "COPY A ERRS");
    tm_print(1, 7,  "COPY B ERRS");
    tm_print(1, 8,  "A AGAIN ERRS");
    tm_print(1, 9,  "ROUNDS");
    tm_print(1, 10, "DATA ROM ERRS");
    tm_print(1, 11, "STUCK");
    tm_print(1, 12, "VRAM ERRS");
    tm_print(1, 15, "WITH THE CARD");
    tm_print(1, 16, "LOAD");
    tm_print(1, 17, "COPIES RETRIES");
    tm_print(1, 18, "WINDOW ERRS");
    tm_print(1, 19, "FILE ERRS");
    tm_print(1, 20, "VBL  BAD");
    tm_print(1, 21, "FREE BAD");
    tm_screen_on();

    /* ---- 1. seed both sources; learn the ROM slab's sum ---- */
    phase(1);
    for (i = 0; i < 512; i++)  a_lo[i] = patA(i);
    for (i = 512; i < 8704; i++) a_hi[i - 512] = patA(i);
    for (i = 0; i < 8704; i++) b_src[i] = patB(i);
    want_sum = rom_sum();

    /* ---- 2. single copies, every byte checked ---- */
    phase(2);
    t0 = hx_ticks();
    hx_stage_fetch(P_A);
    t1 = hx_ticks();
    us = (u16)(t1 - t0);
    blanked_hex16(21, 5, us);
    e = window_errs(0);
    blanked_hex16(21, 6, e);  verdict(6, e == 0 && !hx_stage_stuck);
    hx_stage_fetch(P_B);
    e = window_errs(1);
    blanked_hex16(21, 7, e);  verdict(7, e == 0 && !hx_stage_stuck);
    hx_stage_fetch(P_A);
    e = window_errs(0);
    blanked_hex16(21, 8, e);  verdict(8, e == 0 && !hx_stage_stuck);

    /* ---- 3. a minute of copies, alternating, the ROM checked between ---- */
    phase(3);
    /* diag: the first half waits for vblank before each copy, the second
     * doesn't; each window is sampled twice (a different count means the
     * reads are flaky, not the copy) */
    data_errs = 0; rom_errs = 0; stuck = 0; fb_set = 0;
    for (b = 0; b < 2; b++) {
        bad_a = 0; bad_b = 0; reread = 0;
        for (round = 0; round < ROUNDS / 2; round++) {
            cur_round = round + b * (ROUNDS / 2);
            if (b == 0) hx_wait_vblank();
            frame_count++;
            /* not a ?: -- 816-tcc types that as 16 bits and drops the bank */
            if (round & 1) hx_stage_fetch(P_B); else hx_stage_fetch(P_A);
            if (hx_stage_stuck) stuck++;
            e = window_sample_diag(round & 1);
            e2 = window_sample_diag(round & 1);
            if (e != e2) reread++;
            if (e) { if (round & 1) bad_b++; else bad_a++; }
            data_errs += e;
            if (rom_sum() != want_sum) rom_errs++;
            if ((round & 15) == 15) {
                blanked_hex16(21, 9, cur_round + 1);
                blanked_hex16(16, 10, data_errs);
                blanked_hex16(21, 10, rom_errs);
                blanked_hex16(21, 11, stuck);
            }
        }
        blanked_hex16(11, 20 + b, bad_a);
        blanked_hex16(16, 20 + b, bad_b);
        blanked_hex16(21, 20 + b, reread);
    }
    if (fb_set) {
        REG_INIDISP = 0x8F;
        tm_hex16(1, 14, fb_round); tm_hex16(6, 14, fb_idx);
        tm_hex8(11, 14, fb_got);   tm_hex8(14, 14, fb_want);
        tm_hex8(17, 14, fb_re1);   tm_hex8(20, 14, fb_re2);
        tm_hex8(23, 14, fb_which); tm_hex8(26, 14, pat(fb_which ^ 1, fb_idx));
        REG_INIDISP = 0x0F;
    }
    blanked_hex16(21, 9, ROUNDS);
    blanked_hex16(16, 10, data_errs);
    blanked_hex16(21, 10, rom_errs);
    blanked_hex16(21, 11, stuck);
    verdict(10, data_errs == 0 && rom_errs == 0);
    verdict(11, stuck == 0);

    /* ---- 4. the SNES DMA reads the window into VRAM ---- */
    phase(4);
    hx_stage_fetch(P_A);
    e = vram_errs(0);
    blanked_hex16(21, 12, e);  verdict(12, e == 0);

    /* ---- 5. copies over and over while the card reads 256 KB into PSRAM.
     *        hx_stage_setup loads the source; the release stub copies until
     *        the read is done. Start from B so A is known to be fresh. ---- */
    phase(5);
    hx_stage_fetch(P_B);
    b = HX_STAGE_RETRIES;
    hx_stage_setup(P_A);
    e = hx_load("f1data.bin", P_FILE, FILE_LEN);
    blanked_hex16(21, 16, e);  verdict(16, e == 0);
    blanked_hex16(16, 17, hx_rel_copies);
    blanked_hex8(23, 17, (u8)(HX_STAGE_RETRIES - b));
    /* copies > 1 shows the loop ran during the read; retries > 0 that the
     * SD DMA really did interrupt them */
    verdict(17, hx_rel_copies > 1 && HX_STAGE_RETRIES != b);
    e = window_errs(0);
    blanked_hex16(21, 18, e);  verdict(18, e == 0);
    e = 0;
    for (b = 0; b < 4; b++)
        for (i = 0; i < 65000; i += 7) if (fbank[b][i] != fpat(b, i)) e++;   /* u16: stop short of the wrap */
    blanked_hex16(21, 19, e);  verdict(19, e == 0);
    if (rom_sum() != want_sum) fails++;

    /* ---- 6. verdict ---- */
    phase(6);
    blanked_print(1, 22, fails ? "F1 FAIL" : "F1 PASS");
    if (fails) blanked_hex16(9, 22, fails);

    phase(7);
    for (;;) {
        hx_wait_vblank();
        frame_count++;
    }
    return 0;
}
