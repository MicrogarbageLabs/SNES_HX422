/* ============================================================
 *  hx422_a3 -- A3: the actor engine's collider, by hand.
 *
 *  A player shape (green, draw group 2: always above the rest) among
 *  seven others. Every sprite is drawn from
 *  the same mask bits the engine collides with (a3frames.bin, loaded onto
 *  the second bus for the engine and into PSRAM for the drawing), so what
 *  you see is exactly what collides. An actor that touched something this
 *  frame turns red; a white cross marks each of the first four contacts:
 *  the topmost overlapping row, its leftmost pixel.
 *
 *    D-PAD     move the player one pixel (A held: four)
 *    L / R     the player's shape: orb, dot, ring, bar, box, plus
 *    SELECT    2x2 cells (HX_AE_OPT_COARSE): contacts snap to even pixels
 *    X         hide the player: not drawn, still collides
 *    B held    player mask 0: collides with nothing
 *    START     switch the actors to the other copy of the masks
 *    Y         collision off / on (hx_collide; core rev 0.39)
 *
 *  The masks live in the data region twice (docs/sram-collision-sfx.md,
 *  step 2): set A loaded straight from the card (hx_data_load), set B
 *  copied from the PSRAM copy by the mover (hx_data_copy), 256 bytes a
 *  frame so it takes several frames. The two are summed on the FPGA and
 *  must match. The frame is hx_frame_begin / logic / hx_frame_end.
 *
 *  The top row: ring (a hole: inside it is no contact), diagonal bar
 *  (its box overlaps a lot more than the bar), box-only square. The
 *  bottom row: plus, with a dot on its arm that never reports (both are
 *  enemies, and enemies don't collide with enemies); a dot; a grey ring
 *  with mask 0, which nothing ever hits.
 *
 *  Needs core rev 0.39+ and a3frames.bin on the card (build-rom.ps1).
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "hx_audio.h"
#include "hx_internal.h"
#include "build_id.h"
#include "b2sum.h"

#define REG_OBSEL   (*(volatile u8 *)0x002101)
#define REG_VMAIN   (*(volatile u8 *)0x002115)
#define REG_VMADD   (*(volatile u16 *)0x002116)
#define REG_VMDATA  (*(volatile u16 *)0x002118)
#define REG_CGADD   (*(volatile u8 *)0x002121)
#define REG_CGDATA  (*(volatile u8 *)0x002122)
#define REG_TM      (*(volatile u8 *)0x00212C)

#define K_B      0x8000
#define K_Y      0x4000
#define K_SELECT 0x2000
#define K_START  0x1000
#define K_UP     0x0800
#define K_DOWN   0x0400
#define K_LEFT   0x0200
#define K_RIGHT  0x0100
#define K_A      0x0080
#define K_X      0x0040
#define K_L      0x0020
#define K_R      0x0010

#define OBSEL_VAL  0x62         /* 16x16 / 32x32, CHR at VRAM word $4000 */
#define A3_LEN     700          /* a3frames.bin: 28 B of offsets, 14 frames */
#define A3_PSRAM   0x100000UL   /* its PSRAM copy, $D0:0000 */
#define A3F       ((volatile u8 *)0xD00000)
#define N_SHAPES   7
#define S_CURSOR   6
#define N_ACT      8            /* slot 0 the player, 1-7 the others */
#define CUR0       8            /* slots 8-11: contact crosses */
#define N_CUR      4

#define P_ENEMY  0
#define P_HIT    1
#define P_PLAYER 2
#define P_GHOST  3
#define P_CURSOR 4

static const u8 sh_size[N_SHAPES] = { 16, 16, 32, 32, 32, 32, 16 };
static const u8 sh_tile[N_SHAPES] = { 128, 130, 0, 4, 8, 12, 132 };

/* the actors: player, ring, bar, box / plus, dot, ghost ring, dot on the plus */
static const u8  a_shape[N_ACT] = { 0, 2, 3, 4, 5, 1, 2, 1 };
static const s16 a_x[N_ACT]     = { 24, 72, 136, 200, 72, 136, 200, 84 };
static const s16 a_y[N_ACT]     = { 120, 120, 120, 120, 176, 176, 176, 168 };
static const u8  a_layer[N_ACT] = { 0, 1, 1, 1, 1, 1, 1, 1 };
static const u8  a_mask[N_ACT]  = { 0x02, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00, 0x01 };
static const u8  a_pal[N_ACT]   = { P_PLAYER, P_ENEMY, P_ENEMY, P_ENEMY, P_ENEMY, P_ENEMY, P_GHOST, P_ENEMY };

u16 poff[N_SHAPES], coff[N_SHAPES];     /* frame offsets in the file */
u16 i, k, held, nw, coarse, hidden, ps, ncont, stat, rframe;
s16 px, py;
u8 touched[N_ACT];
u16 ca[N_CUR], cb[N_CUR];
s16 cx[N_CUR], cy[N_CUR];
u32 frame_at, fa;
u32 set_a, set_b;                       /* the two copies in the data region */
u16 use_b, b_done, b_frames, collide, sums_ok, fb;
u16 sa1, sa2, sb1, sb2;
u16 g_off, g_size, g_st, g_box;         /* the frame being drawn */

/* ---- sprite graphics, from the masks in PSRAM ---- */

/* mask row y, byte b of the frame being drawn; 0 outside it */
static u16 rb(s16 y, s16 b) {
    if (y < 0 || y >= (s16)g_size || b < 0 || b >= (s16)(g_size >> 3)) return 0;
    if (g_box) return 0xFF;
    return A3F[g_off + 8 + y * g_st + b];
}

/* the cursor: a cross with an open middle and a centre dot, centre (7, 7) */
static u16 cursor_byte(u16 y, u16 b) {
    u16 c, x, v;
    v = 0;
    for (c = 0; c < 8; c++) {
        x = b * 8 + c;
        if ((x == 7 && (y <= 4 || y >= 10 || y == 7)) || (y == 7 && (x <= 4 || x >= 10)))
            v |= 0x80 >> c;
    }
    return v;
}

/* one shape's tiles: mask pixels on the edge white (3), inside fill (1) */
static void put_shape(u16 s) {
    u16 n, tr, tc, r, b, in, edge;
    s16 y;
    g_off = poff[s];
    g_size = sh_size[s];
    g_st = A3F[g_off + 2] & 15;
    g_box = (g_st == 0);
    n = g_size >> 3;
    for (tr = 0; tr < n; tr++) {
        for (tc = 0; tc < n; tc++) {
            REG_VMADD = 0x4000 + (sh_tile[s] + tr * 16 + tc) * 16;
            for (r = 0; r < 8; r++) {
                y = tr * 8 + r;
                if (s == S_CURSOR) {
                    b = cursor_byte(y, tc);
                    REG_VMDATA = b | (b << 8);
                    continue;
                }
                b = rb(y, tc);
                in = b & rb(y - 1, tc) & rb(y + 1, tc)
                       & ((b >> 1) | ((rb(y, tc - 1) & 1) << 7))
                       & (((b << 1) & 0xFF) | (rb(y, tc + 1) >> 7));
                edge = b & ~in;
                REG_VMDATA = b | (edge << 8);
            }
            for (r = 0; r < 8; r++) REG_VMDATA = 0;     /* planes 2 and 3 */
        }
    }
}

static void cg(u16 c) {
    REG_CGDATA = (u8)c;
    REG_CGDATA = (u8)(c >> 8);
}

static void pal(u16 p, u16 fill, u16 edge) {
    REG_CGADD = 128 + p * 16;
    cg(0);
    cg(fill);
    cg(0);
    cg(edge);
}

static void sprites_setup(void) {
    u16 s;
    REG_VMAIN = 0x80;
    for (s = 0; s < N_SHAPES; s++) put_shape(s);
    pal(P_ENEMY, 0x5180, 0x7FFF);
    pal(P_HIT, 0x001F, 0x03FF);
    pal(P_PLAYER, 0x0300, 0x7FFF);
    pal(P_GHOST, 0x2108, 0x4210);
    pal(P_CURSOR, 0x7FFF, 0x7FFF);
    REG_OBSEL = OBSEL_VAL;
}

/* ---- the actors ---- */

/* actor k shows shape s: frame, tile, size */
static void set_shape(u16 a, u16 s) {
    fa = frame_at + (coarse ? coff[s] : poff[s]);
    hx_actor_mask(a, fa);
    hx_act[a].tile = sh_tile[s];
    hx_act[a].size = (sh_size[s] == 32) ? 1 : 0;
}

static void shapes_write(void) {
    set_shape(0, ps);
    for (k = 1; k < N_ACT; k++) set_shape(k, a_shape[k]);
    for (k = CUR0; k < CUR0 + N_CUR; k++) set_shape(k, S_CURSOR);
}

static void actors_setup(void) {
    for (k = 0; k < N_ACT; k++) {
        hx_act[k].x = a_x[k];
        hx_act[k].y = a_y[k];
        hx_act[k].flags = HX_AE_F_ACTIVE | 1;
        hx_act[k].layer = a_layer[k];
        hx_act[k].mask = a_mask[k];
    }
    for (k = CUR0; k < CUR0 + N_CUR; k++) {
        hx_act[k].layer = 0;
        hx_act[k].mask = 0;                             /* never tested */
        hx_act[k].attr = 0x30 | (P_CURSOR << 1);
    }
    px = a_x[0];
    py = a_y[0];
    shapes_write();
}

/* last frame's results, latched by hx_frame_begin */
static void results_read(void) {
    rframe = HX_AE_RES[0] | (HX_AE_RES[1] << 8);
    ncont = HX_AE_RES[2] | (HX_AE_RES[3] << 8);
    stat = HX_AE_RES[4];
    for (k = 0; k < N_ACT; k++) touched[k] = HX_AE_RES[8 + k];
    for (k = 0; k < N_CUR && k < ncont; k++) {
        i = 136 + k * 6;
        ca[k] = HX_AE_RES[i];
        cb[k] = HX_AE_RES[i + 1];
        cx[k] = HX_AE_RES[i + 2] | (HX_AE_RES[i + 3] << 8);
        cy[k] = HX_AE_RES[i + 4] | (HX_AE_RES[i + 5] << 8);
    }
}

static void table_write(void) {
    hx_act[0].x = px;
    hx_act[0].y = py;
    hx_act[0].flags = HX_AE_F_ACTIVE | 2 | (hidden ? HX_AE_F_HIDDEN : 0);   /* group 2: above the shapes */
    hx_act[0].mask = (held & K_B) ? 0 : a_mask[0];
    for (k = 0; k < N_ACT; k++)
        hx_act[k].attr = 0x30 | ((touched[k] ? P_HIT : a_pal[k]) << 1);
    for (k = 0; k < N_CUR; k++) {
        if (k >= ncont) { hx_act[CUR0 + k].flags = 0; continue; }
        hx_act[CUR0 + k].x = cx[k];
        hx_act[CUR0 + k].y = cy[k];
        hx_act[CUR0 + k].flags = HX_AE_F_ACTIVE | 3;   /* in front of everything */
    }
    /* the coarse bit only: hx_collide owns the no-collision bit */
    HX_AE_OPTS = (HX_AE_OPTS & ~HX_AE_OPT_COARSE) | (coarse ? HX_AE_OPT_COARSE : 0);
}

/* both copies summed on the FPGA: they must hold the same bytes */
static void sums_check(void) {
    b2_sum(set_a, A3_LEN);
    sa1 = b2_s1; sa2 = b2_s2;
    b2_sum(set_b, A3_LEN);
    sb1 = b2_s1; sb2 = b2_s2;
    sums_ok = (sa1 == sb1 && sa2 == sb2);
}

static void data_line(void) {
    hx_text_print(1, 12, use_b ? "SET B" : "SET A");
    hx_text_print(7, 12, "COPY");
    if (b_done) { hx_text_dec2(12, 12, b_frames > 99 ? 99 : b_frames); hx_text_print(15, 12, "FR"); }
    else hx_text_print(12, 12, "...  ");
    hx_text_print(18, 12, "COLLIDE");
    hx_text_print(26, 12, collide ? "ON " : "OFF");
    if (b_done && !b2_present()) {           /* a core without -BringUp: no checksum */
        hx_text_print(1, 13, "SUMS N/A: NO CHECKSUM IN CORE");
    } else if (b_done) {
        hx_text_print(1, 13, sums_ok ? "SUMS OK  " : "SUMS BAD ");
        hx_text_hex16(10, 13, sa1); hx_text_hex16(15, 13, sa2);
        hx_text_hex16(20, 13, sb1); hx_text_hex16(25, 13, sb2);
    }
}

static void shape_name(void) {
    switch (ps) {
    case 0: hx_text_print(7, 5, "ORB "); break;
    case 1: hx_text_print(7, 5, "DOT "); break;
    case 2: hx_text_print(7, 5, "RING"); break;
    case 3: hx_text_print(7, 5, "BAR "); break;
    case 4: hx_text_print(7, 5, "BOX "); break;
    default: hx_text_print(7, 5, "PLUS"); break;
    }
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
    hx_text_print(1, 1, "A3 COLLIDE");
    hx_text_print(22, 1, HX_BUILD);
    /* core rev 0.52: the collider is a build option (build-fpga -Collide) */
    if (hx_sig_ok && hx_core_rev >= 52 && !(HX_AE_STATUS & HX_AE_HAS_COLLIDE))
        hx_text_print(1, 2, "NEEDS A CORE BUILT WITH -COLLIDE");

    if (!hx_sig_ok || hx_core_rev < 39) {
        hx_text_screen_on();
        hx_text_print(1, 3, "NEEDS CORE REV 0.39+   REV");
        hx_text_hex8(28, 3, hx_core_rev);
        halt();
    }
    /* the loads first, right after boot (a load late in boot has failed,
       bringup.md); then the sprites from the PSRAM copy */
    st = hx_audio_init();                               /* second-bus timing, the bank */
    set_a = hx_data_alloc(A3_LEN);                      /* the game places both copies */
    set_b = hx_data_alloc(A3_LEN);
    if (!st) st = hx_data_load("a3frames.bin", 0, A3_LEN, set_a);
    if (!st) st = hx_asset_load("a3frames.bin", A3_PSRAM, A3_LEN);
    frame_at = set_a;
    if (st) {
        hx_text_screen_on();
        hx_text_print(1, 3, "A3FRAMES.BIN LOAD FAILED ST");
        hx_text_hex8(29, 3, st);
        hx_text_print(1, 5, "PATH TRIED");
        show_path(6);
        halt();
    }
    for (k = 0; k < N_SHAPES; k++) {
        poff[k] = A3F[k * 4] | (A3F[k * 4 + 1] << 8);
        coff[k] = A3F[k * 4 + 2] | (A3F[k * 4 + 3] << 8);
    }
    /* the PSRAM copy must be the file: shape 0's pixel frame starts right
       after the 28-byte header, and is a 16x16 with stride 2 */
    if (poff[0] != 28 || A3F[28] != 16 || A3F[29] != 16 || A3F[30] != 2) {
        hx_text_screen_on();
        hx_text_print(1, 3, "PSRAM COPY OF A3FRAMES BAD");
        for (k = 0; k < 8; k++) hx_text_hex8(1 + k * 3, 5, A3F[k]);
        for (k = 0; k < 8; k++) hx_text_hex8(1 + k * 3, 6, A3F[28 + k]);
        hx_text_print(1, 8, "WANT 1C 00 44 00 54 00 7C 00");
        hx_text_print(1, 9, "     10 10 02 F8 F0 F8 F0 00");
        halt();
    }
    sprites_setup();
    hx_text_screen_on();
    REG_TM = 0x11;                                      /* BG1 and sprites */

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

    hx_text_print(1, 3, "CONTACTS     STAT    RES");
    hx_text_print(1, 4, "PLAYER X      Y      TOUCH");
    hx_text_print(1, 5, "SHAPE      COARSE    HID");
    hx_text_print(1, 6, "CONTACT  A  B   X    Y");
    hx_text_print(1, 23, "DPAD MOVE  A FAST  LR SHAPE");
    hx_text_print(1, 24, "SELECT COARSE  X HIDE  B NO MASK");
    hx_text_print(1, 25, "START MASK SET  Y COLLIDE");
    hx_text_print(1, 26, "RED HIT  CROSS CONTACT");

    /* set B: the PSRAM copy into the data region by the mover, a few
       frames' worth at 256 bytes a frame */
    collide = 1;
    hx_frame_budget(256);
    hx_data_copy(A3_PSRAM, set_b, A3_LEN);

    for (;;) {
        hx_wait_vblank();
        fb = hx_frame_begin();
        if (fb & HX_FB_RESULTS) results_read();
        if (!b_done) {
            b_frames++;
            if (!hx_data_pending()) {
                b_done = 1;
                hx_frame_budget(0);
                sums_check();
            }
        }

        held = hx_pad_held[0];
        nw = hx_pad_new[0];
        n = (held & K_A) ? 4 : 1;
        if (held & K_LEFT)  px -= n;
        if (held & K_RIGHT) px += n;
        if (held & K_UP)    py -= n;
        if (held & K_DOWN)  py += n;
        if (px < 8) px = 8;
        if (px > 248) px = 248;
        if (py < 40) py = 40;
        if (py > 220) py = 220;
        if (nw & K_L) { ps = ps ? ps - 1 : 5; shapes_write(); }
        if (nw & K_R) { ps = ps < 5 ? ps + 1 : 0; shapes_write(); }
        if (nw & K_SELECT) { coarse ^= 1; shapes_write(); }
        if (nw & K_X) hidden ^= 1;
        if ((nw & K_START) && b_done) {
            use_b ^= 1;
            frame_at = use_b ? set_b : set_a;
            shapes_write();
            sums_check();
        }
        if (nw & K_Y) { collide ^= 1; hx_collide(collide); }
        table_write();
        hx_frame_end();                                 /* the frame's logic is done: GO */
        data_line();
        if (fb & HX_FB_STUCK) hx_text_print(1, 14, "MOVER STUCK");

        hx_text_dec2(10, 3, ncont > 99 ? 99 : ncont);
        hx_text_hex8(19, 3, stat);
        hx_text_hex16(26, 3, rframe);
        hx_text_hex16(10, 4, px);
        hx_text_hex16(17, 4, py);
        hx_text_hex8(28, 4, touched[0]);
        shape_name();
        hx_text_print(19, 5, coarse ? "ON " : "OFF");
        hx_text_print(26, 5, hidden ? "ON " : "OFF");
        for (k = 0; k < N_CUR; k++) {
            if (k < ncont) {
                hx_text_hex8(10, 7 + k, ca[k]);
                hx_text_hex8(13, 7 + k, cb[k]);
                hx_text_hex16(16, 7 + k, cx[k]);
                hx_text_hex16(21, 7 + k, cy[k]);
            } else {
                hx_text_print(10, 7 + k, "                ");
            }
        }
    }
    return 0;
}
