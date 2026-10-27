/* ============================================================
 *  hx422_a1 -- A1: the actor engine's depth sort, by hand.
 *
 *  Eight 16x16 actors, one palette each. The engine sorts them every
 *  frame: the lower on the screen an actor stands, the further in front
 *  it's drawn. The white line along each box's bottom is its feet, the y
 *  it sorts by.
 *
 *    D-PAD     move the selected actor (thick white border)
 *    A held    move faster
 *    L / R     select the previous / next actor
 *    B held    lift the selected actor (z = 12): drawn higher, still
 *              sorted by its feet, so it stays behind actors in front
 *    Y         the others walk about on their own, or stop
 *
 *  What to check: an actor whose feet are lower is always in front;
 *  two with their feet on the same line keep slot order (lower slot in
 *  front) and never swap; lifting one never changes the order. DRAWN is
 *  the results' sprite count (8); LAG counts frames the game missed.
 *
 *  The API in use (hx422.h): the game writes hx_act[] directly, every
 *  access a long store; HX_AE_CMD = HX_AE_GO ends the frame's logic; the
 *  vblank handler latches and uploads the engine's OAM (hx_ae_oam).
 *
 *  Needs core rev 0.34+ and a1frames.bin on the card (one box-only frame
 *  descriptor, made by build-rom.ps1).
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "hx_audio.h"
#include "hx_internal.h"
#include "build_id.h"

#define REG_OBSEL   (*(volatile u8 *)0x002101)
#define REG_VMAIN   (*(volatile u8 *)0x002115)
#define REG_VMADD   (*(volatile u16 *)0x002116)
#define REG_VMDATA  (*(volatile u16 *)0x002118)
#define REG_CGADD   (*(volatile u8 *)0x002121)
#define REG_CGDATA  (*(volatile u8 *)0x002122)
#define REG_TM      (*(volatile u8 *)0x00212C)

#define K_B      0x8000
#define K_Y      0x4000
#define K_UP     0x0800
#define K_DOWN   0x0400
#define K_LEFT   0x0200
#define K_RIGHT  0x0100
#define K_A      0x0080
#define K_L      0x0020
#define K_R      0x0010

#define OBSEL_VAL  0x02         /* 8x8 / 16x16, sprite CHR at VRAM word $4000 */
#define N_ACT      8
#define T_BOX      0            /* 16x16 tiles 0,1,16,17 */
#define T_SEL      2            /* 2,3,18,19: the selected look */

#define X_MIN 8                 /* where feet may go: clear of the text */
#define X_MAX 248
#define Y_MIN 80
#define Y_MAX 192

static const u16 fill[N_ACT] = {
    0x001F, 0x03E0, 0x7C00, 0x03FF, 0x7C1F, 0x7FE0, 0x021F, 0x5294
};

s16 ax[N_ACT], ay[N_ACT], vx[N_ACT], vy[N_ACT];
u16 i, sel, walk, held, nw, lifted, drawn;
u32 frame_at;

/* ---- sprite graphics, made at boot ---- */

/* colour of pixel (x, y) of the 16x16 box: 1 fill, 2 border, 3 white */
static u16 pix(u16 selected, u16 x, u16 y) {
    if (y == 15) return 3;                              /* the feet */
    if (selected) {
        if (x < 2 || x > 13 || y < 2) return 3;
    } else {
        if (x == 0 || x == 15 || y == 0) return 2;
    }
    return 1;
}

static void put_tiles(u16 selected, u16 base) {
    u16 q, r, c, col, p0, p1, tile, ox, oy;
    for (q = 0; q < 4; q++) {
        tile = base + (q & 1) + (q >> 1) * 16;
        ox = (q & 1) * 8;
        oy = (q >> 1) * 8;
        REG_VMADD = 0x4000 + tile * 16;
        for (r = 0; r < 8; r++) {
            p0 = 0;
            p1 = 0;
            for (c = 0; c < 8; c++) {
                col = pix(selected, ox + c, oy + r);
                if (col & 1) p0 |= 0x80 >> c;
                if (col & 2) p1 |= 0x80 >> c;
            }
            REG_VMDATA = p0 | (p1 << 8);                /* planes 0 and 1 */
        }
        for (r = 0; r < 8; r++) REG_VMDATA = 0;         /* planes 2 and 3 */
    }
}

static void cg(u16 c) {
    REG_CGDATA = (u8)c;
    REG_CGDATA = (u8)(c >> 8);
}

static void sprites_setup(void) {
    u16 p;
    REG_VMAIN = 0x80;
    put_tiles(0, T_BOX);
    put_tiles(1, T_SEL);
    for (p = 0; p < N_ACT; p++) {
        REG_CGADD = 128 + p * 16;
        cg(0);
        cg(fill[p]);
        cg(0x0842);                                     /* border: dark grey */
        cg(0x7FFF);                                     /* white */
    }
    REG_OBSEL = OBSEL_VAL;
}

/* ---- the actors ---- */

static void actors_setup(void) {
    for (i = 0; i < N_ACT; i++) {
        ax[i] = 40 + i * 24;
        ay[i] = 120 + (i & 1) * 12;
        vx[i] = (i & 1) ? 1 : -1;
        vy[i] = (i & 2) ? 1 : -1;
        hx_act[i].frame = (u16)frame_at;
        hx_act[i].frame_hi = (u8)(frame_at >> 16);
        hx_act[i].flags = HX_AE_F_ACTIVE | 1;           /* draw group 1: depth sorted */
        hx_act[i].layer = 0;
        hx_act[i].mask = 0;                             /* no collision in this test */
        hx_act[i].attr = 0x30 | (i << 1);               /* priority 3, palette i */
        hx_act[i].size = 1;                             /* large: 16x16 */
    }
}

static void move_selected(void) {
    u16 step;
    step = (held & K_A) ? 3 : 1;
    if (held & K_LEFT)  ax[sel] -= step;
    if (held & K_RIGHT) ax[sel] += step;
    if (held & K_UP)    ay[sel] -= step;
    if (held & K_DOWN)  ay[sel] += step;
    if (ax[sel] < X_MIN) ax[sel] = X_MIN;
    if (ax[sel] > X_MAX) ax[sel] = X_MAX;
    if (ay[sel] < Y_MIN) ay[sel] = Y_MIN;
    if (ay[sel] > Y_MAX) ay[sel] = Y_MAX;
}

static void move_others(void) {
    for (i = 0; i < N_ACT; i++) {
        if (i == sel) continue;
        ax[i] += vx[i];
        ay[i] += vy[i];
        if (ax[i] <= X_MIN || ax[i] >= X_MAX) vx[i] = -vx[i];
        if (ay[i] <= Y_MIN || ay[i] >= Y_MAX) vy[i] = -vy[i];
    }
}

/* everything that changes per frame, into the table */
static void table_write(void) {
    for (i = 0; i < N_ACT; i++) {
        hx_act[i].x = ax[i];
        hx_act[i].y = ay[i];
        hx_act[i].z = 0;
        hx_act[i].tile = T_BOX;
    }
    hx_act[sel].tile = T_SEL;
    if (lifted) hx_act[sel].z = 12;
}

/* the path the ARM resolved, in capitals (the font has no lower case,
   and / . _ show as spaces), 30 characters to a line */
char pbuf[31];
static void show_path(u16 row) {
    u16 p, q;
    char c;
    for (p = 0; p < 63 && HX_REL_PATH[p]; p += 30) {
        for (q = 0; q < 30 && p + q < 63; q++) {
            c = HX_REL_PATH[p + q];
            if (!c) break;
            if (c >= 'a' && c <= 'z') c -= 32;
            pbuf[q] = c;
        }
        pbuf[q] = 0;
        hx_text_print(1, row++, pbuf);
    }
}

static void halt(void) {
    for (;;) hx_wait_vblank();
}

int main(void) {
    u16 st, n;

    hx_text_init();
    if (hx_sig_ok) hx_text_shadow_on();
    hx_text_print(1, 1, "A1 ACTOR SORT");
    hx_text_print(22, 1, HX_BUILD);
    sprites_setup();
    hx_text_screen_on();
    REG_TM = 0x11;                                      /* BG1 and sprites */

    if (!hx_sig_ok || hx_core_rev < 34) {
        hx_text_print(1, 3, "NEEDS CORE REV 0.34+   REV");
        hx_text_hex8(28, 3, hx_core_rev);
        halt();
    }
    st = hx_audio_init();                               /* second-bus timing, the bank */
    if (!st) st = hx_bank_load("a1frames.bin", 0, 8, &frame_at);
    if (st) {
        hx_text_print(1, 3, "A1FRAMES.BIN LOAD FAILED ST");
        hx_text_hex8(29, 3, st);
        hx_text_print(1, 5, "PATH TRIED");          /* what the ARM resolved */
        show_path(6);
        halt();
    }

    hx_ae_init(OBSEL_VAL, 0);
    actors_setup();
    table_write();
    HX_AE_CMD = HX_AE_GO;
    for (n = 0; n < 30 && !(HX_AE_STATUS & HX_AE_OAM_READY); n++) hx_wait_vblank();
    if (!(HX_AE_STATUS & HX_AE_OAM_READY)) {
        hx_text_print(1, 3, "ENGINE NEVER READY  STATUS");
        hx_text_hex8(28, 3, HX_AE_STATUS);
        halt();
    }
    hx_ae_oam(1);

    hx_text_print(1, 3, "SEL    X      Y      Z");
    hx_text_print(1, 4, "DRAWN    FRAME      LAG");
    hx_text_print(1, 5, "STATUS   WALK");
    hx_text_print(1, 24, "DPAD MOVE  A FAST  L/R SELECT");
    hx_text_print(1, 25, "B LIFT  Y WALK");
    hx_text_print(1, 26, "LOWER FEET = IN FRONT");

    for (;;) {
        hx_wait_vblank();
        held = hx_pad_held[0];
        nw = hx_pad_new[0];

        /* last frame's results: the sprite count */
        HX_AE_CMD = HX_AE_LATCH_RES;
        drawn = HX_AE_RES[5];

        if (nw & K_L) sel = (sel + N_ACT - 1) & (N_ACT - 1);
        if (nw & K_R) sel = (sel + 1) & (N_ACT - 1);
        if (nw & K_Y) walk ^= 1;
        lifted = (held & K_B) ? 1 : 0;
        move_selected();
        if (walk) move_others();
        table_write();
        HX_AE_CMD = HX_AE_GO;                           /* the frame's logic is done */

        hx_text_dec2(5, 3, sel);
        hx_text_hex16(10, 3, ax[sel]);
        hx_text_hex16(17, 3, ay[sel]);
        hx_text_dec2(24, 3, lifted ? 12 : 0);
        hx_text_dec2(7, 4, drawn);
        hx_text_hex16(15, 4, HX_AE_FRAME);
        hx_text_hex16(25, 4, hx_lag_frames);
        hx_text_hex8(8, 5, HX_AE_STATUS);
        hx_text_print(15, 5, walk ? "ON " : "OFF");
    }
    return 0;
}
