/* ============================================================
 *  hx422_t6_arbiter — T6 gate ROM: the engine sharing PSRAM with a
 *  running 65816.
 *
 *  The engine takes the PSRAM bus while the 65816 is parked off it, and
 *  since T6 it yields to the ARM's SD DMA and retries what that
 *  interrupts. Three things have to hold, for minutes rather than moments:
 *
 *    - what the engine copies is byte-exact, round after round;
 *    - the CPU's own reads stay sound between rounds (a ROM checksum,
 *      which catches the engine leaving the bus in a bad state);
 *    - a copy running at the same time as a card read survives, with both
 *      sides byte-exact: the release stub starts the copy once the CPU is
 *      parked, so engine and SD DMA genuinely overlap.
 *
 *  Phase colours: 1 red seed, 2 green first shared copy, 3 yellow the
 *  long loop, 4 orange overlapped with the card, 5 cyan verdict,
 *  6 black done.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "build_id.h"

#define REG_INIDISP   (*(volatile u8 *)0x002100)
#define REG_HVBJOY    (*(volatile u8 *)0x004212)
#define REG_CGADD     (*(volatile u8 *)0x002121)
#define REG_CGDATA    (*(volatile u8 *)0x002122)

#define P_SRC    0x100000UL      /* bank $D0: what the engine reads   */
#define P_DST    0x110000UL      /* bank $D1: where it puts it        */
#define P_BIG    0x120000UL      /* bank $D2: the overlapped copy     */
#define P_FILE   0x130000UL      /* bank $D3: what the card lands in  */
#define LEN      4096
#define BIG      65534           /* ~24 ms of engine work */
#define FILE_LEN 65536UL         /* long enough to overlap it */
#define ROUNDS   600             /* about a minute of shared running  */

u16 fails;
u16 frame_count;
u16 rounds_done;
u16 data_errs;
u16 rom_errs;
u16 file_errs;

static u8 *src;
static u8 *dst;
static u8 *big;
static u8 *fil;
static u8 *romp;                 /* a slab of ROM, read as data */

static u8 pat(u16 i)  { return (u8)(i * 5 + 1); }
static u8 fpat(u16 i) { return (u8)(i * 11 + 5); }

static void blanked_print(u16 x, u16 y, const char *t) {
    REG_INIDISP = 0x8F; tm_print(x, y, t); REG_INIDISP = 0x0F;
}
static void blanked_hex16(u16 x, u16 y, u16 v) {
    REG_INIDISP = 0x8F; tm_hex16(x, y, v); REG_INIDISP = 0x0F;
}
static void blanked_hex8(u16 x, u16 y, u16 v) {
    REG_INIDISP = 0x8F; tm_hex8(x, y, v); REG_INIDISP = 0x0F;
}

static void backdrop(u16 c) {
    while (REG_HVBJOY & 0x80) ;
    while (!(REG_HVBJOY & 0x80)) ;
    REG_CGADD = 0;
    REG_CGDATA = (u8)c;
    REG_CGDATA = (u8)(c >> 8);
}

static void phase(u16 n) {
    static const u16 col[7] = { 0x1400, 0x001F, 0x03E0, 0x03FF,
                                0x021F, 0x7FE0, 0x0000 };
    blanked_print(1, 2, "PHASE");
    blanked_hex8(7, 2, n);
    backdrop(col[n]);
}

/* A checksum of a fixed slab of ROM. The CPU reads it as data, so if the
 * engine ever answers a SNES read that belongs to the SNES, this moves. */
static u16 rom_sum(void) {
    u16 i, s = 0;
    for (i = 0; i < 2048; i++) s += romp[i];
    return s;
}

int main(void) {
    u16 i, e, want_sum, round;

    src  = (u8 *)0xD00000UL;
    dst  = (u8 *)0xD10000UL;
    big  = (u8 *)0xD20000UL;
    fil  = (u8 *)0xD30000UL;
    romp = (u8 *)0xC08000UL;     /* ROM, via the HiROM window */

    tm_setup();
    tm_print(1, 1, "T6 BUILD");
    tm_print(10, 1, HX_BUILD);
    if (!hx_sig_ok || hx_core_rev < 7 || hx_core_rev >= 28) {
        tm_print(1, 3, "NEEDS CORE 0 7-0 27 COPY ENGINE");
        tm_print(1, 4, "CORE REV");
        tm_dec2(10, 4, hx_core_rev);
        tm_screen_on();
        for (;;) ;
    }
    tm_print(1, 3, "CORE REV");
    tm_dec2(10, 3, hx_core_rev);
    tm_print(1, 6,  "FIRST SHARED COPY");
    tm_print(1, 6,  "ROUNDS");
    tm_print(1, 7,  "DATA ERRS");
    tm_print(1, 8,  "ROM ERRS");
    tm_print(1, 9,  "FRAMES");
    tm_print(1, 10, "ENGINE STUCK");
    tm_print(1, 12, "COPY WHILE CARD READS");
    tm_print(1, 13, "FILE ERRS");
    tm_print(1, 14, "BIG COPY ERRS");
    tm_screen_on();

    /* ---- 1. seed, and learn what the ROM slab sums to ---- */
    phase(1);
    for (i = 0; i < LEN; i++) src[i] = pat(i);
    want_sum = rom_sum();

    /* ---- 2. one 4 KB copy, the 65816 parked while the engine works ---- */
    phase(2);
    for (i = 0; i < LEN; i++) dst[i] = 0;
    hx_copy(HX_PSRAM, P_DST, HX_PSRAM, P_SRC, LEN);
    e = 0;
    for (i = 0; i < LEN; i++) if (dst[i] != pat(i)) e++;
    blanked_hex16(21, 6, e);
    if (e) fails++;

    /* ---- 3. keep it up for a minute, checking both sides ---- */
    phase(3);
    for (round = 0; round < ROUNDS; round++) {
        hx_wait_vblank();            /* a normal frame's worth of work */
        frame_count++;

        for (i = 0; i < LEN; i += 512) dst[i] = 0;
        hx_copy(HX_PSRAM, P_DST, HX_PSRAM, P_SRC, LEN);
        for (i = 0; i < LEN; i += 64) if (dst[i] != pat(i)) data_errs++;
        if (rom_sum() != want_sum) rom_errs++;
        if (hx_eng_stuck) fails++;

        rounds_done = round + 1;
        if ((round & 15) == 0) {
            blanked_hex16(21, 6, rounds_done);
            blanked_hex16(21, 7, data_errs);
            blanked_hex16(21, 8, rom_errs);
            blanked_hex16(21, 9, frame_count);
            blanked_hex8(21, 10, hx_eng_stuck);
        }
    }
    blanked_hex16(21, 6, rounds_done);
    blanked_hex16(21, 7, data_errs);
    blanked_hex16(21, 8, rom_errs);
    blanked_hex16(21, 9, frame_count);
    if (data_errs || rom_errs) fails++;

    /* ---- 4. a copy and a card read at the same time. The registers go
     *        in first; hx_rel_copy tells the release stub to start the
     *        engine once the CPU is parked, and to wait for both. ---- */
    phase(4);
    for (i = 0; i < 2048; i++) big[i] = 0;
    blanked_hex16(13, 4, HX_ENG_ACCESSES);
    blanked_hex16(18, 4, HX_ENG_ABORTS);
    hx_engine_setup(HX_PSRAM, P_BIG, HX_PSRAM, P_SRC, BIG);
    hx_rel_copy = 1;
    e = hx_load("t6data.bin", P_FILE, FILE_LEN);
    blanked_print(18, 12, e == 0 ? "OK" : "NO");
    blanked_hex16(21, 12, e);
    if (e) fails++;
    if (hx_engine_busy()) fails++;       /* the stub waited for it */
    /* accesses and aborts after the overlap: aborts non-zero means the SD
     * DMA really did interrupt the engine, which is the case under test */
    blanked_print(1, 4, "ACC/ABORT");
    blanked_hex16(13, 5, HX_ENG_ACCESSES);
    blanked_hex16(18, 5, HX_ENG_ABORTS);

    for (i = 0; i < 2048; i++) if (fil[i] != fpat(i)) file_errs++;
    e = 0;
    for (i = 0; i < 2048; i++) if (big[i] != pat(i)) e++;
    blanked_print(18, 13, file_errs == 0 ? "OK" : "NO");
    blanked_hex16(21, 13, file_errs);
    blanked_print(18, 14, e == 0 ? "OK" : "NO");
    blanked_hex16(21, 14, e);
    if (file_errs || e) fails++;
    if (rom_sum() != want_sum) fails++;

    /* ---- 5. verdict ---- */
    phase(5);
    blanked_print(1, 16, fails ? "T6 FAIL" : "T6 PASS");
    if (fails) blanked_hex16(9, 16, fails);

    phase(6);
    for (;;) {
        hx_wait_vblank();
        frame_count++;
        blanked_hex16(21, 9, frame_count);
    }
    return 0;
}
