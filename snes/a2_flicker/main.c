/* ============================================================
 *  hx422_a2 -- A2: the actor engine's flicker, by hand.
 *
 *  Up to 64 numbered 16x16 actors walk inside a narrow band, so many share
 *  scanlines. A line over 32 sprites or 34 slivers (17 of these) can't
 *  show them all: the engine leaves out whole actors, the one left out
 *  least recently first, so the losers take turns. Three HUD boxes (white
 *  with grey insides, screen-fixed, pinned) sit on the band and must
 *  never blink.
 *
 *    UP / DOWN     one actor more / fewer (8 to 64)
 *    RIGHT / LEFT  eight more / fewer
 *    X             band height: 0 (every foot on one line), 8, 24, 48
 *    Y             pairs: actors 2j and 2j+1 walk side by side as one
 *                  32x16 thing in flicker group j+1, left out together
 *    SELECT        pin the HUD boxes, or not (then they flicker too)
 *    B             freeze, or walk again
 *    START         clear the meters
 *    A             the sort mode (core rev 0.47): DEPTH (lower in front,
 *                  fair rotation), SHUFFLE (2D: a random order and random
 *                  leave-outs every frame), DIRECT (slot n = OAM entry n,
 *                  nothing left out: overloaded lines lose sprites to the
 *                  PPU instead, the same ones every frame)
 *    L             lock actor 00: it keeps OAM entry 0, so it is drawn in
 *                  front of every actor it overlaps, whatever the mode
 *
 *  The meters read the OAM the vblank just put up (each actor's tile
 *  says its slot) and count over 60 frames:
 *    MIN SHOWN     the fewest frames any actor was shown, and its slot.
 *                  Frozen, with N candidates for K places, every
 *                  candidate shows about 60K/N: fair rotation
 *    ALWAYS/NEVER  actors shown all 60 frames / none. NEVER stays 0
 *    SPLIT         frames a pair showed one half only. Stays 0
 *    HUD MISS      frames a pinned HUD box was missing. Stays 0
 *    STAT          the results' status (bit 1 PINNED OVERLOAD)
 *    LOCK MISS     frames actor 00 was drawn, locked, at any entry but 0.
 *                  Stays 0
 *  In SHUFFLE, MIN SHOWN wanders (random, not a rotation); in DIRECT,
 *  LEFT is the HUD-free count of actors not drawn: always 0.
 *
 *  Needs core rev 0.47+ and a1frames.bin on the card (A1's box frame).
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "hx_audio.h"
#include "hx_internal.h"
#include "build_id.h"
#include "hx_audio_hw.h"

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
#define K_X      0x0040
#define K_A      0x0080
#define K_L      0x0020

#define OBSEL_VAL  0x02         /* 8x8 / 16x16, CHR at VRAM word $4000, table 1 at $5000 */
#define MAX_ACT    64           /* slots 0-63: actors */
#define HUD0       64           /* slots 64-66: the HUD boxes */
#define N_HUD      3
#define HIDE_Y     223          /* the engine parks unused OAM entries here */
#define WINDOW     60

#define X_MIN  16
#define X_MAX  224              /* a pair's right half ends at 240 */
#define Y0     104              /* the band's top foot line */

static const u16 fill[8] = {
    0x001F, 0x03E0, 0x7C00, 0x03FF, 0x7C1F, 0x7FE0, 0x021F, 0x5294
};
static const u8 band_h[4] = { 0, 8, 24, 48 };

/* digits 0-9 of hxrt's 8x8 font, rows 0-6 (row 7 is blank) */
static const u8 font[70] = {
    0x3C,0x66,0x6E,0x7E,0x76,0x66,0x3C,  0x18,0x38,0x18,0x18,0x18,0x18,0x7E,
    0x3C,0x66,0x06,0x0C,0x18,0x30,0x7E,  0x3C,0x66,0x06,0x1C,0x06,0x66,0x3C,
    0x0C,0x1C,0x3C,0x6C,0x7E,0x0C,0x0C,  0x7E,0x60,0x7C,0x06,0x06,0x66,0x3C,
    0x1C,0x30,0x60,0x7C,0x66,0x66,0x3C,  0x7E,0x06,0x0C,0x18,0x30,0x30,0x30,
    0x3C,0x66,0x66,0x3C,0x66,0x66,0x3C,  0x3C,0x66,0x66,0x3E,0x06,0x0C,0x38
};

s16 ax[MAX_ACT], ay[MAX_ACT], vx[MAX_ACT], vy[MAX_ACT];
u8 shown[MAX_ACT];
u16 seen[MAX_ACT];
u16 i, k, n_act, band, pairs, pinned, frozen, held, nw, fc, wf;
u16 kept, huds, min_shown, min_slot, always, never, split, hudmiss, status;
u16 mode, locked, lockmiss;
static const u8 mode_opt[3] = { HX_AE_OPT_DEPTH, HX_AE_OPT_SHUFFLE, HX_AE_OPT_DIRECT };
u32 frame_at;
u16 seq0, st1, b0, b2, b3;      /* the load's diagnostics */
extern u16 hx_cmd_pend_seq;

/* ---- sprite graphics, made at boot ---- */

/* actor k is tiles t, t+1, t+16, t+17 of table 0 */
static u16 actor_tile(u16 a) {
    return (a & 7) * 2 + (a >> 3) * 32;
}

/* one tile, rows 0-7 as colours: 1 fill, 2 border, 3 white.
   side 0 = left half (border on column 0), 1 = right (column 7).
   digit 0-9 puts that digit in white; 10 = a bottom tile, feet on row 7 */
static void put_tile(u16 vram, u16 side, u16 digit) {
    u16 r, b, f;
    REG_VMADD = vram;
    b = side ? 0x01 : 0x80;
    for (r = 0; r < 8; r++) {
        if (digit < 10) {
            if (r == 0) { REG_VMDATA = 0xFF00; continue; }     /* top border */
            f = font[digit * 7 + r - 1];
        } else {
            if (r == 7) { REG_VMDATA = 0xFFFF; continue; }     /* the feet */
            f = 0;
        }
        REG_VMDATA = (~b & 0xFF) | ((b | f) << 8);
    }
    for (r = 0; r < 8; r++) REG_VMDATA = 0;                    /* planes 2 and 3 */
}

/* the HUD box: white frame, grey inside (table 1, tiles 0, 1, 16, 17) */
static void put_hud_tile(u16 vram, u16 side, u16 bottom) {
    u16 r, w;
    REG_VMADD = vram;
    for (r = 0; r < 8; r++) {
        if ((!bottom && r < 2) || (bottom && r > 5)) w = 0xFFFF;
        else w = side ? 0xFF03 : 0xFFC0;                       /* 2-pixel edge white */
        REG_VMDATA = w;
    }
    for (r = 0; r < 8; r++) REG_VMDATA = 0;
}

static void cg(u16 c) {
    REG_CGDATA = (u8)c;
    REG_CGDATA = (u8)(c >> 8);
}

static void sprites_setup(void) {
    u16 p, t;
    REG_VMAIN = 0x80;
    for (k = 0; k < MAX_ACT; k++) {
        t = 0x4000 + actor_tile(k) * 16;
        put_tile(t, 0, k / 10);
        put_tile(t + 16, 1, k % 10);
        put_tile(t + 256, 0, 10);
        put_tile(t + 272, 1, 10);
    }
    put_hud_tile(0x5000, 0, 0);
    put_hud_tile(0x5010, 1, 0);
    put_hud_tile(0x5100, 0, 1);
    put_hud_tile(0x5110, 1, 1);
    for (p = 0; p < 8; p++) {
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
    for (k = 0; k < MAX_ACT; k++) {
        ax[k] = X_MIN + (k * 53) % (X_MAX - X_MIN);
        ay[k] = Y0;
        vx[k] = (k & 1) ? 1 : -1;
        if (k & 4) vx[k] = vx[k] * 2;
        vy[k] = (k & 2) ? 1 : -1;
        hx_act[k].frame = (u16)frame_at;
        hx_act[k].frame_hi = (u8)(frame_at >> 16);
        hx_act[k].tile = actor_tile(k);
        hx_act[k].attr = 0x30 | ((k & 7) << 1);         /* priority 3, palette k & 7 */
    }
    for (k = HUD0; k < HUD0 + N_HUD; k++) {
        hx_act[k].frame = (u16)frame_at;
        hx_act[k].frame_hi = (u8)(frame_at >> 16);
        hx_act[k].x = 32 + (k - HUD0) * 96;
        hx_act[k].tile = 0;
        hx_act[k].attr = 0x30 | (7 << 1) | 1;           /* palette 7, name table 1 */
        hx_act[k].size = 1;
    }
}

/* a new band height: spread the feet over it */
static void band_spread(void) {
    for (k = 0; k < MAX_ACT; k++) ay[k] = Y0 + (k * 7) % (band_h[band] + 1);
}

static void move(void) {
    u16 h;
    h = band_h[band];
    for (k = 0; k < n_act; k++) {
        if (pairs && (k & 1)) {                         /* the right half of a pair */
            ax[k] = ax[k - 1] + 16;
            ay[k] = ay[k - 1];
            continue;
        }
        ax[k] += vx[k];
        if (ax[k] <= X_MIN) { ax[k] = X_MIN; vx[k] = -vx[k]; }
        if (ax[k] >= X_MAX) { ax[k] = X_MAX; vx[k] = -vx[k]; }
        if (h) {
            ay[k] += vy[k];
            if (ay[k] <= Y0) { ay[k] = Y0; vy[k] = 1; }
            if (ay[k] >= Y0 + h) { ay[k] = Y0 + h; vy[k] = -1; }
        } else {
            ay[k] = Y0;
        }
    }
}

/* everything that changes per frame, into the table */
static void table_write(void) {
    for (k = 0; k < MAX_ACT; k++) {
        if (k >= n_act) { hx_act[k].flags = 0; continue; }
        hx_act[k].x = ax[k];
        hx_act[k].y = ay[k];
        hx_act[k].flags = HX_AE_F_ACTIVE | 1;           /* draw group 1 */
        if (k == 0 && locked) hx_act[k].flags |= HX_AE_F_LOCKED;
        hx_act[k].size = pairs ? 1 | (((k >> 1) + 1) << 1) : 1;
    }
    for (k = HUD0; k < HUD0 + N_HUD; k++) {
        hx_act[k].y = Y0 + band_h[band] / 2;
        hx_act[k].flags = HX_AE_F_ACTIVE | HX_AE_F_FIXED | 3 | (pinned ? HX_AE_F_PINNED : 0);
    }
}

/* ---- the meters: what the vblank just put up ---- */

static void meters_clear(void) {
    for (k = 0; k < MAX_ACT; k++) shown[k] = 0;
    wf = 0;
    split = 0;
    hudmiss = 0;
    lockmiss = 0;
}

static void oam_read(void) {
    u16 t;
    kept = 0;
    huds = 0;
    for (i = 0; i < 128; i++) {                          /* locked and direct leave gaps */
        if (HX_AE_OAM[i * 4 + 1] == HIDE_Y) continue;
        kept++;
        if (HX_AE_OAM[i * 4 + 3] & 1) { huds++; continue; }
        t = HX_AE_OAM[i * 4 + 2];
        k = ((t >> 5) << 3) | ((t >> 1) & 7);
        seen[k] = fc;
        shown[k]++;
        if (k == 0 && locked && i != 0) lockmiss++;
    }
    if (pinned && huds < N_HUD) hudmiss++;
    if (pairs) {
        for (k = 0; k + 1 < n_act; k += 2)
            if ((seen[k] == fc) != (seen[k + 1] == fc)) { split++; break; }
    }
    if (++wf < WINDOW) return;

    /* a window done: the fewest shown, and the extremes */
    min_shown = WINDOW;
    min_slot = 0;
    always = 0;
    never = 0;
    for (k = 0; k < n_act; k++) {
        if (shown[k] < min_shown) { min_shown = shown[k]; min_slot = k; }
        if (shown[k] >= WINDOW) always++;
        if (shown[k] == 0) never++;
        shown[k] = 0;
    }
    wf = 0;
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
    hx_text_print(1, 1, "A2 FLICKER");
    /* core rev 0.52: shuffle and direct are a build option (-SortModes) */
    if (hx_sig_ok && hx_core_rev >= 52 && !(HX_AE_STATUS & HX_AE_HAS_MODES))
        hx_text_print(1, 2, "DEPTH ONLY: NO -SORTMODES IN THIS CORE");
    hx_text_print(22, 1, HX_BUILD);

    if (!hx_sig_ok || hx_core_rev < 47) {
        hx_text_screen_on();
        hx_text_print(1, 3, "NEEDS CORE REV 0.47+   REV");
        hx_text_hex8(28, 3, hx_core_rev);
        halt();
    }
    /* the load first, before the long tile build; once more if it fails,
       keeping the first status and the block as it stood */
    seq0 = HX_BLK(0);
    st = hx_audio_init();                               /* second-bus timing, the bank */
    if (!st) st = hx_bank_load("a1frames.bin", 0, 8, &frame_at);
    st1 = st;
    if (st) {
        b0 = HX_BLK(0);
        b2 = HX_BLK(2);
        b3 = HX_BLK(3);
        hx_bank_reset();
        st = hx_bank_load("a1frames.bin", 0, 8, &frame_at);
    }

    sprites_setup();
    hx_text_screen_on();
    REG_TM = 0x11;                                      /* BG1 and sprites */

    if (st1) {
        hx_text_print(1, 10, "FIRST LOAD ST    SEQ ACK STA");
        hx_text_hex8(15, 10, st1);
        hx_text_print(1, 11, "START    PEND");
        hx_text_hex8(7, 11, seq0);
        hx_text_hex8(15, 11, hx_cmd_pend_seq);
        hx_text_hex8(19, 11, b0);
        hx_text_hex8(23, 11, b2);
        hx_text_hex8(27, 11, b3);
    }
    if (st) {
        hx_text_print(1, 3, "A1FRAMES.BIN LOAD FAILED ST");
        hx_text_hex8(29, 3, st);
        hx_text_print(1, 5, "PATH TRIED");          /* what the ARM resolved */
        show_path(6);
        halt();
    }

    n_act = 24;
    band = 1;
    pinned = 1;
    hx_ae_init(OBSEL_VAL, 0);
    actors_setup();
    band_spread();
    table_write();
    HX_AE_CMD = HX_AE_GO;
    for (n = 0; n < 30 && !(HX_AE_STATUS & HX_AE_OAM_READY); n++) hx_wait_vblank();
    if (!(HX_AE_STATUS & HX_AE_OAM_READY)) {
        hx_text_print(1, 3, "ENGINE NEVER READY  STATUS");
        hx_text_hex8(28, 3, HX_AE_STATUS);
        halt();
    }
    hx_ae_oam(1);
    meters_clear();
    min_shown = WINDOW;

    hx_text_print(1, 3, "ACTORS    BAND    PAIRS");
    hx_text_print(1, 4, "DRAWN    LEFT    PIN");
    hx_text_print(1, 5, "MIN SHOWN    SLOT    OF 60");
    hx_text_print(1, 6, "ALWAYS    NEVER    STAT");
    hx_text_print(1, 7, "SPLIT      HUD MISS");
    hx_text_print(1, 8, "LAG");
    hx_text_print(1, 9, "MODE         LOCK     MISS");
    hx_text_print(1, 22, "UP DN ACTORS 1  LT RT 8");
    hx_text_print(1, 23, "X BAND  Y PAIRS  SELECT PIN");
    hx_text_print(1, 24, "B FREEZE  START CLEAR METERS");
    hx_text_print(1, 25, "PINNED NEVER BLINK");
    hx_text_print(1, 26, "PAIRS BLINK TOGETHER");
    hx_text_print(1, 21, "A MODE  L LOCK ACTOR 00");

    for (;;) {
        hx_wait_vblank();
        fc++;
        oam_read();
        HX_AE_CMD = HX_AE_LATCH_RES;
        status = HX_AE_RES[4];

        held = hx_pad_held[0];
        nw = hx_pad_new[0];
        if ((nw & K_UP) && n_act < MAX_ACT) n_act++;
        if ((nw & K_DOWN) && n_act > 8) n_act--;
        if (nw & K_RIGHT) n_act = n_act + 8 > MAX_ACT ? MAX_ACT : n_act + 8;
        if (nw & K_LEFT) n_act = n_act < 16 ? 8 : n_act - 8;
        if (nw & K_X) { band = (band + 1) & 3; band_spread(); }
        if (nw & K_Y) pairs ^= 1;
        if (nw & K_SELECT) pinned ^= 1;
        if (nw & K_B) frozen ^= 1;
        if (nw & K_A) {
            mode = (mode == 2) ? 0 : mode + 1;
            HX_AE_OPTS = (HX_AE_OPTS & ~HX_AE_OPT_MODE) | mode_opt[mode];
        }
        if (nw & K_L) locked ^= 1;
        if (nw & (K_UP | K_DOWN | K_LEFT | K_RIGHT | K_X | K_Y | K_SELECT | K_START | K_A | K_L))
            meters_clear();
        if (!frozen) move();
        table_write();
        HX_AE_CMD = HX_AE_GO;                           /* the frame's logic is done */

        hx_text_dec2(8, 3, n_act);
        hx_text_dec2(16, 3, band_h[band]);
        hx_text_print(25, 3, pairs ? "ON " : "OFF");
        hx_text_dec2(7, 4, kept);
        hx_text_dec2(15, 4, n_act + N_HUD - kept);
        hx_text_print(22, 4, pinned ? "ON " : "OFF");
        hx_text_dec2(11, 5, min_shown);
        hx_text_dec2(19, 5, min_slot);
        hx_text_dec2(8, 6, always);
        hx_text_dec2(17, 6, never);
        hx_text_hex8(25, 6, status);
        hx_text_hex16(7, 7, split);
        hx_text_hex16(21, 7, hudmiss);
        hx_text_hex16(5, 8, hx_lag_frames);
        hx_text_print(11, 8, frozen ? "FROZEN" : "MOVING");
        hx_text_print(6, 9, mode == 0 ? "DEPTH  " : mode == 1 ? "SHUFFLE" : "DIRECT ");
        hx_text_print(19, 9, locked ? "ON " : "OFF");
        hx_text_hex16(28, 9, lockmiss);
    }
    return 0;
}
