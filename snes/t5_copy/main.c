/* ============================================================
 *  hx422_t5_copy — T5 gate ROM: the copy engine, the scratch and the
 *  staging window.
 *
 *  1. PSRAM -> scratch, the 65816 edits the scratch, scratch -> PSRAM,
 *     and every byte checks out. Plus a fill straight into PSRAM.
 *  2. A row of text is copied into the staging window, then uploaded to
 *     VRAM by the vblank handler *during* a 2-second release: the line
 *     appears while the backdrop is blue and PSRAM belongs to the ARM.
 *     Afterwards the ROM reads VRAM back and checks it.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"

#define REG_INIDISP   (*(volatile u8 *)0x002100)
#define REG_VMAIN     (*(volatile u8 *)0x002115)
#define REG_VMADD     (*(volatile u16 *)0x002116)
#define REG_VMDATARDL (*(volatile u8 *)0x002139)
#define REG_VMDATARDH (*(volatile u8 *)0x00213A)

#define P_SEED   0x100000UL       /* bank $D0: the source bytes       */
#define P_BACK   0x101000UL       /* what comes back from the scratch */
#define P_FILL   0x102000UL       /* the fill's landing ground        */
#define P_MAP    0x103000UL       /* the staged tilemap row           */
#define LEN      2048
#define FILL_LEN 512
#define ROW      20
#define COLS     32

u16 fails;
u16 frame_count;

static u8 *seed = (u8 *)0xD00000UL;
static u8 *back = (u8 *)0xD01000UL;
static u8 *fill = (u8 *)0xD02000UL;
static u8 *map  = (u8 *)0xD03000UL;

static u8 pat(u16 i)      { return (u8)(i * 5 + 1); }
static u8 edited(u16 i)   { return (i & 3) ? pat(i) : (u8)(pat(i) ^ 0xFF); }

/* the text layer's mapping: space 0, digits 1-10, A-Z 11-36 */
static u8 tile_of(char c) {
    if (c >= '0' && c <= '9') return (u8)(c - '0' + 1);
    if (c >= 'A' && c <= 'Z') return (u8)(c - 'A' + 11);
    return 0;
}

static void step(u16 row, const char *label, u16 ok) {
    tm_print(1, row, label);
    if (ok) {
        tm_print(22, row, "OK");
    } else {
        tm_print(22, row, "NO");
        fails++;
    }
}

static void value(u16 row, u16 v) { tm_hex16(26, row, v); }

static void frame(void) {
    hx_wait_vblank();
    frame_count++;
    tm_hex16(25, 1, frame_count);
}

int main(void) {
    u16 i, e;
    u8 lo, hi;
    const char *line = "STAGED DURING A RELEASE";

    tm_setup();
    tm_print(1, 1, "HX422 T5 COPY ENGINE");
    if (!hx_sig_ok || hx_core_rev < 5) {
        tm_print(1, 3, "NEEDS LEAN CORE 0 5 STOPPED");
        tm_print(1, 4, "CORE REV");
        tm_dec2(10, 4, hx_core_rev);
        tm_screen_on();
        for (;;) ;
    }
    tm_print(1, 3, "CORE REV");
    tm_dec2(10, 3, hx_core_rev);
    tm_screen_on();

    /* ---- seed PSRAM from the 65816 (writes are allowed up here) ---- */
    for (i = 0; i < LEN; i++) seed[i] = pat(i);

    /* ---- PSRAM -> scratch ---- */
    for (i = 0; i < LEN; i++) HX_SCRATCH_MEM[i] = 0xEE;
    hx_copy(HX_SCRATCH, 0UL, HX_PSRAM, P_SEED, LEN);
    e = 0;
    for (i = 0; i < LEN; i++) if (HX_SCRATCH_MEM[i] != pat(i)) e++;
    step(5, "PSRAM TO SCRATCH", e == 0);
    value(5, e);

    /* ---- the 65816 edits the scratch in place ---- */
    for (i = 0; i < LEN; i += 4) HX_SCRATCH_MEM[i] ^= 0xFF;

    /* ---- scratch -> PSRAM ---- */
    for (i = 0; i < LEN; i++) back[i] = 0;
    hx_copy(HX_PSRAM, P_BACK, HX_SCRATCH, 0UL, LEN);
    e = 0;
    for (i = 0; i < LEN; i++) if (back[i] != edited(i)) e++;
    step(6, "SCRATCH TO PSRAM", e == 0);
    value(6, e);

    /* ---- fill straight into PSRAM ---- */
    for (i = 0; i < FILL_LEN + 2; i++) fill[i] = 0;
    hx_fill(HX_PSRAM, P_FILL, 0xA5, FILL_LEN);
    e = 0;
    for (i = 0; i < FILL_LEN; i++) if (fill[i] != 0xA5) e++;
    if (fill[FILL_LEN] != 0) e++;            /* and not one byte further */
    step(7, "FILL PSRAM", e == 0);
    value(7, e);

    /* ---- build a tilemap row in PSRAM, then stage it ---- */
    for (i = 0; i < COLS; i++) {
        map[i * 2]     = (i < 23) ? tile_of(line[i]) : 0;
        map[i * 2 + 1] = 0;                  /* palette 0, no flip */
    }
    hx_copy(HX_STAGE, 0UL, HX_PSRAM, P_MAP, COLS * 2);
    e = 0;
    for (i = 0; i < COLS * 2; i++) if (HX_STAGE_MEM[i] != map[i]) e++;
    step(8, "PSRAM TO STAGING", e == 0);
    value(8, e);

    /* ---- the handler uploads it mid-release ---- */
    tm_print(1, 10, "WATCH ROW 20 WHILE BLUE");
    for (i = 0; i < 60; i++) frame();
    hx_stage_upload(ROW * COLS, 0, COLS * 2);
    hx_release_hold(2000);
    step(11, "UPLOAD IN RELEASE", hx_cmd_status == 0);

    /* ---- read VRAM back and check what landed ---- */
    REG_INIDISP = 0x8F;                      /* forced blank: VRAM is ours */
    REG_VMAIN = 0x80;
    REG_VMADD = ROW * COLS;
    lo = REG_VMDATARDL; hi = REG_VMDATARDH;  /* prefetch, thrown away */
    REG_VMADD = ROW * COLS;
    e = 0;
    for (i = 0; i < COLS; i++) {
        lo = REG_VMDATARDL;
        hi = REG_VMDATARDH;
        if (lo != map[i * 2] || hi != map[i * 2 + 1]) e++;
    }
    REG_INIDISP = 0x0F;
    step(12, "VRAM READBACK", e == 0);
    value(12, e);

    tm_print(1, 14, fails ? "T5 FAIL" : "T5 PASS");
    if (fails) tm_hex16(9, 14, fails);

    for (;;) frame();
    return 0;
}
