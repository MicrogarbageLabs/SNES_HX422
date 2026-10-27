/* ============================================================
 *  fmv_game -- FMV playing UNDER a game (hx_fmv_start), either mode.
 *
 *  A black menu chooses the clip; it then plays while this "game" runs its
 *  own loop at 60 Hz, and the game decides what every button does (these
 *  are its choices, not the player's):
 *
 *  fmv200.hxv (the 200 mode: sprites are free)
 *    D-PAD      move the ship; a ball bounces on its own
 *    X / Y      more / less game work a frame (a busy loop), to see how
 *               much CPU the game has: the dots on the left grow with it
 *    L / R      the soundtrack (hx_fmv_set_audio)
 *    START      stop
 *
 *  fmv192.hxv (192hq: the screen is the clip's alone, no sprites)
 *    L / R      the soundtrack
 *    X          the next subtitle track, then off (hx_fmv_set_sub)
 *    Y          the subtitle box off / on (hx_fmv_set_box)
 *    B          start the clip again: a stop and a new start, as a game
 *               branches to another clip
 *    A          counted, as a quick-time press would be
 *    START      stop
 *
 *  Then it shows what happened:
 *
 *    GAME FRAMES / LAG   frames the game's loop ran, and vblanks it missed
 *                        (its work didn't fit): 0 lag = a steady 60 Hz
 *    SHOWN SKIP STALL    the video, as in ex_fmv
 *    STALE (TM LATE)     IRQs the game held off too long: should be 0
 *    UB LATE / MAX       (200) unblanks inside the picture, the latest line
 *
 *  Needs core rev 0.36 and firmware 20261022131930 or later.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "hx_audio.h"
#include "hx_internal.h"
#include "hx_fmv.h"
#include "hx_fmv2.h"                  /* the 192hq counters (hx_fv2_*) */

#define K_A      0x0080
#define K_B      0x8000
#define K_X      0x0040
#define K_Y      0x4000
#define K_START  0x1000
#define K_UP     0x0800
#define K_DOWN   0x0400
#define K_LEFT   0x0200
#define K_RIGHT  0x0100
#define K_L      0x0020
#define K_R      0x0010

#define REG(a)   (*(volatile u8 *)(a))
#define REGW(a)  (*(volatile u16 *)(a))

#define OBJ_W    0x6000                  /* VRAM: OBJ tiles (OBSEL base 3); hx_fmv_start leaves them */

u16 px, py, bx, by, bdx, bdy, work, aud;
u16 f0, l0, st, sub, presses, restarts;

volatile u16 sink;

/* a 16x16 sprite at OBJ tile n (tiles n, n+1, n+16, n+17), 4bpp, from a
 * shape: 1 = ship (a wedge), 2 = ball (a disc); colour 1 edge, 2 fill */
static u16 pix(u16 shape, u16 x, u16 y) {
    s16 dx, dy, d;
    if (shape == 1) {                    /* a wedge pointing right */
        dy = (s16)y - 8; if (dy < 0) dy = -dy;
        if ((s16)x < 2 || (s16)x > 14 - dy) return 0;
        if ((s16)x == 2 || (s16)x == 14 - dy || dy == 6) return 1;
        return dy < 6 ? 2 : 0;
    }
    dx = (s16)x - 8; dy = (s16)y - 8;    /* a disc */
    d = dx * dx + dy * dy;
    if (d > 49) return 0;
    if (d > 30) return 1;
    return 3;
}

static void put_sprite(u16 n, u16 shape) {
    u16 q, r, x, b0, b1, b2, b3, c, tx, ty;
    for (q = 0; q < 4; q++) {
        tx = (q & 1) * 8; ty = (q >> 1) * 8;
        REGW(0x002116) = OBJ_W + (n + (q & 1) + (q >> 1) * 16) * 16;
        for (r = 0; r < 8; r++) {        /* planes 0/1: one word a row */
            b0 = 0; b1 = 0;
            for (x = 0; x < 8; x++) {
                c = pix(shape, tx + x, ty + r);
                if (c & 1) b0 |= 0x80 >> x;
                if (c & 2) b1 |= 0x80 >> x;
            }
            REG(0x002118) = (u8)b0; REG(0x002119) = (u8)b1;
        }
        for (r = 0; r < 8; r++) {        /* planes 2/3: unused */
            b2 = 0; b3 = 0;
            REG(0x002118) = (u8)b2; REG(0x002119) = (u8)b3;
        }
    }
}

static void color(u16 i, u16 bgr) {
    REG(0x002121) = (u8)i;
    REG(0x002122) = (u8)bgr; REG(0x002122) = (u8)(bgr >> 8);
}

/* sprites: everything off screen, once (oam_init); then each frame only
 * the ship (0), the ball (1) and the work dots (2-21). Rewriting all 128
 * every frame took most of the game's time under a clip, and the upload
 * at line 212 caught the table half rewritten: flicker. */
static void oam_init(void) {
    u16 i;
    for (i = 0; i < 128; i++) { hx_oam[i * 4] = 0; hx_oam[i * 4 + 1] = 240; hx_oam[i * 4 + 2] = 0; hx_oam[i * 4 + 3] = 0; }
    for (i = 0; i < 32; i++) hx_oam[512 + i] = 0;
    hx_oam[2] = 0;  hx_oam[3] = 0x30;    /* the ship: tile 0, palette 0 */
    hx_oam[6] = 2;  hx_oam[7] = 0x32;    /* the ball: tile 2, palette 1 */
    for (i = 0; i < 20; i++) {           /* the dots: tile 4, palette 2, x 12 */
        hx_oam[8 + i * 4] = 12; hx_oam[8 + i * 4 + 2] = 4; hx_oam[8 + i * 4 + 3] = 0x34;
    }
    hx_oam[512] = 0x0A;                  /* sprites 0 and 1 large (16x16) */
}

static void oam(void) {
    u16 i, y;
    hx_oam[0] = (u8)px; hx_oam[1] = (u8)py;
    hx_oam[4] = (u8)bx; hx_oam[5] = (u8)by;
    y = 20;                              /* the work bar: one dot per level */
    for (i = 0; i < 20; i++) { hx_oam[9 + i * 4] = (u8)(i < work ? y : 240); y += 9; }
}

static void black(void) {
    REG(0x002100) = 0x80;
    REG(0x00420C) = 0;
    REG(0x002125) = 0; REG(0x002130) = 0; REG(0x002131) = 0;   /* a clip's window and colour math, off */
    REG(0x00212D) = 0;
    hx_text_init();
    color(0, 0);                         /* black */
    REG(0x00210D) = 0; REG(0x00210D) = 0;         /* a clip's scroll, undone */
    REG(0x00210E) = 0xFF; REG(0x00210E) = 0x03;
}

static void results(u16 mode) {
    u16 frames, lag;
    frames = hx_frames - f0; lag = hx_lag_frames - l0;
    black();
    hx_text_print(3, 3, mode == HX_FMV_192HQ ? "192 HQ UNDER A GAME" : "200 UNDER A GAME");
    if (st) { hx_text_print(3, 4, "COULD NOT START"); hx_text_hex8(20, 4, st); }
    hx_text_print(3, 6, "GAME FRAMES");  hx_text_hex16(17, 6, frames);
    hx_text_print(3, 7, "LAG");          hx_text_hex16(17, 7, lag);
    if (mode == HX_FMV_192HQ) {
        hx_text_print(3, 9, "SHOWN");    hx_text_hex16(17, 9, hx_fv2_shown);
        hx_text_print(3, 10, "OF");      hx_text_hex16(17, 10, hx_fv2_frames);
        hx_text_print(3, 11, "SKIPPED"); hx_text_hex16(17, 11, hx_fv2_skipped);
        hx_text_print(3, 12, "STALLS");  hx_text_hex16(17, 12, hx_fv2_stalls);
        hx_text_print(3, 13, "STALE");   hx_text_hex16(17, 13, hx_fv2_stale);
        hx_text_print(3, 14, "TM LATE"); hx_text_hex16(17, 14, hx_fv2_tmlate);
        hx_text_print(3, 15, "LATE");    hx_text_hex16(17, 15, hx_fv2_late);
        hx_text_print(3, 16, "SIP MISS"); hx_text_hex16(17, 16, hx_fv2_sipmiss);
        hx_text_print(3, 18, "A PRESSES"); hx_text_hex16(17, 18, presses);
        hx_text_print(3, 19, "RESTARTS"); hx_text_hex16(17, 19, restarts);
        hx_text_print(3, 20, "WINDOWS"); hx_text_hex16(17, 20, hx_fv2_wins);
    } else {
        hx_text_print(3, 9, "SHOWN");    hx_text_hex16(17, 9, hx_fmv_shown);
        hx_text_print(3, 10, "OF");      hx_text_hex16(17, 10, hx_fmv_frames);
        hx_text_print(3, 11, "SKIPPED"); hx_text_hex16(17, 11, hx_fmv_skipped);
        hx_text_print(3, 12, "STALLS");  hx_text_hex16(17, 12, hx_fmv_stalls);
        hx_text_print(3, 13, "STALE");   hx_text_hex16(17, 13, hx_fmv_stale);
        hx_text_print(3, 14, "UB LATE"); hx_text_hex16(17, 14, hx_fmv_ublate);
        hx_text_print(3, 15, "UB MAX");  hx_text_hex16(17, 15, hx_fmv_ubmax);
        hx_text_print(3, 18, "WORK");    hx_text_hex8(17, 18, work);
    }
    hx_text_print(3, 16 + (mode == HX_FMV_192HQ ? 1 : 0), "MUSIC UND"); hx_text_hex8(17, 16 + (mode == HX_FMV_192HQ ? 1 : 0), hx_music_underruns());
    hx_text_print(3, 23, "START: MENU");
    hx_text_screen_on();
}
static void setup_sprites(void) {
    REG(0x002100) = 0x80;
    REG(0x002101) = 0x03;                /* OBSEL: 8x8 / 16x16, tiles at word $6000 */
    REG(0x002115) = 0x80;
    put_sprite(0, 1);                    /* the ship */
    put_sprite(2, 2);                    /* the ball */
    REGW(0x002116) = OBJ_W + 4 * 16;     /* tile 4: an 8x8 dot, colour 1 */
    for (sink = 0; sink < 8; sink++) {
        REG(0x002118) = (sink > 1 && sink < 6) ? 0x3C : 0; REG(0x002119) = 0;
    }
    for (sink = 0; sink < 8; sink++) { REG(0x002118) = 0; REG(0x002119) = 0; }
    color(128 + 1, 0x7FFF);              /* OBJ palette 0: white edge, yellow fill */
    color(128 + 2, 0x03FF);
    color(144 + 1, 0x001F);              /* palette 1: red edge, orange fill, white core */
    color(144 + 2, 0x021F);
    color(144 + 3, 0x7FFF);
    color(160 + 1, 0x03E0);              /* palette 2: the work dots, green */
}

/* ---- the menu ---- */

#define NCLIPS 2
static const char *const clip_file[NCLIPS] = { "fmv200.hxv", "fmv192.hxv" };
static const char *const clip_name[NCLIPS] = { "240 X 200   SPRITES", "240 X 192 HQ  BUTTONS" };
#define ROW0   9
u16 c_st[NCLIPS], sel;

static void arrow(void) {
    u16 c;
    REG(0x002100) = 0x80;
    for (c = 0; c < NCLIPS; c++) hx_text_print(5, ROW0 + c * 2, c == sel ? ">" : " ");
    REG(0x002100) = 0x0F;
}

static void menu(void) {
    u16 c;
    black();
    hx_text_print(3, 4, "FMV UNDER A GAME");
    for (c = 0; c < NCLIPS; c++) {
        hx_text_print(7, ROW0 + c * 2, clip_name[c]);
        if (c_st[c]) hx_text_print(7, ROW0 + c * 2 + 1, "MISSING");
    }
    hx_text_print(3, 15, "200: DPAD SHIP  X/Y WORK");
    hx_text_print(3, 16, "     L/R SOUNDTRACK");
    hx_text_print(3, 18, "HQ:  L/R SOUNDTRACK  X SUBS");
    hx_text_print(3, 19, "     B RESTART  A COUNT");
    hx_text_print(3, 21, "START STOPS EITHER");
    hx_text_screen_on();
    arrow();
}

/* ---- the 200 game: sprites over the clip ---- */
static void game200(void) {
    u16 pad, i;
    px = 60; py = 100; bx = 120; by = 60; bdx = 2; bdy = 1;
    setup_sprites();
    oam_init();
    oam();
    f0 = hx_frames; l0 = hx_lag_frames;
    st = hx_fmv_start(clip_file[0], 0, aud);
    while (!st && hx_fmv_running()) {
        hx_wait_vblank();
        oam();                                        /* first: last frame's positions, well before the next upload */
        pad = hx_pad_held[0];
        if ((pad & K_LEFT) && px > 8) px -= 2;
        if ((pad & K_RIGHT) && px < 232) px += 2;
        if ((pad & K_UP) && py > 16) py -= 2;
        if ((pad & K_DOWN) && py < 196) py += 2;
        bx += bdx; by += bdy;                         /* the ball */
        if (bx < 10 || bx > 230) bdx = (u16)(0 - bdx);
        if (by < 16 || by > 196) bdy = (u16)(0 - bdy);
        if ((hx_pad_new[0] & K_X) && work < 20) work++;
        if ((hx_pad_new[0] & K_Y) && work) work--;
        if (hx_pad_new[0] & K_R) { aud++; if (aud >= hx_fmv_naudio) aud = 0; hx_fmv_set_audio(aud); }
        if (hx_pad_new[0] & K_L) { aud = aud ? aud - 1 : hx_fmv_naudio - 1; hx_fmv_set_audio(aud); }
        if (hx_pad_new[0] & K_START) break;
        for (i = 0; i < work * 50; i++) sink++;       /* the game's own work: ~0.5 ms a level */
    }
    hx_fmv_stop();
}

/* ---- the 192hq game: buttons only ---- */
static u16 nobox;                        /* Y: the subtitle box off */

static void game192(void) {
    u16 new;
    new = 0;
    presses = 0; restarts = 0;
    f0 = hx_frames; l0 = hx_lag_frames;
    for (;;) {
        st = hx_fmv_start(clip_file[1], sub, aud);
        if (st) return;
        while (hx_fmv_running()) {
            hx_wait_vblank();
            new = hx_pad_new[0];
            if (new & K_R) { aud++; if (aud >= hx_fmv_naudio) aud = 0; hx_fmv_set_audio(aud); }
            if (new & K_L) { aud = aud ? aud - 1 : hx_fmv_naudio - 1; hx_fmv_set_audio(aud); }
            if (new & K_X) {                          /* 0 .. n-1, then off */
                if (sub == HX_FMV2_SUBS_OFF) sub = 0;
                else if (sub + 1 >= hx_fmv_nsub) sub = HX_FMV2_SUBS_OFF;
                else sub++;
                hx_fmv_set_sub(sub);
            }
            if (new & K_Y) { nobox ^= 1; hx_fmv_set_box(nobox ? 0 : 1); }
            if (new & K_A) presses++;
            if (new & K_B) break;
            if (new & K_START) break;
        }
        hx_fmv_stop();
        if (!(new & K_B)) return;
        restarts++;                                   /* B: the branch, here to the same clip */
    }
}

int main(void) {
    u16 c, mode;

    REG(0x002100) = 0x80;
    hx_text_init();
    color(0, 0);
    hx_text_screen_on();
    if (!hx_sig_ok || hx_core_rev < 36) {
        REG(0x002100) = 0x80; hx_text_print(3, 12, "NEEDS THE HX-422 CORE 0.36"); REG(0x002100) = 0x0F;
        for (;;) ;
    }
    hx_apu_init();
    if (hx_audio_init()) { REG(0x002100) = 0x80; hx_text_print(3, 12, "NEEDS THE LEAN-AUDIO CORE"); REG(0x002100) = 0x0F; for (;;) ; }

    work = 0; aud = 0; sub = 0; presses = 0; restarts = 0;
    for (c = 0; c < NCLIPS; c++) c_st[c] = hx_fmv_info(clip_file[c]);
    sel = 0;
    menu();
    for (;;) {
        hx_wait_vblank();
        if (hx_pad_new[0] & (K_UP | K_DOWN)) { sel ^= 1; arrow(); }
        if ((hx_pad_new[0] & (K_A | K_START)) && !c_st[sel]) {
            aud = 0;
            if (sel) { game192(); mode = HX_FMV_192HQ; }
            else { game200(); mode = HX_FMV_200; }
            results(mode);
            do hx_wait_vblank(); while (hx_pad_held[0] & K_START);
            do hx_wait_vblank(); while (!(hx_pad_new[0] & K_START));
            menu();
        }
    }
    return 0;
}
