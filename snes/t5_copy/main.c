/* ============================================================
 *  hx422_t5_copy — T5 gate ROM: the copy engine, the scratch and the
 *  staging window.
 *
 *  Each phase paints the whole backdrop before it starts, so where it
 *  stops can be read across the room:
 *
 *    1 red      the 65816 writes and reads PSRAM itself
 *    2 green    engine, no PSRAM at all: scratch -> staging
 *    3 yellow   engine: PSRAM -> scratch
 *    4 magenta  engine: scratch -> PSRAM
 *    5 cyan     engine: fill PSRAM
 *    6 white    engine: PSRAM -> staging
 *    7 orange   a plain release
 *    8 grey     a release with the staged upload armed
 *    9 dk green the verdict
 *   10 brown    reading VRAM back
 *   11 black    finished
 *
 *  A pure blue screen means the engine started a job and never reported
 *  it finished: the stub says so from WRAM rather than returning into a
 *  bus the engine may still be holding.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "build_id.h"

#define REG_INIDISP   (*(volatile u8 *)0x002100)
#define REG_VMAIN     (*(volatile u8 *)0x002115)
#define REG_VMADD     (*(volatile u16 *)0x002116)
#define REG_VMDATARDL (*(volatile u8 *)0x002139)
#define REG_VMDATARDH (*(volatile u8 *)0x00213A)
#define REG_HVBJOY    (*(volatile u8 *)0x004212)
#define REG_CGADD     (*(volatile u8 *)0x002121)
#define REG_CGDATA    (*(volatile u8 *)0x002122)

#define P_SEED   0x100000UL       /* bank $D0: the source bytes       */
#define P_BACK   0x101000UL       /* what comes back from the scratch */
#define P_FILL   0x102000UL       /* the fill's landing ground        */
#define P_MAP    0x103000UL       /* the staged tilemap row           */
#define LEN      2048
#define FILL_LEN 512
#define TINY     8
#define ROW      20
#define COLS     32

u16 fails;
u16 frame_count;

/* Assigned in main, never initialised here: 816-tcc drops the bank byte
 * from a static pointer initialiser, so (u8 *)0xD00000UL becomes
 * $00:0000 -- which quietly aims every "PSRAM" write at work RAM. */
static u8 *seed;
static u8 *back;
static u8 *fill;
static u8 *map;

static u8 pat(u16 i)    { return (u8)(i * 5 + 1); }
static u8 edited(u16 i) { return (i & 3) ? pat(i) : (u8)(pat(i) ^ 0xFF); }

/* the text layer's mapping: space 0, digits 1-10, A-Z 11-36 */
static u8 tile_of(char c) {
    if (c >= '0' && c <= '9') return (u8)(c - '0' + 1);
    if (c >= 'A' && c <= 'Z') return (u8)(c - 'A' + 11);
    return 0;
}

/* The PPU drops VRAM writes while it is drawing, so every line this test
 * prints is written with the display blanked. Learned the hard way: the
 * rows this test was asked to report came out half written. */
static void blanked_print(u16 x, u16 y, const char *t) {
    REG_INIDISP = 0x8F;
    tm_print(x, y, t);
    REG_INIDISP = 0x0F;
}

static void blanked_hex8(u16 x, u16 y, u16 v) {
    REG_INIDISP = 0x8F;
    tm_hex8(x, y, v);
    REG_INIDISP = 0x0F;
}

static void blanked_hex16(u16 x, u16 y, u16 v) {
    REG_INIDISP = 0x8F;
    tm_hex16(x, y, v);
    REG_INIDISP = 0x0F;
}

static void backdrop(u16 c) {
    while (REG_HVBJOY & 0x80) ;
    while (!(REG_HVBJOY & 0x80)) ;       /* CGRAM is only safe in vblank */
    REG_CGADD = 0;
    REG_CGDATA = (u8)c;
    REG_CGDATA = (u8)(c >> 8);
}

static void phase(u16 n) {
    static const u16 col[12] = { 0x1400, 0x001F, 0x03E0, 0x03FF, 0x021F,
                                 0x7FE0, 0x0180, 0x4210, 0x0067, 0x1400,
                                 0x000C, 0x0000 };
    blanked_print(1, 2, "PHASE");
    blanked_hex8(7, 2, n);
    backdrop(col[n]);
}

static void step(u16 row, u16 ok, u16 v) {
    blanked_print(18, row, ok ? "OK" : "NO");
    blanked_hex16(21, row, v);
    if (!ok) fails++;
}

static void frame(void) {
    hx_wait_vblank();
    frame_count++;
    blanked_hex16(11, 2, frame_count);
}

int main(void) {
    u16 i, e;
    u8 lo, hi;
    const char *line = "STAGED DURING A RELEASE";

    seed = (u8 *)0xD00000UL;
    back = (u8 *)0xD01000UL;
    fill = (u8 *)0xD02000UL;
    map  = (u8 *)0xD03000UL;

    tm_setup();
    tm_print(1, 1, "T5 BUILD");
    tm_print(10, 1, HX_BUILD);
    if (!hx_sig_ok || hx_core_rev < 6 || hx_core_rev >= 28) {
        tm_print(1, 3, "NEEDS CORE 0 6-0 27 COPY ENGINE");
        tm_print(1, 4, "CORE REV");
        tm_dec2(10, 4, hx_core_rev);
        tm_screen_on();
        for (;;) ;
    }
    tm_print(1, 3, "CORE REV");
    tm_dec2(10, 3, hx_core_rev);
    tm_print(1, 4,  "PSRAM BY HAND");
    tm_print(1, 5,  "SCRATCH TO STAGING");
    tm_print(1, 6,  "PSRAM TO SCRATCH");
    tm_print(1, 7,  "SCRATCH TO PSRAM");
    tm_print(1, 8,  "FILL PSRAM");
    tm_print(1, 9,  "PSRAM TO STAGING");
    tm_print(1, 10, "PLAIN RELEASE");
    tm_print(1, 11, "UPLOAD IN RELEASE");
    tm_print(1, 12, "VRAM READBACK");
    tm_screen_on();

    /* ---- 1. the 65816's own PSRAM access ---- */
    phase(1);
    for (i = 0; i < LEN; i++) seed[i] = pat(i);
    e = 0;
    for (i = 0; i < LEN; i++) if (seed[i] != pat(i)) e++;
    step(4, e == 0, e);

    /* ---- 2. the engine with no PSRAM in sight: scratch -> staging.
     *        Nothing takes the bus, so this one polls from ROM. ---- */
    phase(2);
    for (i = 0; i < TINY; i++) HX_SCRATCH_MEM[i] = pat(i);
    for (i = 0; i < TINY; i++) HX_STAGE_MEM[i] = 0;
    hx_copy(HX_STAGE, 0UL, HX_SCRATCH, 0UL, TINY);
    e = 0;
    for (i = 0; i < TINY; i++) if (HX_STAGE_MEM[i] != pat(i)) e++;
    step(5, e == 0, e);

    /* What is actually sitting in work RAM where the engine's stub is
     * supposed to be? The release stub next to it is known good, so show
     * both: if these differ from the ROM's copy, the jump lands in
     * garbage and the CPU dies before the stub can report anything. */
    {
        volatile u8 *eng = (volatile u8 *)0x0003D4UL;
        volatile u8 *rel = (volatile u8 *)0x0002CAUL;
        blanked_print(1, 17, "ENG STUB");
        for (i = 0; i < 6; i++) blanked_hex8(10 + i * 3, 17, eng[i]);
        blanked_print(1, 18, "REL STUB");
        for (i = 0; i < 6; i++) blanked_hex8(10 + i * 3, 18, rel[i]);
    }

    /* ---- 3. the smallest possible PSRAM job: two bytes ---- */
    phase(3);
    for (i = 0; i < TINY; i++) HX_SCRATCH_MEM[i] = 0xEE;
    hx_copy(HX_SCRATCH, 0UL, HX_PSRAM, P_SEED, 2);
    e = 0;
    for (i = 0; i < 2; i++) if (HX_SCRATCH_MEM[i] != pat(i)) e++;
    step(6, e == 0, e);

    /* ---- 3b. the same thing in bulk ---- */
    phase(4);
    for (i = 0; i < LEN; i++) HX_SCRATCH_MEM[i] = 0xEE;
    hx_copy(HX_SCRATCH, 0UL, HX_PSRAM, P_SEED, LEN);
    e = 0;
    for (i = 0; i < LEN; i++) if (HX_SCRATCH_MEM[i] != pat(i)) e++;
    step(6, e == 0, e);

    /* ---- 4. the 65816 edits the scratch, then scratch -> PSRAM ---- */
    phase(5);
    for (i = 0; i < LEN; i += 4) HX_SCRATCH_MEM[i] ^= 0xFF;
    for (i = 0; i < LEN; i++) back[i] = 0;
    hx_copy(HX_PSRAM, P_BACK, HX_SCRATCH, 0UL, LEN);
    e = 0;
    for (i = 0; i < LEN; i++) if (back[i] != edited(i)) e++;
    step(7, e == 0, e);

    /* ---- 5. fill PSRAM ---- */
    phase(6);
    for (i = 0; i < FILL_LEN + 2; i++) fill[i] = 0;
    hx_fill(HX_PSRAM, P_FILL, 0xA5, FILL_LEN);
    e = 0;
    for (i = 0; i < FILL_LEN; i++) if (fill[i] != 0xA5) e++;
    if (fill[FILL_LEN] != 0) e++;
    step(8, e == 0, e);

    /* ---- 6. a tilemap row: PSRAM -> staging ---- */
    phase(7);
    for (i = 0; i < COLS; i++) {
        map[i * 2]     = (i < 23) ? tile_of(line[i]) : 0;
        map[i * 2 + 1] = 0;
    }
    hx_copy(HX_STAGE, 0UL, HX_PSRAM, P_MAP, COLS * 2);
    e = 0;
    for (i = 0; i < COLS * 2; i++) if (HX_STAGE_MEM[i] != map[i]) e++;
    step(9, e == 0, e);

    /* ---- 7. a plain release ---- */
    blanked_print(1, 14, "WATCH ROW 20 WHILE DK GREEN");
    for (i = 0; i < 30; i++) frame();
    phase(8);
    hx_release_hold(1000);
    step(10, hx_cmd_status == 0, hx_cmd_status);

    /* ---- 8. the handler uploads the staged row mid-release ---- */
    for (i = 0; i < 30; i++) frame();
    phase(9);
    hx_stage_upload(ROW * COLS, 0, COLS * 2);
    for (i = 0; i < 4; i++) frame();
    hx_release_hold(2000);
    step(11, hx_cmd_status == 0, hx_cmd_status);

    phase(10);
    blanked_print(1, 16, fails ? "T5 FAIL" : "T5 PASS");
    if (fails) blanked_hex16(9, 16, fails);
    for (i = 0; i < 30; i++) frame();

    /* ---- reading VRAM back, last, so it can hide nothing ---- */
    phase(11);
    REG_INIDISP = 0x8F;                  /* VRAM is only ours while blanked */
    /* The read port prefetches, and exactly when it advances depends on
     * VMAIN. A dummy read of $2139 alone discards the stale low byte
     * without advancing (the increment is on $213A), so the loop then
     * walks words in step. The first four words are shown either way:
     * the row on screen is the real gate, this check only corroborates. */
    REG_VMAIN = 0x80;
    REG_VMADD = ROW * COLS;
    lo = REG_VMDATARDL;                  /* discard: prefetch low byte */
    e = 0;
    for (i = 0; i < COLS; i++) {
        lo = REG_VMDATARDL;
        hi = REG_VMDATARDH;
        if (i < 4) {
            blanked_hex8(1 + i * 6, 19, lo);
            blanked_hex8(4 + i * 6, 19, map[i * 2]);
        }
        if (lo != map[i * 2] || hi != map[i * 2 + 1]) e++;
    }
    REG_INIDISP = 0x0F;
    /* Informational: read back through the PPU's prefetch, not part of
     * the verdict. Row 20 appearing during the release is the gate. */
    blanked_print(18, 12, e == 0 ? "OK" : "??");
    blanked_hex16(21, 12, e);
    blanked_print(1, 16, fails ? "T5 FAIL" : "T5 PASS");
    if (fails) blanked_hex16(9, 16, fails);

    phase(11);
    for (;;) frame();
    return 0;
}
