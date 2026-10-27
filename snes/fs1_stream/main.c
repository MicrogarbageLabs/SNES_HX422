/* ============================================================
 *  hx422_fs1 -- the FMV stream port (core rev 0.36, hx_fstream.v).
 *
 *  The 65816 can't write the second bus, so the known data is the
 *  self-test's address hash: it fills all 512 KB with
 *  a[7:0] ^ a[15:8] ^ a[18:16], which this ROM can predict for any byte.
 *  The ring is the player's: 8 records of 38,400 B from $28000, each
 *  38,368 B of payload and 32 B of sector padding the port must skip.
 *  Every record starts on a 256-byte page, and the hash of each start
 *  differs, so a dropped, doubled or misplaced byte shows as a mismatch.
 *
 *  Each test reads the port into VRAM (word $2000 up), reads VRAM back
 *  and compares it, and checks the port's own counters:
 *    1 DMA FIXED      record 0, one fixed-address GP-DMA, forced blank
 *    2 DMA INCREMENT  record 1: 8 KB incrementing through $6000-$7FFF,
 *                     then the rest fixed
 *    3 HDMA SIPHON    record 2, screen on: HDMA alone for 12 frames, the
 *                     siphon's layout (ch0 blank, ch1-6 mode 5 INDIRECT
 *                     from the port, ch7 unblank), line 0 + 127 lines,
 *                     24 B a line: 36,864 B
 *    4 UNDERRUN       record 2's last 1,504 B, plus 16 reads past the
 *                     end: those must read $00 and count as underruns
 *    5 SEEK AND WRAP  seek to record 7, grant 2: record 7 then the
 *                     ring's first record, 40,416 B in one stream
 *
 *  Columns: E is what failed (1 VRAM, 2 pop count, 4 underruns,
 *  8 port state after, 10 a wait timed out), BAD the mismatched bytes,
 *  LOW the lowest FIFO level the reads left while the engine still had
 *  bytes to fetch (2,048 = never drawn on; near 0 = little margin).
 *  The pop counter must move by exactly the bytes read: one pop per read.
 *
 *  Backdrop: blue running, green PASS, red FAIL.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "build_id.h"

#define R8(a)  (*(volatile u8 *)(a))
#define R16(a) (*(volatile u16 *)(a))

#define REG_INIDISP  R8(0x002100)
#define REG_VMAIN    R8(0x002115)
#define REG_VMADD    R16(0x002116)
#define REG_CGADD    R8(0x002121)
#define REG_CGDATA   R8(0x002122)
#define REG_VMREADL  R8(0x002139)
#define REG_VMREADH  R8(0x00213A)
#define REG_MDMAEN   R8(0x00420B)
#define REG_HDMAEN   R8(0x00420C)
#define REG_HVBJOY   R8(0x004212)

/* the second bus's self-test (hx_sram2.v) */
#define SR2_CMD      R8(0x003C70)
#define SR2_MODE     R8(0x003C71)
#define SR2_LEN      R8(0x003C72)
#define SR2_ERR0     R8(0x003C79)
#define SR2_ERR1     R8(0x003C7A)

/* the stream port (hx_fstream.v) */
#define FS_BASE0     R8(0x003C40)
#define FS_BASE1     R8(0x003C41)
#define FS_BASE2     R8(0x003C42)
#define FS_END0      R8(0x003C43)
#define FS_END1      R8(0x003C44)
#define FS_END2      R8(0x003C45)
#define FS_STRIDE0   R8(0x003C46)
#define FS_STRIDE1   R8(0x003C47)
#define FS_LEN0      R8(0x003C48)
#define FS_LEN1      R8(0x003C49)
#define FS_SEEK0     R8(0x003C4A)
#define FS_SEEK1     R8(0x003C4B)
#define FS_SEEK2     R8(0x003C4C)
#define FS_GRANT     R8(0x003C4D)     /* W grant, R started */
#define FS_STATUS    R8(0x003C4E)     /* R: 1 underrun, 2 seek waiting, 4 fetching */
#define FS_LEVEL0    R8(0x003C50)
#define FS_LEVEL1    R8(0x003C51)
#define FS_LOW0      R8(0x003C52)
#define FS_LOW1      R8(0x003C53)
#define FS_UND0      R8(0x003C54)
#define FS_UND1      R8(0x003C55)
#define FS_POPS0     R8(0x003C56)
#define FS_POPS1     R8(0x003C57)

/* the checksum engine: a one-byte sum is the byte itself */
#define CK_A0        R8(0x003CB0)
#define CK_A1        R8(0x003CB1)
#define CK_A2        R8(0x003CB2)
#define CK_L0        R8(0x003CB3)
#define CK_L1        R8(0x003CB4)
#define CK_L2        R8(0x003CB5)
#define CK_GO        R8(0x003CB6)     /* W bit 0 start, R bit 0 running */
#define CK_S1        R8(0x003CB8)

#define ST_BUSY 0x01
#define ST_DONE 0x04

#define RECLEN   38368u               /* payload; the stride is 38,400 */
#define PAGE0    0x280u               /* record k starts at page $280 + $96 k */
#define RECPAGES 0x96u
#define VWORD    0x2000u              /* VRAM destination, past the text layer */

#define SIP_FIRST 48
#define SIP_FRAMES 12
#define SIP_BYTES 36864u              /* 12 frames x 128 lines x 24 B */

#define E_VRAM  0x01
#define E_POPS  0x02
#define E_UNDER 0x04
#define E_STATE 0x08
#define E_WAIT  0x10

u16 fails, timeouts;
u16 vidx;                             /* bytes compared so far in this test */
u16 bad_test, bad_idx, bad_exp, bad_got, have_bad;
u16 full_level;
u16 cap[16];                          /* the first 8 bytes tests 1 and 5 got */
u16 cap_at;                           /* where this check stores them: 0, 8, or none */

/* Assigned in main: 816-tcc drops the bank byte from a static pointer
 * initialiser (snes-hardware-test-traps). */
static volatile u8 *dmar;             /* $00:4300, the DMA registers */
static volatile u8 *wtab;             /* $7F:F000, the HDMA tables */

static void backdrop(u16 c) {
    while (REG_HVBJOY & 0x80) ;
    while (!(REG_HVBJOY & 0x80)) ;
    REG_CGADD = 0;
    REG_CGDATA = (u8)c;
    REG_CGDATA = (u8)(c >> 8);
}

static void bprint(u16 x, u16 y, const char *t) {
    REG_INIDISP = 0x8F; hx_text_print(x, y, t); REG_INIDISP = 0x0F;
}
static void bhex8(u16 x, u16 y, u16 v) {
    REG_INIDISP = 0x8F; hx_text_hex8(x, y, v); REG_INIDISP = 0x0F;
}
static void bhex16(u16 x, u16 y, u16 v) {
    REG_INIDISP = 0x8F; hx_text_hex16(x, y, v); REG_INIDISP = 0x0F;
}

static u16 level(void) { return (u16)FS_LEVEL0 | ((u16)FS_LEVEL1 << 8); }
static u16 low(void)   { return (u16)FS_LOW0 | ((u16)FS_LOW1 << 8); }
static u16 unders(void){ return (u16)FS_UND0 | ((u16)FS_UND1 << 8); }
static u16 pops(void)  { return (u16)FS_POPS0 | ((u16)FS_POPS1 << 8); }

/* clear the underrun count and flag, and restart the low-water mark */
static void clear_marks(void) { FS_STATUS = 1; }

static void wait_vb_start(void) {
    while (REG_HVBJOY & 0x80) ;
    while (!(REG_HVBJOY & 0x80)) ;
}

/* wait for the FIFO to fill (or to reach want); 0 = timed out */
static u16 wait_level(u16 want) {
    u16 i, j;
    for (j = 0; j < 20; j++)
        for (i = 0; i < 30000; i++)
            if (level() >= want) return 1;
    timeouts++;
    return 0;
}

/* wait until the engine has fetched all it was granted */
static u16 wait_idle(void) {
    u16 i, j;
    for (j = 0; j < 20; j++)
        for (i = 0; i < 30000; i++)
            if (!(FS_STATUS & 0x06)) return 1;
    timeouts++;
    return 0;
}

static void seek_page(u16 page) {
    FS_GRANT = 0;                     /* nothing new starts once it lands */
    FS_SEEK0 = 0;
    FS_SEEK1 = (u8)page;
    FS_SEEK2 = (u8)(page >> 8);       /* this write is the seek */
}

/* GP-DMA on channel 1 from the port to VRAM at the current address.
 * mode: $09 fixed source (the player's), $01 incrementing. */
static void dma_port(u16 mode, u16 len) {
    dmar[0x10] = (u8)mode;
    dmar[0x11] = 0x18;                /* $2118/$2119 */
    dmar[0x12] = 0x00;
    dmar[0x13] = 0x60;                /* $33:6000 */
    dmar[0x14] = 0x33;
    dmar[0x15] = (u8)len;
    dmar[0x16] = (u8)(len >> 8);
    REG_MDMAEN = 0x02;
}

static void vram_at(u16 w) {
    REG_VMAIN = 0x80;                 /* increment after the high byte */
    REG_VMADD = w;
}

/* For reading back. Reads return a latch that is refilled from the
 * address BEFORE it increments, so the first word after setting VMADD
 * comes out twice: one dummy read of the incrementing byte first. (The
 * first cart run of this ROM, without it, saw every test shifted a word.) */
u16 vsink;
static void vram_read_at(u16 w) {
    vram_at(w);
    vsink = REG_VMREADH;
}

/* Compare n bytes of VRAM from the current address with the hash
 * starting at second-bus page `page`, offset 0; bytes from `nreal` on must
 * be $00 (underruns). Forced blank. Returns the mismatches. */
static u16 check(u16 test, u16 n, u16 page, u16 nreal) {
    u16 i, x, exp, lo = 0, e = 0;
    for (i = 0; i < n; i++) {
        if (i & 1) x = REG_VMREADH; else x = REG_VMREADL;
        if (cap_at < 16 && vidx + i < 8) cap[cap_at + vidx + i] = x;
        if (i < nreal) {
            exp = (lo ^ page ^ (page >> 8)) & 0xFF;
            if (++lo == 256) { lo = 0; page++; }
        } else {
            exp = 0;
        }
        if (x != exp) {
            if (!have_bad) {
                have_bad = 1; bad_test = test; bad_idx = vidx + i;
                bad_exp = exp; bad_got = x;
            }
            e++;
        }
    }
    vidx += n;
    return e;
}

static void row(u16 r, u16 e, u16 bad, u16 lw) {
    bprint(16, r, e ? "NO" : "OK");
    bhex8(19, r, e);
    bhex16(22, r, bad);
    bhex16(27, r, lw);
    if (e) fails++;
}

/* ---- the HDMA tables, built in WRAM at $7F:F000 ---- */
#define T_BLANK   0x000
#define T_UNBLANK 0x100
#define T_DATA    0x200

static void const_table(u16 at, u16 v) {
    u16 i;
    wtab[at] = SIP_FIRST;             /* line 0, then wait to the band */
    wtab[at + 1] = (u8)v;
    wtab[at + 2] = 0x80 | 127;        /* repeat: every line of the band */
    for (i = 0; i < 127; i++) wtab[at + 3 + i] = (u8)v;
    wtab[at + 130] = 0;
}

static void build_tables(void) {
    const_table(T_BLANK, 0x80);
    const_table(T_UNBLANK, 0x0F);
    /* data, indirect: every entry points into the port; any address there
     * reads the next byte, so all six channels share one table */
    wtab[T_DATA + 0] = SIP_FIRST;
    wtab[T_DATA + 1] = 0x00;
    wtab[T_DATA + 2] = 0x60;
    wtab[T_DATA + 3] = 0x80 | 127;
    wtab[T_DATA + 4] = 0x00;
    wtab[T_DATA + 5] = 0x60;
    wtab[T_DATA + 6] = 0;
}

static void hdma_setup(void) {
    u16 c, o;
    dmar[0x00] = 0x00;                /* ch0: direct, one register, $2100 */
    dmar[0x01] = 0x00;
    dmar[0x02] = (u8)T_BLANK;
    dmar[0x03] = 0xF0 | (T_BLANK >> 8);
    dmar[0x04] = 0x7F;
    for (c = 1; c <= 6; c++) {        /* ch1-6: indirect, mode 5, $2118 */
        o = c << 4;
        dmar[o + 0] = 0x45;
        dmar[o + 1] = 0x18;
        dmar[o + 2] = (u8)T_DATA;
        dmar[o + 3] = 0xF0 | (T_DATA >> 8);
        dmar[o + 4] = 0x7F;
        dmar[o + 7] = 0x33;           /* the indirect bank: the port */
    }
    dmar[0x70] = 0x00;                /* ch7: direct, $2100 */
    dmar[0x71] = 0x00;
    dmar[0x72] = (u8)T_UNBLANK;
    dmar[0x73] = 0xF0 | (T_UNBLANK >> 8);
    dmar[0x74] = 0x7F;
}

/* what the second bus really holds at page:lo, through the checksum */
static u16 peek(u16 page, u16 lo) {
    u16 i;
    CK_A0 = (u8)lo;
    CK_A1 = (u8)page;
    CK_A2 = (u8)(page >> 8);
    CK_L0 = 1; CK_L1 = 0; CK_L2 = 0;
    CK_GO = 1;
    for (i = 0; i < 30000; i++)
        if (!(CK_GO & 1)) return CK_S1;
    timeouts++;
    return 0xEE;
}

/* one diagnostic line: the hash, the second bus, and what the port gave */
static void diag(u16 r, u16 page, u16 at) {
    u16 k;
    bprint(1, r, "H");                /* row label, then the page: $0280 = $28000 */
    bprint(1, r + 1, "S");
    bprint(1, r + 2, "P");
    bhex16(3, r, page);
    for (k = 0; k < 8; k++) {
        bhex8(8 + 3 * k, r, (k ^ page ^ (page >> 8)) & 0xFF);
        bhex8(8 + 3 * k, r + 1, peek(page, k));
        bhex8(8 + 3 * k, r + 2, cap[at + k]);
    }
}

/* the last two checks every test makes on the port's counters */
static u16 counters(u16 p0, u16 popped, u16 und_want) {
    u16 e = 0;
    if ((u16)(pops() - p0) != popped) e |= E_POPS;
    if (unders() != und_want) e |= E_UNDER;
    if (und_want && !(FS_STATUS & 1)) e |= E_UNDER;
    return e;
}

int main(void) {
    u16 e, bad, lw, p0, k, s, i, j;

    dmar = (volatile u8 *)0x004300UL;
    wtab = (volatile u8 *)0x7FF000UL;
    cap_at = 0xFF;

    hx_text_init();
    hx_text_print(1, 1, "FS1 STREAM PORT");
    hx_text_print(22, 1, HX_BUILD);
    hx_text_screen_on();
    if (!hx_sig_ok || hx_core_rev < 36) {
        bprint(1, 3, "NEEDS CORE REV 0.36+   REV");
        bhex8(28, 3, hx_core_rev);
        for (;;) ;
    }
    backdrop(0x5000);                 /* blue: running */

    /* ---- fill the second bus with the hash, at the games' length ---- */
    bprint(1, 3, "SELFTEST HASH");
    SR2_LEN = 5;
    SR2_MODE = 0;
    SR2_CMD = 1;
    s = 0;
    for (j = 0; j < 40 && !s; j++)
        for (i = 0; i < 30000; i++)
            if (!(SR2_CMD & ST_BUSY)) { s = 1; break; }
    e = (s && SR2_CMD == ST_DONE) ? 0 : 1;
    bprint(16, 3, e ? "NO" : "OK");
    bhex16(19, 3, (u16)SR2_ERR0 | ((u16)SR2_ERR1 << 8));
    if (e) { fails++; goto done; }

    /* ---- the ring: $28000-$72FFF, stride 38,400, payload 38,368 ---- */
    FS_BASE0 = 0x00; FS_BASE1 = 0x80; FS_BASE2 = 0x02;
    FS_END0 = 0x00;  FS_END1 = 0x30;  FS_END2 = 0x07;
    FS_STRIDE0 = 0x00; FS_STRIDE1 = 0x96;
    FS_LEN0 = (u8)RECLEN; FS_LEN1 = (u8)(RECLEN >> 8);
    seek_page(PAGE0);
    wait_idle();

    bprint(1, 5, "TEST           OK E  BAD  LOW");
    build_tables();

    /* ---- 1: record 0, one fixed-address DMA ---- */
    bprint(1, 6, "1 DMA FIXED");
    FS_GRANT = 1;
    e = wait_level(2040) ? 0 : E_WAIT;
    full_level = level();
    clear_marks();
    p0 = pops();
    REG_INIDISP = 0x8F;
    vram_at(VWORD);
    dma_port(0x09, RECLEN - 2048);
    lw = low();                       /* the engine still had 2 KB to fetch */
    dma_port(0x09, 2048);
    vidx = 0;
    vram_read_at(VWORD);
    cap_at = 0;
    bad = check(1, RECLEN, PAGE0, RECLEN);
    cap_at = 0xFF;
    REG_INIDISP = 0x0F;
    if (bad) e |= E_VRAM;
    e |= counters(p0, RECLEN, 0);
    if (level() != 0 || (FS_STATUS & 0x06) || FS_GRANT != 1) e |= E_STATE;
    row(6, e, bad, lw);

    /* ---- 2: record 1, 8 KB incrementing, then fixed ---- */
    bprint(1, 7, "2 DMA INCREMENT");
    FS_GRANT = 2;
    e = wait_level(2040) ? 0 : E_WAIT;
    clear_marks();
    p0 = pops();
    REG_INIDISP = 0x8F;
    vram_at(VWORD);
    dma_port(0x01, 8192);
    dma_port(0x09, RECLEN - 8192 - 2048);
    lw = low();
    dma_port(0x09, 2048);
    vidx = 0;
    vram_read_at(VWORD);
    bad = check(2, RECLEN, PAGE0 + RECPAGES, RECLEN);
    REG_INIDISP = 0x0F;
    if (bad) e |= E_VRAM;
    e |= counters(p0, RECLEN, 0);
    if (level() != 0 || (FS_STATUS & 0x06) || FS_GRANT != 2) e |= E_STATE;
    row(7, e, bad, lw);

    /* ---- 3: record 2 through the HDMA siphon, screen on ---- */
    bprint(1, 8, "3 HDMA SIPHON");
    FS_GRANT = 3;
    e = wait_level(2040) ? 0 : E_WAIT;
    clear_marks();
    p0 = pops();
    lw = 0;
    hdma_setup();
    /* Nothing below may touch VRAM, CGRAM or the DMA registers until the
     * siphon stops: no printing. VMADD runs on by itself from frame to
     * frame (3,072 B a frame), so a stray or missing write shifts
     * everything after it. */
    wait_vb_start();
    vram_at(VWORD);
    REG_HDMAEN = 0xFF;
    for (k = 0; k < SIP_FRAMES; k++) {
        wait_vb_start();
        if (k == SIP_FRAMES - 2) lw = low();   /* before the record's tail */
    }
    REG_HDMAEN = 0;
    REG_INIDISP = 0x8F;
    vidx = 0;
    vram_read_at(VWORD);
    bad = check(3, SIP_BYTES, PAGE0 + 2 * RECPAGES, SIP_BYTES);
    REG_INIDISP = 0x0F;
    if (bad) e |= E_VRAM;
    e |= counters(p0, SIP_BYTES, 0);
    row(8, e, bad, lw);

    /* ---- 4: the tail of record 2, then 16 reads with nothing left ---- */
    bprint(1, 9, "4 UNDERRUN");
    e = wait_idle() ? 0 : E_WAIT;
    if (level() != RECLEN - SIP_BYTES) e |= E_STATE;
    clear_marks();
    p0 = pops();
    REG_INIDISP = 0x8F;
    vram_at(VWORD);
    dma_port(0x09, RECLEN - SIP_BYTES + 16);
    vidx = 0;
    vram_read_at(VWORD);
    /* $3AC00 + 36,864 = $43C00 */
    bad = check(4, RECLEN - SIP_BYTES + 16, PAGE0 + 2 * RECPAGES + (SIP_BYTES >> 8),
                RECLEN - SIP_BYTES);
    REG_INIDISP = 0x0F;
    if (bad) e |= E_VRAM;
    e |= counters(p0, RECLEN - SIP_BYTES, 16);
    if (level() != 0) e |= E_STATE;
    row(9, e, bad, low());

    /* ---- 5: seek to record 7, grant 2: it wraps to record 0 ---- */
    bprint(1, 10, "5 SEEK AND WRAP");
    seek_page(PAGE0 + 7 * RECPAGES);
    e = wait_idle() ? 0 : E_WAIT;
    if (level() != 0 || FS_GRANT != 0) e |= E_STATE;
    FS_GRANT = 2;
    if (!wait_level(2040)) e |= E_WAIT;
    clear_marks();
    p0 = pops();
    REG_INIDISP = 0x8F;
    vram_at(VWORD);
    dma_port(0x09, RECLEN);
    lw = low();                       /* across the record boundary */
    dma_port(0x09, 2048);
    vidx = 0;
    vram_read_at(VWORD);
    cap_at = 8;
    bad = check(5, RECLEN, PAGE0 + 7 * RECPAGES, RECLEN);
    cap_at = 0xFF;
    bad += check(5, 2048, PAGE0, 2048);
    REG_INIDISP = 0x0F;
    if (bad) e |= E_VRAM;
    e |= counters(p0, (u16)(RECLEN + 2048), 0);
    if (FS_GRANT != 2) e |= E_STATE;
    row(10, e, bad, lw);

    bprint(1, 12, "FULL LEVEL");
    bhex16(12, 12, full_level);
    bprint(18, 12, "TIMEOUTS");
    bhex8(27, 12, timeouts);
    if (have_bad) {
        bprint(1, 13, "FIRST BAD T");
        bhex8(13, 13, bad_test);
        bprint(16, 13, "AT");
        bhex16(19, 13, bad_idx);
        bprint(1, 14, "EXPECTED");
        bhex8(10, 14, bad_exp);
        bprint(13, 14, "GOT");
        bhex8(17, 14, bad_got);
    }
    /* the first 8 bytes of records 0 and 7: predicted, really on the
     * second bus, and what came through the port */
    diag(18, PAGE0, 0);
    diag(22, PAGE0 + 7 * RECPAGES, 8);

done:
    if (fails == 0) {
        bprint(1, 16, "FS1 PASS");
        backdrop(0x03E0);
    } else {
        bprint(1, 16, "FS1 FAIL");
        bhex16(10, 16, fails);
        backdrop(0x001F);
    }
    for (;;) ;
    return 0;
}
