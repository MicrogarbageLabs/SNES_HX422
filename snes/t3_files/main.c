/* ============================================================
 *  hx422_t3_files — T3 gate ROM: file handles.
 *
 *  Reads a known file into PSRAM, checks it, modifies it, writes it to a
 *  new file, patches that file with a second unaligned write, then reads
 *  it back and checks every byte. Along the way: both slots open at once,
 *  a partial read from an unaligned offset, and three refusals the ARM
 *  must make (a ".." path, a missing file, a read on a closed slot).
 *
 *  Files, in the ROM's own folder (build\sd\hx422\):
 *    t3in.bin            16 KB, byte i = ((i*7+3) & 0xFF) ^ (i >> 8)
 *    t3out.bin           written by this test
 *    t3out_expected.bin  what t3out.bin must match on a PC
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "hx422_int.h"

#define REG_HVBJOY (*(volatile u8 *)0x004212)

/* SNES bank -> pointer; $D0 is PSRAM 0x100000 and so on up */
#define BANK_PTR(b)  ((u8 *)(((u32)(b)) << 16))

#define T3_LEN       16384
#define PART_OFF     100
#define PART_LEN     1000
#define PATCH_OFF    0x2001
#define PATCH_LEN    16

u16 fails;
u16 frame_count;

static void wait_frame(void) {
    while (REG_HVBJOY & 0x80) ;
    while (!(REG_HVBJOY & 0x80)) ;
}

static u8 pattern(u16 i) {
    return (u8)(i * 7 + 3) ^ (u8)(i >> 8);
}

static u8 expected(u16 i) {
    u8 v = pattern(i);
    if (i >= 0x1000 && i < 0x1400) v ^= 0x5A;
    if (i >= PATCH_OFF && i < PATCH_OFF + PATCH_LEN) v = 0xA0 + (u8)(i - PATCH_OFF);
    return v;
}

/* errors in len bytes at p against the file's bytes from file_off on */
static u16 check(u8 *p, u16 file_off, u16 len, u8 want_out) {
    u16 k, e = 0;
    u8 w;
    for (k = 0; k < len; k++) {
        w = want_out ? expected(file_off + k) : pattern(file_off + k);
        if (p[k] != w) e++;
    }
    return e;
}

static void fill(u8 *p, u16 len, u8 v) {
    u16 k;
    for (k = 0; k < len; k++) p[k] = v;
}

/* One line per step: label, the status, and OK or NO against the status
 * the step should give. */
static void step(u16 row, const char *label, u16 st, u16 want) {
    hx_text_print(1, row, label);
    hx_text_print(15, row, "ST");
    hx_text_hex8(18, row, (u8)st);
    if (st == want) {
        hx_text_print(21, row, "OK");
    } else {
        hx_text_print(21, row, "NO");
        fails++;
    }
}

/* a value shown after the step, and counted as a failure if it's wrong */
static void value(u16 row, u16 v, u16 good) {
    hx_text_hex16(24, row, v);
    if (!good) {
        hx_text_print(29, row, "X");
        fails++;
    }
}

int main(void) {
    u16 st, e, k;
    u32 sz;
    u8 *in   = BANK_PTR(0xD0);      /* PSRAM 0x100000: the whole input */
    u8 *back = BANK_PTR(0xD1);      /* PSRAM 0x110000: t3out.bin read back */
    u8 *part = BANK_PTR(0xD2);      /* PSRAM 0x120000: the partial read */
    u8 *pat  = BANK_PTR(0xD3);      /* PSRAM 0x130000: the patch bytes */

    hx_text_init();
    if (hx_sig_ok) hx_text_shadow_on();    /* the screen stays on through the test */
    hx_text_print(1, 1, "HX422 T3 FILES");
    if (!hx_sig_ok) {
        hx_text_print(1, 3, "NOT THE HX422 CORE STOPPED");
        hx_text_screen_on();
        for (;;) wait_frame();
    }
    hx_text_print(1, 26, "PLEASE WAIT");
    hx_text_screen_on();

    /* Stale PSRAM from an earlier run must not pass for a good read. */
    fill(in, T3_LEN, 0xEE);
    fill(back, T3_LEN, 0xEE);
    fill(part, PART_LEN, 0xEE);

    /* ---- read the known file ---- */
    st = hx_open(0, "t3in.bin", HX_READ);
    step(3, "OPEN IN", st, 0);
    sz = hx_size();
    value(3, (u16)sz, sz == T3_LEN);

    st = hx_read(0, 0UL, 0x100000UL, T3_LEN);
    step(4, "READ ALL", st, 0);
    e = check(in, 0, T3_LEN, 0);
    value(4, e, e == 0 && hx_file_done == T3_LEN);

    st = hx_read(0, PART_OFF, 0x120000UL, PART_LEN);
    step(5, "READ PART", st, 0);
    e = check(part, PART_OFF, PART_LEN, 0);
    value(5, e, e == 0 && hx_file_done == PART_LEN);

    /* ---- modify it and write a new file, input still open ---- */
    for (k = 0x1000; k < 0x1400; k++) in[k] ^= 0x5A;

    st = hx_open(1, "t3out.bin", HX_WRITE | HX_TRUNC);
    step(16, "LOCKED", st, 0x08);               /* the card starts locked */
    hx_sd_unlock();
    st = hx_open(1, "t3out.bin", HX_WRITE | HX_TRUNC);
    step(6, "OPEN OUT", st, 0);
    st = hx_write(1, 0UL, 0x100000UL, T3_LEN);
    step(7, "WRITE ALL", st, 0);
    value(7, (u16)hx_file_done, hx_file_done == T3_LEN);
    st = hx_close(1);
    step(8, "CLOSE OUT", st, 0);
    st = hx_close(0);
    step(9, "CLOSE IN", st, 0);

    /* ---- patch it: unaligned, and it must not truncate ---- */
    for (k = 0; k < PATCH_LEN; k++) pat[k] = 0xA0 + (u8)k;
    st = hx_open(1, "t3out.bin", HX_WRITE);
    step(10, "OPEN PATCH", st, 0);
    st = hx_write(1, PATCH_OFF, 0x130000UL, PATCH_LEN);
    step(11, "WRITE PATCH", st, 0);
    st = hx_close(1);
    step(12, "CLOSE PATCH", st, 0);
    hx_sd_lock();
    /* locked again: this TRUNC must be refused, and the read-back below
       shows it left the file whole */
    st = hx_open(1, "t3out.bin", HX_WRITE | HX_TRUNC);
    step(20, "RELOCKED", st, 0x08);

    /* ---- read it back ---- */
    st = hx_open(0, "/t3out.bin", HX_READ);   /* '/' = the ROM's folder */
    step(13, "OPEN BACK", st, 0);
    sz = hx_size();
    value(13, (u16)sz, sz == T3_LEN);
    st = hx_read(0, 0UL, 0x110000UL, T3_LEN);
    step(14, "READ BACK", st, 0);
    e = check(back, 0, T3_LEN, 1);
    value(14, e, e == 0);
    st = hx_close(0);
    step(15, "CLOSE BACK", st, 0);

    /* ---- what the ARM must refuse ---- */
    st = hx_open(1, "../t3in.bin", HX_READ);
    step(17, "DOTDOT", st, 0x05);
    st = hx_open(1, "nofile.bin", HX_READ);
    step(18, "NO FILE", st, 0x44);
    st = hx_read(1, 0UL, 0x120000UL, 16UL);
    step(19, "CLOSED SLOT", st, 0x04);

    hx_text_print(1, 26, "           ");
    if (fails) {
        hx_text_print(1, 21, "T3 FAIL");
        hx_text_hex16(9, 21, fails);
    } else {
        hx_text_print(1, 21, "T3 PASS");
    }

    for (;;) {
        wait_frame();
        frame_count++;
        hx_text_hex16(25, 1, frame_count);
    }
    return 0;
}
