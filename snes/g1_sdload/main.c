/* ============================================================
 *  hx422_g1 -- G1 gate ROM: the SD card writes straight into the cart's
 *  second memory bus while the 65816 keeps running from PSRAM.
 *
 *  LOAD2 (op 9) asks the ARM to read a span of a file into the second
 *  bus with SD DMA target 3. Nothing parks: the command goes by the
 *  sequence byte like PING, and this ROM goes on executing from PSRAM and
 *  checking a PSRAM pattern the whole time the card is being read. If
 *  target 3 touched PSRAM, the check would count misses or the CPU would
 *  fall over.
 *
 *  Rows:
 *    PING              the command window is alive
 *    WHOLE FILE        g1data.bin, 512 KB, to second-bus 0: status, then
 *                      the core's own counters (bytes written, last address)
 *    TIME US / KB S    how long the 512 KB took, and the rate it gives
 *    PSRAM DURING      64-byte slices of the PSRAM check that ran during
 *                      the load (must be non-zero), and the misses (must
 *                      be 0). Slices, not whole 16 KB passes: the first
 *                      cart run finished the 512 KB load before one pass
 *                      completed, so a pass count read 0 and failed a load
 *                      that was fine.
 *    VERIFY DENSE      pages 0 and 63 byte by byte through the window
 *    VERIFY SPARSE     15 offsets in each of the 64 pages
 *    UNALIGNED         3,001 bytes from file offset 1000 to $23456: crosses
 *                      a window page and starts mid-sector; guard bytes
 *                      either side must survive
 *    RANGE             a load past the end of the bus is refused ($06) and
 *                      writes nothing
 *    MISSING FILE      FatFs "no file" comes back as $44
 *
 *  Backdrop: blue running, green PASS, red FAIL.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "hx422_int.h"
#include "build_id.h"

#define REG_INIDISP   (*(volatile u8 *)0x002100)
#define REG_HVBJOY    (*(volatile u8 *)0x004212)
#define REG_CGADD     (*(volatile u8 *)0x002121)
#define REG_CGDATA    (*(volatile u8 *)0x002122)

#define SR2_PAGE      (*(volatile u8 *)0x003C73)
#define SD_BYTES0     (*(volatile u8 *)0x003C80)   /* W: clear the counts */
#define SD_BYTES1     (*(volatile u8 *)0x003C81)
#define SD_BYTES2     (*(volatile u8 *)0x003C82)
#define SD_BLOCKS     (*(volatile u8 *)0x003C83)
#define SD_LAST0      (*(volatile u8 *)0x003C84)
#define SD_LAST1      (*(volatile u8 *)0x003C85)
#define SD_LAST2      (*(volatile u8 *)0x003C86)

#define OP_LOAD2      9
#define ST_RANGE      0x06
#define ST_NOFILE     0x44                          /* HX_ST_FAT | FR_NO_FILE */

#define PAGE_SIZE     8192
#define CHECK_LEN     16384                         /* PSRAM pattern, bank $D0 */

u16 fails;
u16 chk_pos, chk_passes, chk_miss, chk_steps;

/* Assigned in main: 816-tcc drops the bank byte from a static pointer
 * initialiser, which would aim these at bank $00. */
static volatile u8 *win;
static volatile u8 *blk;
static volatile u8 *psram;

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

/* T4's printer: eight decimal digits by subtraction, no 32-bit divide */
static void print_dec(u16 x, u16 y, u32 v) {
    static const u32 pw[8] = { 10000000UL, 1000000UL, 100000UL, 10000UL,
                               1000UL, 100UL, 10UL, 1UL };
    char buf[9];
    u16 i;
    u8 d;
    for (i = 0; i < 8; i++) {
        d = 0;
        while (v >= pw[i]) { v -= pw[i]; d++; }
        buf[i] = '0' + d;
    }
    buf[8] = 0;
    REG_INIDISP = 0x8F; hx_text_print(x, y, buf); REG_INIDISP = 0x0F;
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

/* g1data.bin byte at file index i = page p (8 KB), offset o:
 *   lo = i[7:0], mid = i[15:8], hi = i[23:16]
 *   f  = ((lo ^ (mid * 3)) + hi * 5 + $5B) & $FF
 * build-rom.ps1 writes the same thing. */
static u8 f(u16 p, u16 o) {
    u8 lo = (u8)o;
    u8 mid = (u8)((p << 5) | (o >> 8));
    u8 hi = (u8)(p >> 3);
    return (u8)((lo ^ (u8)(mid * 3)) + hi * 5 + 0x5B);
}

static u8 psram_pat(u16 i) { return (u8)(i * 7 + (i >> 8) + 0x33); }

/* one slice of the PSRAM check: 64 bytes, then hand back to the caller */
static void psram_check_step(void) {
    u16 k;
    for (k = 0; k < 64; k++) {
        if (psram[chk_pos] != psram_pat(chk_pos)) chk_miss++;
        chk_pos++;
    }
    if (chk_pos >= CHECK_LEN) { chk_pos = 0; chk_passes++; }
    chk_steps++;
}

static void put_path(const char *s) {
    u16 i;
    for (i = 0; i < 63 && s[i]; i++) blk[32 + i] = (u8)s[i];
    for (; i < 64; i++) blk[32 + i] = 0;
}

/* Post LOAD2 and run the PSRAM check until the ARM acks. Returns the
 * status, or $FF on a 10 s timeout. *dt gets the elapsed microseconds. */
static u16 load2(const char *path, u32 off, u32 dst, u32 len, u32 *dt) {
    u8 seq;
    u32 t0;
    put_path(path);
    blk[4] = (u8)off; blk[5] = (u8)(off >> 8); blk[6] = (u8)(off >> 16); blk[7] = (u8)(off >> 24);
    blk[8] = (u8)dst; blk[9] = (u8)(dst >> 8); blk[10] = (u8)(dst >> 16);
    blk[11] = (u8)len; blk[12] = (u8)(len >> 8); blk[13] = (u8)(len >> 16);
    blk[3] = 0;
    blk[1] = OP_LOAD2;
    seq = (u8)(blk[0] + 1);
    SD_BYTES0 = 0;                        /* clear the core's counts */
    t0 = hx_ticks();
    blk[0] = seq;                         /* bumping the sequence submits it */
    while (blk[2] != seq) {
        psram_check_step();
        if (hx_ticks() - t0 > 10000000UL) { *dt = 0; return 0xFF; }
    }
    *dt = hx_ticks() - t0;
    return blk[3];
}

static u32 sd_bytes(void) {
    return (u32)SD_BYTES0 | ((u32)SD_BYTES1 << 8) | ((u32)SD_BYTES2 << 16);
}
static u32 sd_last(void) {
    return (u32)SD_LAST0 | ((u32)SD_LAST1 << 8) | ((u32)SD_LAST2 << 16);
}

int main(void) {
    u16 p, o, k, e, s, pg, ofs, passes0;
    u32 dt, rate, left;

    win   = (volatile u8 *)0x3F6000UL;
    blk   = (volatile u8 *)0x002B00UL;
    psram = (volatile u8 *)0xD00000UL;

    hx_text_init();
    hx_text_print(1, 1, "G1 BUILD");
    hx_text_print(10, 1, HX_BUILD);
    if (!hx_sig_ok || hx_core_rev < 21 || hx_core_rev > 26) {
        hx_text_print(1, 3, "NEEDS CORE 0 21-0 26 WINDOW");
        hx_text_print(1, 4, "CORE REV");
        hx_text_dec2(10, 4, hx_core_rev);
        hx_text_screen_on();
        for (;;) ;
    }
    hx_text_print(1, 3, "CORE REV");
    hx_text_dec2(10, 3, hx_core_rev);
    hx_text_print(1, 4,  "PING");
    hx_text_print(1, 5,  "WHOLE FILE");
    hx_text_print(1, 6,  "SD BYTES");
    hx_text_print(1, 7,  "TIME US");
    hx_text_print(1, 8,  "KB S");
    hx_text_print(1, 9,  "PSRAM DURING");
    hx_text_print(1, 10, "VERIFY DENSE");
    hx_text_print(1, 11, "VERIFY SPARSE");
    hx_text_print(1, 12, "UNALIGNED");
    hx_text_print(1, 13, "GUARDS");
    hx_text_print(1, 14, "RANGE");
    hx_text_print(1, 15, "MISSING FILE");
    hx_text_print(1, 16, "PSRAM AFTER");
    hx_text_screen_on();
    backdrop(0x5000);                     /* blue: running */

    /* ---- the PSRAM pattern the CPU checks while the card is read ---- */
    for (k = 0; k < CHECK_LEN; k++) psram[k] = psram_pat(k);

    /* ---- 1. the command window ---- */
    step(4, hx_ping(0x1234) == 0xCBED && hx_cmd_status == 0, hx_cmd_status);

    /* ---- 2. the whole file, 512 KB, to second-bus 0 ---- */
    passes0 = chk_passes;
    chk_miss = 0;
    chk_steps = 0;
    s = load2("g1data.bin", 0UL, 0UL, 524288UL, &dt);
    step(5, s == 0, s);
    e = (sd_bytes() == 524288UL) ? 0 : 1;
    if (sd_last() != 0x7FFFFUL) e |= 2;
    step(6, e == 0, (u16)(sd_bytes() >> 8));
    print_dec(13, 7, dt);
    rate = 0;                             /* KB/s = 512,000,000 / dt, by subtraction */
    if (dt) { left = 512000000UL; while (left >= dt) { left -= dt; rate++; } }
    print_dec(13, 8, rate);
    blanked_hex16(13, 9, chk_steps);
    step(9, chk_miss == 0 && chk_steps != 0, chk_miss);

    /* ---- 3. what landed, through the window ---- */
    e = 0;
    for (k = 0; k < 2; k++) {
        p = k ? 63 : 0;
        SR2_PAGE = (u8)p;
        for (o = 0; o < PAGE_SIZE; o++) if (win[o] != f(p, o)) e++;
    }
    step(10, e == 0, e);
    e = 0;
    for (p = 0; p < 64; p++) {
        SR2_PAGE = (u8)p;
        for (k = 0; k < 15; k++) if (win[offs[k]] != f(p, offs[k])) e++;
    }
    step(11, e == 0, e);

    /* ---- 4. unaligned: file offset 1000, 3,001 bytes, to $23456 ($11:$1456),
     *        so it starts mid-sector and runs across into window page $12.
     *        Guards: 64 bytes either side set to $EE first. ---- */
    for (k = 0; k < 3001 + 128; k++) {
        ofs = 0x1456 - 64 + k; pg = 0x11;
        if (ofs >= PAGE_SIZE) { ofs -= PAGE_SIZE; pg++; }
        SR2_PAGE = (u8)pg;
        win[ofs] = 0xEE;
    }
    s = load2("g1data.bin", 1000UL, 0x23456UL, 3001UL, &dt);
    e = (s == 0) ? 0 : 0x8000;
    if (sd_bytes() != 3001UL) e |= 0x4000;
    if (sd_last() != 0x23456UL + 3000UL) e |= 0x2000;
    for (k = 0; k < 3001; k++) {
        ofs = 0x1456 + k; pg = 0x11;
        if (ofs >= PAGE_SIZE) { ofs -= PAGE_SIZE; pg++; }
        SR2_PAGE = (u8)pg;
        if (win[ofs] != f(0, 1000 + k)) e++;
    }
    step(12, e == 0, e);
    e = 0;
    SR2_PAGE = 0x11;
    for (k = 0; k < 64; k++) if (win[0x1456 - 64 + k] != 0xEE) e++;
    SR2_PAGE = 0x12;                      /* $23456 + 3001 = $2400F = page $12, $000F */
    for (k = 0; k < 64; k++) if (win[0x000F + k] != 0xEE) e++;
    step(13, e == 0, e);

    /* ---- 5. refused: past the end of the bus, and nothing written ---- */
    s = load2("g1data.bin", 0UL, 0x7FF00UL, 0x200UL, &dt);
    step(14, s == ST_RANGE && sd_bytes() == 0, s);

    /* ---- 6. a file that isn't there ---- */
    s = load2("nothere.bin", 0UL, 0UL, 16UL, &dt);
    step(15, s == ST_NOFILE, s);

    /* ---- 7. PSRAM still holds its pattern ---- */
    e = 0;
    for (k = 0; k < CHECK_LEN; k++) if (psram[k] != psram_pat(k)) e++;
    step(16, e == 0 && chk_miss == 0, e);

    if (fails == 0) {
        blanked_print(1, 20, "G1 PASS");
        backdrop(0x03E0);
    } else {
        blanked_print(1, 20, "G1 FAIL");
        blanked_hex16(9, 20, fails);
        backdrop(0x001F);
    }
    for (;;) hx_wait_vblank();
    return 0;
}
