/* ============================================================
 *  hx422_menu -- every test ROM from one menu, for a validation run.
 *
 *  Pick a test and press A: it's loaded over this ROM from the same folder
 *  and started (hx_chain). The ROMs are the ordinary ones, unchanged by
 *  being run from here. Press the console's RESET to come back: every ROM's
 *  hx_init sees the session below and loads this one again. T4 tests that
 *  button, so it comes back on the second RESET.
 *
 *  The list remembers where you are and what you marked, in the WRAM a
 *  RESET keeps. The FXPak's own menu clears it.
 *
 *    UP / DOWN       choose            LEFT / RIGHT   a page at a time
 *    A or START      run it
 *    B               mark PASS, next   Y              mark FAIL, next
 *    X               clear the mark    L+R+SELECT     clear them all
 *
 *  This ROM never starts the APU. hx_apu_init needs the SPC at its boot
 *  ROM, which only a real reset gives, so a test run from here finds it
 *  there, the same as after a power-on.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "hx422_int.h"

/* the session: $7F:FFC0, the top of WRAM. hxrt.asm reads the tag and the state */
#define S_TAG0    (*(volatile u16 *)0x7FFFC0UL)    /* "HM" */
#define S_TAG1    (*(volatile u16 *)0x7FFFC2UL)    /* "EN" */
#define S_STATE   (*(volatile u16 *)0x7FFFC4UL)    /* 0 none, 1 run, 3 run (RESET once) */
#define S_CURSOR  (*(volatile u16 *)0x7FFFC6UL)
#define S_MARKS   ((volatile u8 *)0x7FFFC8UL)      /* one a test */

#define ROM_BYTES 131072UL      /* every test ROM: 1 Mbit */
#define LIST_Y    4
#define LIST_ROWS 18
#define M_NONE    0
#define M_PASS    1
#define M_FAIL    2

typedef struct {
    const char *file, *title;   /* 24 characters of title at most */
    const char *l1, *l2;        /* what to look for, 30 at most */
    u16 state;                  /* the session state it starts with */
} test_t;

static const test_t tests[] = {
    /* start-up, files, PSRAM */
    { "hx422_t1.sfc", "T1 PING", "REPLY MATCHES, FAIL 0000", "AND THE CLOCK TICKS", 1 },
    { "hx422_t2.sfc", "T2 RELEASE AND LOAD", "STATUS 00  ERRS 0000", "VERIFY OK", 1 },
    { "hx422_t3.sfc", "T3 FILE HANDLES", "EVERY STEP OK", "T3OUT.BIN = EXPECTED, ON A PC", 1 },
    { "hx422_t4.sfc", "T4 VBLANK AND TICKS", "RESET ONCE: AT RESET 01", "RESET AGAIN: BACK TO THE MENU", 3 },
    { "hx422_ps1.sfc", "PS1 PSRAM PLACEMENT", "EVERY LINE OK", "ALL OK AT THE BOTTOM", 1 },
    { "hx422_mv1.sfc", "MV1 PSRAM TO SRAM MOVER", "EVERY ROW OK", "ALL OK AT THE BOTTOM", 1 },
    { "hx422_sw1.sfc", "SW1 CORE SWAP", "EVERY ROW OK, MS EACH SWAP", "NEEDS A -BRINGUP CORE", 1 },
    { "hx422_m1.sfc", "M1 HARDWARE MULTIPLIER", "EDGES FAIL 0000", "RANDOM FAIL 0000, OK COUNTS UP", 1 },
    /* the second bus and the streams */
    { "hx422_g0.sfc", "G0 SECOND BUS SRAM", "GREEN BACKDROP", "G0 PASS", 1 },
    { "hx422_g1.sfc", "G1 SD TO SECOND BUS", "EVERY ROW OK, NO MISSES", "MAY ASK FOR ANOTHER CORE REV", 1 },
    { "hx422_g3b.sfc", "G3B SPI BURST", "RUNS ALONE, NO BUTTONS", "EVERY TEST CLEAN", 1 },
    { "hx422_fs1.sfc", "FS1 FMV STREAM PORT", "GREEN BACKDROP", "BLUE RUNNING, RED FAIL", 1 },
    { "hx422_fs2.sfc", "FS2 TWO-LAYER FMV LOOP", "GREEN BACKDROP", "SUBTITLE BAND FROM LINE 177", 1 },
    /* sound, by ear */
    { "hx422_g2.sfc", "G2 MIXER SOUND BOARD", "A B X Y L R SELECT: SOUNDS", "OVERRUNS 00, PASSES MOVE", 1 },
    { "hx422_g2b.sfc", "G2B WAV FORMATS", "A: ARPEGGIO  B: LOOP", "SEAM SILENT, OVERRUNS 00", 1 },
    { "hx422_g3.sfc", "G3 ONE STREAM", "THE SONG PLAYS", "LOOP SEAM INAUDIBLE", 1 },
    { "hx422_g4.sfc", "G4 WHOLE AUDIO CORE", "START: MUSIC  A: VOICE", "OVR 00, MOUTH MOVES", 1 },
    { "hx422_exsfx.sfc", "EX SOUND EFFECTS", "A B Y: SOUNDS  LEFT/RIGHT: PAN", "X: HUM  L/R: BEND IT", 1 },
    { "hx422_exmus.sfc", "EX MUSIC", "START: PLAY  UP/DOWN: VOLUME", "B: FADE  Y: LOADS, NO DROPOUT", 1 },
    { "hx422_exvoi.sfc", "EX VOICE LINES", "A: PREPARE  B: PLAY ON CUE", "THE MOUTH FOLLOWS THE LINE", 1 },
    { "hx422_sf1.sfc", "SF1 HANDLES AND LOOPS", "A B Y X: SOUNDS  L: LOOP", "Y CLIMBS, DROPS BACK TWICE", 1 },
    { "hx422_fx1.sfc", "FX1 ECHO AND REVERB", "B: ECHO  Y: REVERB  L/R: NEXT", "OVR 00", 1 },
    { "hx422_vc1.sfc", "VC1 LIVE VOICE CONTROL", "A: LOOP  LEFT/RIGHT: PAN", "UP/DOWN: VOLUME  X: ORBIT", 1 },
    /* the actor engine and mode 7, by eye */
    { "hx422_a1.sfc", "A1 ACTOR DEPTH SORT", "LOWER FEET ALWAYS IN FRONT", "L/R: SELECT  Y: WALK", 1 },
    { "hx422_a2.sfc", "A2 ACTOR FLICKER", "LOSERS TAKE TURNS", "THE HUD BOXES NEVER BLINK", 1 },
    { "hx422_a3.sfc", "A3 ACTOR COLLIDER", "TOUCHING ACTORS TURN RED", "CROSSES MARK THE CONTACTS", 1 },
    { "hx422_m71.sfc", "M71 MODE 7 FLOOR", "D-PAD: MOVE  L/R: LOOK", "A: FACES THE RED LANDMARK", 1 },
    /* a whole game, and FMV */
    { "hx422_game.sfc", "GAME SKELETON", "SELECT: SCENE  A: DIALOGUE", "MUSIC PLAYS THROUGH LOADS", 1 },
    { "hx422_exfmv.sfc", "EX FMV", "ST 00, SKIPPED 0", "SHOWN = FRAMES", 1 },
    { "hx422_fmvdemo.sfc", "FMV DEMO, BOTH MODES", "A: PLAY A CLIP", "SUBS AND TRACKS SWITCH LIVE", 1 },
    { "hx422_fmvgame.sfc", "FMV UNDER A GAME", "D-PAD: SHIP  L/R: SOUNDTRACK", "STALE 0", 1 },
};
#define N_TESTS ((u16)(sizeof tests / sizeof tests[0]))

u16 cursor, top;

static void row_blank(u16 x, u16 y, u16 wide)
{
    static const char sp[] = "                              ";     /* 30 */
    hx_text_print(x, y, wide == 30 ? sp : sp + (30 - wide));
}

static void draw_row(u16 i)
{
    u16 y = LIST_Y + i - top, m = S_MARKS[i];
    hx_text_print(1, y, i == cursor ? ">" : " ");
    hx_text_print(3, y, m == M_PASS ? "P" : m == M_FAIL ? "F" : " ");
    row_blank(5, y, 24);
    hx_text_print(5, y, tests[i].title);
}

static void draw_counts(void)
{
    u16 i, p = 0, f = 0;
    for (i = 0; i < N_TESTS; i++) {
        if (S_MARKS[i] == M_PASS) p++;
        else if (S_MARKS[i] == M_FAIL) f++;
    }
    hx_text_dec2(7, 2, p);
    hx_text_dec2(16, 2, f);
    hx_text_dec2(25, 2, N_TESTS - p - f);
}

static void draw_all(void)
{
    u16 i;
    if (cursor < top) top = cursor;
    if (cursor >= top + LIST_ROWS) top = cursor - LIST_ROWS + 1;
    for (i = 0; i < LIST_ROWS; i++)
        if (top + i < N_TESTS)
            draw_row(top + i);
    row_blank(1, 23, 30);
    row_blank(1, 24, 30);
    row_blank(1, 25, 30);
    hx_text_print(1, 23, tests[cursor].l1);
    hx_text_print(1, 24, tests[cursor].l2);
    draw_counts();
}

static void run(u16 i)
{
    u16 st = hx_open(0, tests[i].file, HX_READ);
    if (st) {                   /* before anything is overwritten */
        row_blank(1, 25, 30);
        hx_text_print(1, 25, "NOT ON THE CARD, STATUS");
        hx_text_hex8(25, 25, st);
        return;
    }
    hx_close(0);
    S_CURSOR = i;
    S_STATE = tests[i].state;
    hx_chain(tests[i].file, ROM_BYTES);
}

static void mark(u16 how)
{
    S_MARKS[cursor] = (u8)how;
    if (how != M_NONE && cursor + 1 < N_TESTS) cursor++;
    draw_all();
}

int main(void)
{
    u16 n, i;

    hx_text_init();
    if (!hx_sig_ok) {
        hx_text_print(1, 1, "NOT THE HX422 CORE");
        hx_text_screen_on();
        for (;;) ;
    }
    hx_text_shadow_on();

    if (S_TAG0 != 0x4D48 || S_TAG1 != 0x4E45 || S_CURSOR >= N_TESTS) {
        for (i = 0; i < N_TESTS; i++) S_MARKS[i] = M_NONE;
        S_CURSOR = 0;
        S_TAG0 = 0x4D48;
        S_TAG1 = 0x4E45;
    }
    S_STATE = 0;
    cursor = S_CURSOR;

    hx_text_print(1, 0, "HX-422 TEST MENU");
    hx_text_print(23, 0, "REV");
    hx_text_dec2(27, 0, hx_core_rev);
    hx_text_print(1, 2, "PASS");
    hx_text_print(10, 2, "FAIL");
    hx_text_print(19, 2, "LEFT");
    hx_text_print(1, 26, "A RUN B PASS Y FAIL X CLEAR");
    hx_text_print(1, 27, "RESET IN A TEST: BACK HERE");
    draw_all();
    hx_text_screen_on();

    for (;;) {
        hx_wait_vblank();
        n = hx_pad_new[0];
        if (n & HX_PAD_UP) {
            cursor = cursor ? cursor - 1 : N_TESTS - 1;
            draw_all();
        } else if (n & HX_PAD_DOWN) {
            cursor = cursor + 1 < N_TESTS ? cursor + 1 : 0;
            draw_all();
        } else if (n & HX_PAD_LEFT) {
            cursor = cursor > LIST_ROWS ? cursor - LIST_ROWS : 0;
            draw_all();
        } else if (n & HX_PAD_RIGHT) {
            cursor = cursor + LIST_ROWS < N_TESTS ? cursor + LIST_ROWS : N_TESTS - 1;
            draw_all();
        } else if (n & (HX_PAD_A | HX_PAD_START)) {
            run(cursor);
        } else if (n & HX_PAD_B) {
            mark(M_PASS);
        } else if (n & HX_PAD_Y) {
            mark(M_FAIL);
        } else if (n & HX_PAD_X) {
            mark(M_NONE);
        } else if ((n & HX_PAD_SELECT) && (hx_pad_held[0] & (HX_PAD_L | HX_PAD_R)) == (HX_PAD_L | HX_PAD_R)) {
            for (i = 0; i < N_TESTS; i++) S_MARKS[i] = M_NONE;
            draw_all();
        }
    }
    return 0;
}
