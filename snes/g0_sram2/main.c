/* ============================================================
 *  hx422_g0 -- G0 gate ROM: the cart's second memory bus.
 *
 *  A 512 KB, 8-bit SRAM that both sd2snes generations carry and the base
 *  core never drove. The lean-audio design puts the music rings on it, so
 *  this proves it exists, holds data, and finds out how fast it really is.
 *
 *  Part 1, the 65816 through the 8 KB window at $3F:6000 (page reg $3C73):
 *    PAGE 0 / PAGE 63      every byte of one page written and read back
 *    PAGES SPARSE          15 offsets in each of the 64 pages, all written
 *                          before any is read, so a stuck page bit aliases
 *    SELFTEST TO WINDOW    the core's self-test writes the address hash;
 *                          the CPU reads it back through the window
 *    WINDOW TO SELFTEST    the CPU spoils ONE byte; the self-test, verifying
 *                          only, must find exactly that byte at exactly that
 *                          address -- so both paths map addresses the same way
 *
 *  Part 2, the sweep: the self-test walks all 512 KB at access lengths 7
 *  (the stock GSU core's timing) down to 3 clocks, with four patterns each
 *  plain and inverted. Each cell shows OK or the worse error count.
 *  FASTEST CLEAN is the number the mixer budget needs (it assumed 5).
 *
 *  Verdict: G0 PASS needs part 1 clean, length 7 clean, and the run counter
 *  to have moved by exactly the runs made.
 *
 *  Backdrop: blue running, green PASS, red FAIL.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "build_id.h"

#define REG_INIDISP   (*(volatile u8 *)0x002100)
#define REG_HVBJOY    (*(volatile u8 *)0x004212)
#define REG_CGADD     (*(volatile u8 *)0x002121)
#define REG_CGDATA    (*(volatile u8 *)0x002122)

#define SR2_CMD       (*(volatile u8 *)0x003C70)   /* W start, R status */
#define SR2_MODE      (*(volatile u8 *)0x003C71)
#define SR2_LEN       (*(volatile u8 *)0x003C72)
#define SR2_PAGE      (*(volatile u8 *)0x003C73)
#define SR2_FAIL0     (*(volatile u8 *)0x003C74)
#define SR2_FAIL1     (*(volatile u8 *)0x003C75)
#define SR2_FAIL2     (*(volatile u8 *)0x003C76)
#define SR2_EXP       (*(volatile u8 *)0x003C77)
#define SR2_GOT       (*(volatile u8 *)0x003C78)
#define SR2_ERR0      (*(volatile u8 *)0x003C79)
#define SR2_ERR1      (*(volatile u8 *)0x003C7A)
#define SR2_STATE     (*(volatile u8 *)0x003C7D)
#define SR2_RUNS0     (*(volatile u8 *)0x003C7E)
#define SR2_RUNS1     (*(volatile u8 *)0x003C7F)

#define ST_BUSY 0x01
#define ST_FAIL 0x02
#define ST_DONE 0x04

#define PAGE_SIZE 8192

u16 fails;
u16 runs_made;
u8  stuck;

/* Assigned in main: 816-tcc drops the bank byte from a static pointer
 * initialiser (snes-hardware-test-traps), which would aim every window
 * access at $00:6000. */
static volatile u8 *win;

static const u16 offs[15] = { 0, 1, 2, 4, 8, 16, 32, 64, 128, 256, 512,
                              1024, 2048, 4096, 8191 };

static void blanked_print(u16 x, u16 y, const char *t) {
    REG_INIDISP = 0x8F; hx_text_print(x, y, t); REG_INIDISP = 0x0F;
}
static void blanked_hex8(u16 x, u16 y, u16 v) {
    REG_INIDISP = 0x8F; hx_text_hex8(x, y, v); REG_INIDISP = 0x0F;
}
static void blanked_hex16(u16 x, u16 y, u16 v) {
    REG_INIDISP = 0x8F; hx_text_hex16(x, y, v); REG_INIDISP = 0x0F;
}

static void backdrop(u16 c) {
    while (REG_HVBJOY & 0x80) ;
    while (!(REG_HVBJOY & 0x80)) ;       /* CGRAM is only safe in vblank */
    REG_CGADD = 0;
    REG_CGDATA = (u8)c;
    REG_CGDATA = (u8)(c >> 8);
}

static void step(u16 row, u16 ok, u16 v) {
    blanked_print(22, row, ok ? "OK" : "NO");
    blanked_hex16(25, row, v);
    if (!ok) fails++;
}

/* The self-test's address hash for page p, offset o: a = p*8192 + o, and
 * hash = a[7:0] ^ a[15:8] ^ a[18:16], done without 32-bit maths. */
static u8 hash(u16 p, u16 o) {
    u16 mid = ((p << 5) | (o >> 8)) & 0xFF;
    return (u8)((o & 0xFF) ^ mid ^ ((p >> 3) & 7));
}

static u16 runs_now(void) {
    return (u16)SR2_RUNS0 | ((u16)SR2_RUNS1 << 8);
}

/* Start the self-test and wait. At length 7 a run is 7.3M clocks, 76 ms;
 * the ceiling is several seconds. Returns the status byte. */
static u16 run(u16 mode, u16 len) {
    u16 i, j, s;
    SR2_MODE = (u8)mode;
    SR2_LEN  = (u8)len;
    SR2_CMD  = 1;
    runs_made++;
    for (j = 0; j < 40; j++) {
        for (i = 0; i < 30000; i++) {
            s = SR2_CMD;
            if (!(s & ST_BUSY)) return s;
        }
    }
    stuck = 1;
    blanked_print(1, 23, "SELFTEST STUCK STATE");
    blanked_hex8(22, 23, SR2_STATE);
    return SR2_CMD;
}

static u16 errors(void) {
    return (u16)SR2_ERR0 | ((u16)SR2_ERR1 << 8);
}

int main(void) {
    u16 p, o, k, e, s, len, pat, worst, row, fastest, runs0;
    u8 v;

    win = (volatile u8 *)0x3F6000UL;

    hx_text_init();
    hx_text_print(1, 1, "G0 BUILD");
    hx_text_print(10, 1, HX_BUILD);
    if (!hx_sig_ok || hx_core_rev < 20 || hx_core_rev > 26) {
        hx_text_print(1, 3, "NEEDS CORE 0 20-0 26 WINDOW");
        hx_text_print(1, 4, "CORE REV");
        hx_text_dec2(10, 4, hx_core_rev);
        hx_text_screen_on();
        for (;;) ;
    }
    hx_text_print(1, 3, "CORE REV");
    hx_text_dec2(10, 3, hx_core_rev);
    hx_text_print(1, 5, "WINDOW PAGE 0");
    hx_text_print(1, 6, "WINDOW PAGE 63");
    hx_text_print(1, 7, "PAGES SPARSE");
    hx_text_print(1, 8, "SELFTEST TO WINDOW");
    hx_text_print(1, 9, "WINDOW TO SELFTEST");
    hx_text_print(1, 11, "LEN  HASH  LFSR  CHKR  WALK");
    hx_text_screen_on();
    backdrop(0x5000);                     /* blue: running */

    runs0 = runs_now();

    /* ---- 1. one page, every byte, through the window ---- */
    for (k = 0; k < 2; k++) {
        p = k ? 63 : 0;
        SR2_PAGE = (u8)p;
        for (o = 0; o < PAGE_SIZE; o++) win[o] = (u8)(o * 7 + p * 13 + 1);
        e = 0;
        for (o = 0; o < PAGE_SIZE; o++) if (win[o] != (u8)(o * 7 + p * 13 + 1)) e++;
        step(5 + k, e == 0, e);
    }

    /* ---- 2. every page, sparse: all written before any is read ---- */
    for (p = 0; p < 64; p++) {
        SR2_PAGE = (u8)p;
        for (k = 0; k < 15; k++) win[offs[k]] = (u8)(p * 3 + k * 17 + 0x21);
    }
    e = 0;
    for (p = 0; p < 64; p++) {
        SR2_PAGE = (u8)p;
        for (k = 0; k < 15; k++) if (win[offs[k]] != (u8)(p * 3 + k * 17 + 0x21)) e++;
    }
    step(7, e == 0, e);

    /* ---- 3. self-test writes the hash; the CPU reads it ---- */
    s = run(0, 7);
    e = (s == ST_DONE) ? 0 : 0x8000;
    for (p = 0; p < 64; p++) {
        SR2_PAGE = (u8)p;
        for (k = 0; k < 15; k++) if (win[offs[k]] != hash(p, offs[k])) e++;
    }
    step(8, e == 0, e);

    /* ---- 4. the CPU spoils one byte; the self-test must find exactly it.
     *        Page 37 offset $1234 is SRAM2 address $4B234. ---- */
    s = run(8, 7);                        /* verify only: still intact */
    e = (s == ST_DONE) ? 0 : 1;
    SR2_PAGE = 37;
    win[0x1234] = (u8)~hash(37, 0x1234);
    s = run(8, 7);
    if (!(s & ST_FAIL)) e |= 2;
    if (errors() != 1) e |= 4;
    if (SR2_FAIL0 != 0x34 || SR2_FAIL1 != 0xB2 || SR2_FAIL2 != 0x04) e |= 8;
    if (SR2_GOT != (u8)~hash(37, 0x1234)) e |= 16;
    step(9, e == 0, e);

    /* ---- 5. the sweep ---- */
    fastest = 0;
    for (len = 7; len >= 3; len--) {
        row = 12 + (7 - len);
        blanked_print(1, row, "L");
        blanked_hex8(2, row, len);
        k = 1;                            /* this length clean so far */
        for (pat = 0; pat < 4; pat++) {
            worst = 0;
            s = run(pat, len);
            if (s != ST_DONE) { worst = errors(); if (!worst) worst = 0xFFFF; }
            s = run(pat | 4, len);
            if (s != ST_DONE) { e = errors(); if (!e) e = 0xFFFF; if (e > worst) worst = e; }
            if (worst) {
                k = 0;
                blanked_hex16(5 + pat * 6, row, worst);
            } else {
                blanked_print(5 + pat * 6, row, "OK");
            }
            if (len == 7 && worst) fails++;
        }
        if (k && fastest == len + 1) fastest = len;
        if (k && len == 7) fastest = 7;
    }
    blanked_print(1, 18, "FASTEST CLEAN LEN");
    blanked_hex8(20, 18, fastest);

    /* where the first length past the fastest clean one broke */
    if (fastest > 3) {
        run(0, fastest - 1);
        blanked_print(1, 19, "AT LEN");
        blanked_hex8(8, 19, fastest - 1);
        blanked_print(11, 19, "ADDR");
        blanked_hex8(16, 19, SR2_FAIL2);
        blanked_hex8(18, 19, SR2_FAIL1);
        blanked_hex8(20, 19, SR2_FAIL0);
        blanked_hex8(23, 19, SR2_EXP);
        blanked_hex8(26, 19, SR2_GOT);
    }

    /* ---- the instrument: did the core count every run we made? ---- */
    e = runs_now() - runs0;
    blanked_print(1, 20, "RUNS COUNTED");
    blanked_hex16(14, 20, e);
    blanked_hex16(19, 20, runs_made);
    if (e != runs_made || stuck) fails++;

    if (fails == 0) {
        blanked_print(1, 22, "G0 PASS");
        backdrop(0x03E0);
    } else {
        blanked_print(1, 22, "G0 FAIL");
        blanked_hex16(9, 22, fails);
        backdrop(0x001F);
    }
    for (;;) hx_wait_vblank();
    return 0;
}
