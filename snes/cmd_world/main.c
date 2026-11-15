/* ============================================================
 *  r3d_game -- the 3D core live: walk the world, board the airship, fly
 *  (docs/3d-core.md, "The 65816 interface"). For the PC emulator (emu/)
 *  until the core exists: it swaps a 3D core in, writes the spec's tables
 *  as a game would, and shows the picture through the 192hq FMV player
 *  under the game (hx_fmv_start) with r3dlive.hxv, a clip whose records
 *  the core renders as the game plays (tools/r3d_hxv.c -live).
 *
 *  The game's part is all here, as the spec means it: the pad passed to
 *  the core once a frame, FRAME DONE, and the airship's boarding and
 *  landing by flags, the pad's slot and the followed slot. The core
 *  moves, collides, follows and renders.
 *
 *  Pad (walk_controls() and controls() turn it into the core's pad word):
 *    on foot: the d-pad walks the hero that way on the screen (it faces it
 *    at once, one of 8), L R turn the camera round it, A runs (John, 2026-11-09)
 *    flying:  Up Down forward, back; Left Right turn; L R step aside;
 *    A boost; Y B climb, descend
 *    Y + Up/Down on foot: tilt the camera behind the hero (kept)
 *    X           board the airship / land it (it sinks until it can't)
 *    SELECT      (held) time runs fast
 *    START       the ground's light: lit (the default) or flat (an experiment)
 *
 *  The meshes draw in BG1 (the player has no sprite layer): the hero
 *  mesh 7 with its walk, the airship mesh 12 with its rock.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "hx_audio.h"
#include "hx_internal.h"
#include "hx_cmd.h"
#include "hx_fmv.h"

#define REG(a)   (*(volatile u8 *)(a))
#define T(o)     (*(volatile u8 *)(0x003400 + (o)))     /* the sprite table: slot s at 32 s */
#define P(o)     (*(volatile u8 *)(0x003C20 + (o)))     /* the register page */
#define Q(o)     (*(volatile u8 *)(0x003CF0 + (o)))     /* its upper half (moved from $3C30: emu/r3d.c) */
#define R(o)     (*(volatile u8 *)(0x326800 + (o)))     /* the results */

#define HERO 0
#define SHIP 32                          /* slot 1's byte offset */

/* where the hero starts: by the volcano's flow, facing it (the emulator's
 * world, emu/r3d.c emu_find_start: the same every run) */
#define START_X0 0xA4
#define START_X1 0xB5
#define START_X2 0x00
#define START_Z0 0x08
#define START_Z1 0x09
#define START_Z2 0x00
#define START_YAW 913

#define F_SHOWN 0x01
#define F_SHADOW 0x02
#define F_SITS 0x04
#define F_COLLIDES 0x08
#define F_MOVES 0x40
#define F_PAD 0x80

enum { WALK, RISE, FLY, LAND };

static const u8 preset0[9] = { 1, 40, 6, 16, 0, 6, 0, 1, 24 };     /* the hero: walk, 9.4 cells a second, x1.5 running (its turn unused on foot: the game sets its heading) */
static const u8 preset1[9] = { 2, 128, 4, 4, 64, 20, 1, 2, 32 };   /* the airship: 30 cells a second, x2 boost */
static const u8 shapes[21] = { 1, 5, 5, 0, 22, 0, 0,               /* 0 the hero: a cylinder */
                               0, 26, 10, 0, 10, 0, 0,             /* 1 the hull */
                               0, 45, 16, 21, 43, 0, 0 };          /* 2 the envelope */
static const u8 anim1[10] = { 0, 1, 1, 0, 0, 0, 5, 8, 4, 240 };    /* the airship's rock */
static const u8 anim3[10] = { 1, 4, 4, 0, 0, 0, 0, 6, 1, 16 };     /* the hero's walk, by motion */

u16 mode, low, still, tod;

static void stop_here(const char *a, u16 st) {
    REG(0x002100) = 0x80;
    hx_text_print(3, 12, a);
    hx_text_hex16(3, 14, st);
    REG(0x002100) = 0x0F;
    for (;;) ;
}

/* the player's buttons -> the core's pad word (w3d.c's mapping: Y forward, X back,
 * Left/Right turn, L/R step aside, Up/Down climb, B boost). John, 2026-11-08: the
 * d-pad drives, L/R strafe, Y/B climb and descend, A boosts; X boards and lands. */
static u16 controls(u16 held) {
    u16 c = held & (HX_PAD_LEFT | HX_PAD_RIGHT | HX_PAD_L | HX_PAD_R);
    if (held & HX_PAD_UP)   c |= HX_PAD_Y;      /* forward */
    if (held & HX_PAD_DOWN) c |= HX_PAD_X;      /* back */
    if (held & HX_PAD_Y)    c |= HX_PAD_UP;     /* climb */
    if (held & HX_PAD_B)    c |= HX_PAD_DOWN;   /* descend */
    if (held & HX_PAD_A)    c |= HX_PAD_B;      /* boost */
    return c;
}

/* on foot, Y held: Up/Down tilt the camera behind the hero instead of walking
 * (John, 2026-11-08); the tilt is kept, landing included. 1024ths, the live
 * viewer's range: 70 - 160 (looking up past level) to 70 + 120 (steeply down) */
s16 tilt;
#define TILT_STEP 2
#define TILT_UP   -160
#define TILT_DOWN 120
/* the hero 2x, the camera back so it stands about a third up the screen (John, 2026-11-09: "the hero bigger
   and the camera maybe back so he's maybe 1/3 up the screen"; was 16ths 16, 14 back, 9 up, pitch 70) */
#define HERO_SCALE 32
#define WALK_BACK  18
#define WALK_UP    11
#define WALK_PITCH 59

/* on foot the camera orbits (mode 2): its own heading, L/R turn it; the d-pad's direction is the
   camera's. The hero faces it at once, one of the 8 (John, 2026-11-09: "instead of taking time to
   rotate, could the hero immediately face one of the 8 directions"): the game writes its heading
   into the sprite table (the table is the game's; the core reads it every step) and presses
   forward. (Its shape is a cylinder, so a snap can't swing it into anything.) */
u16 cam_yaw;
#define CAM_TURN  6                      /* 1024ths a frame: ~127 degrees a second */

static void cam_put(void) { Q(0) = (u8)cam_yaw; Q(1) = (u8)(cam_yaw >> 8); }

static u16 walk_controls(u16 held) {
    u16 c, hy;
    s16 dir = -1;
    if (held & HX_PAD_L) cam_yaw -= CAM_TURN;
    if (held & HX_PAD_R) cam_yaw += CAM_TURN;
    cam_yaw &= 1023;
    cam_put();
    if (held & HX_PAD_UP)        dir = (held & HX_PAD_RIGHT) ? 128 : (held & HX_PAD_LEFT) ? 896 : 0;
    else if (held & HX_PAD_DOWN) dir = (held & HX_PAD_RIGHT) ? 384 : (held & HX_PAD_LEFT) ? 640 : 512;
    else if (held & HX_PAD_RIGHT) dir = 256;
    else if (held & HX_PAD_LEFT)  dir = 768;
    if (dir < 0) return 0;
    hy = (u16)(cam_yaw - 256 + (u16)dir) & 1023;   /* the heading: the camera's forward, turned by the pad */
    T(HERO + 9) = (u8)hy; T(HERO + 10) = (u8)(hy >> 8);
    c = HX_PAD_Y;                                  /* forward */
    if (held & HX_PAD_A) c |= HX_PAD_B;            /* run */
    return c;
}

static void walk_pitch(void) {
    u16 p = (u16)(WALK_PITCH + tilt) & 1023;
    Q(2) = (u8)p; Q(3) = (u8)(p >> 8);
}

static void camera_walk(void) {
    P(4) = 2;                            /* orbit, starting behind the hero */
    cam_yaw = (((u16)T(HERO + 9) | ((u16)T(HERO + 10) << 8)) + 256) & 1023;
    cam_put();
    P(6) = 0x00; P(7) = WALK_BACK;       /* back (cells) */
    P(8) = 0x00; P(9) = WALK_UP;         /* up */
    walk_pitch();
}

static void camera_fly(void) {
    P(4) = 1;                            /* follow: behind the airship's heading */
    Q(0) = 0; Q(1) = 0;
    P(6) = 0x00; P(7) = 22;
    P(8) = 0x00; P(9) = 9;
    Q(2) = 105; Q(3) = 0;
}

static void setup(void) {
    volatile u8 *p;
    u16 i;
    p = (volatile u8 *)0x326000;         /* presets */
    for (i = 0; i < 9; i++) { p[i] = preset0[i]; p[16 + i] = preset1[i]; }
    p = (volatile u8 *)0x326200;         /* shapes */
    for (i = 0; i < 21; i++) p[i + (i / 7)] = shapes[i];
    p = (volatile u8 *)0x326400;         /* animations 1 and 3 */
    for (i = 0; i < 10; i++) { p[16 + i] = anim1[i]; p[48 + i] = anim3[i]; }
    p = (volatile u8 *)0x326500;         /* every slot's animation: none */
    for (i = 0; i < 256; i += 4) p[i] = 0xFF;
    p[0] = 3; p[1] = 5; p[2] = 12; p[3] = 0;   /* the hero: its walk, run by motion; byte 3 = 0: BG1 */
    p[4] = 1; p[5] = 1; p[6] = 16; p[7] = 0;   /* the airship: its rock */
    p = (volatile u8 *)0x003400;         /* the sprite table: every slot empty */
    for (i = 0; i < 2048; i++) p[i] = 0;

    T(HERO + 0) = START_X0; T(HERO + 1) = START_X1; T(HERO + 2) = START_X2;
    T(HERO + 3) = START_Z0; T(HERO + 4) = START_Z1; T(HERO + 5) = START_Z2;
    T(HERO + 9) = (u8)START_YAW; T(HERO + 10) = (u8)(START_YAW >> 8);
    T(HERO + 15) = HERO_SCALE; T(HERO + 16) = 7;
    T(HERO + 17) = F_SHOWN | F_SHADOW | F_SITS | F_MOVES | F_PAD | F_COLLIDES;
    T(HERO + 18) = 0; T(HERO + 29) = 1;
    T(SHIP + 15) = 16; T(SHIP + 16) = 12; T(SHIP + 18) = 1; T(SHIP + 29) = 1;   /* hidden until boarded */

    P(5) = 0;                            /* the camera follows slot 0 */
    tilt = 0;
    camera_walk();
    Q(6) = 0;                            /* the pad drives slot 0 */
    P(15) = 1;                           /* the ground flat, the mountains shaded (John, 2026-11-09: "flat works for the grass"; emu: $3C2F bit 0); START toggles */
    tod = 60 * 64;                       /* the live viewer's start */
    P(2) = (u8)tod; P(3) = (u8)(tod >> 8);
    mode = WALK;
}

static void board(void) {
    u16 g;
    u8 i;
    for (i = 0; i < 6; i++) T(SHIP + i) = T(HERO + i);           /* x, z */
    g = (u16)R(2) | ((u16)R(3) << 8);                            /* the ground under the hero */
    g += 4;
    T(SHIP + 6) = 0; T(SHIP + 7) = (u8)g; T(SHIP + 8) = (u8)(g >> 8);
    T(SHIP + 9) = T(HERO + 9); T(SHIP + 10) = T(HERO + 10);      /* facing as the hero did */
    for (i = 20; i < 29; i++) T(SHIP + i) = 0;                   /* still */
    T(SHIP + 17) = F_SHOWN | F_SHADOW | F_MOVES | F_PAD | F_COLLIDES;
    T(HERO + 17) = F_SHADOW | F_SITS | F_PAD | F_COLLIDES;      /* hidden, not moving */
    T(HERO + 26) = 0; T(HERO + 27) = 0;
    Q(6) = 1; P(5) = 1;                  /* the pad and the camera to the airship */
    camera_fly();
    mode = RISE;
}

static void land_done(void) {
    u8 i;
    for (i = 0; i < 6; i++) T(HERO + i) = T(SHIP + i);           /* under the airship */
    T(HERO + 9) = T(SHIP + 9); T(HERO + 10) = T(SHIP + 10);
    T(HERO + 26) = 0; T(HERO + 27) = 0;
    T(HERO + 17) = F_SHOWN | F_SHADOW | F_SITS | F_MOVES | F_PAD | F_COLLIDES;
    T(SHIP + 17) = F_SHOWN | F_SHADOW | F_COLLIDES;              /* moored */
    T(SHIP + 26) = 0; T(SHIP + 27) = 0;
    Q(6) = 0; P(5) = 0;
    camera_walk();
    mode = WALK;
}

/* the command block (the test): snow at 16 from frame 120, gray sky from 300 to 800, sand from 600, weather off at 900;
 * four strikes at 200 (the emulator's log shows each command) */
#define CMD_ARG (*(volatile u8 *)0x003CD1)
#define CMD_OP  (*(volatile u8 *)0x003CD2)
#define CMD_XL  (*(volatile u8 *)0x003CD3)
#define CMD_XH  (*(volatile u8 *)0x003CD4)
#define CMD_ZL  (*(volatile u8 *)0x003CD5)
#define CMD_ZH  (*(volatile u8 *)0x003CD6)
static u16 cmd_frames;

/* op 3: a strike on the game's cell (x, z), 0 to 2047, low byte first. The game adds its own random offset to the cell it means. */
/* the strike's shape, from the 65816: four points down to the ground, each an offset from the ground cell (the same routine as
 * the demo's: a Galois LFSR and a few steps, no multiply) */
static u8 lfsr = 0xA5;
static void pair(int a, int b) { CMD_XL = (u8)(a & 255); CMD_XH = (u8)((a >> 8) & 255); CMD_ZL = (u8)(b & 255); CMD_ZH = (u8)((b >> 8) & 255); }
static u8 rnd8(void) { u8 lsb = lfsr & 1; lfsr >>= 1; if (lsb) lfsr ^= 0xB8; return lfsr; }
static int toward0(int v, int step) { return v > 0 ? (v > step ? v - step : 0) : (v < -step ? v + step : 0); }
/* the bolt as a 3D line list (ops 9-11): four points down to the ground, and a cross on it, relative to the camera's cell
 * (the test's camera starts at the heading 913: its view is 10 cells ahead and 10 to the side) */
static u8 line_buf = 0, staged = 0;
static void push(int v) { CMD_ARG = (u8)v; CMD_OP = 9; }
static void seg(int x0, int z0, int h0, int x1, int z1, int h1, int col) {
    push(x0); push(z0); push(h0); push(x1); push(z1); push(h1); push(col);
}
static int bpx[5], bpz[5], bph[5];          /* the bolt's points (static: the 816's array code) */
static void bolt_stage(void) {
    int gx = 10, gz = 10, i, dx = (rnd8() & 15) - 8, dz = (rnd8() & 15) - 8;
    for (i = 0; i < 4; i++) {
        bpx[i] = gx + dx; bpz[i] = gz + dz; bph[i] = 60 - 15 * i;
        dx = toward0(dx, 2) + (rnd8() & 3) - 1;
        dz = toward0(dz, 2) + (rnd8() & 3) - 1;
    }
    bpx[4] = gx; bpz[4] = gz; bph[4] = 0;
    CMD_ARG = (u8)(1 - line_buf); CMD_OP = 10;
    for (i = 0; i < 4; i++) seg(bpx[i], bpz[i], bph[i], bpx[i + 1], bpz[i + 1], bph[i + 1], 0x3C);
    seg(gx - 2, gz, 0, gx + 2, gz, 0, 0x3C);
    seg(gx, gz - 2, 0, gx, gz + 2, 0, 0x3C);
    staged = 1;
}
static void bolt_commit(void) { CMD_ARG = 0; CMD_OP = 11; line_buf = (u8)(1 - line_buf); staged = 0; }
static void bolt_clear(void) { CMD_ARG = (u8)(1 - line_buf); CMD_OP = 10; CMD_ARG = 0; CMD_OP = 11; line_buf = (u8)(1 - line_buf); }


/* two 16-bit values in the latch: $3CD3-$3CD4 (a), $3CD5-$3CD6 (b), low byte first; signed or not */
static void words(int a, int b) {
    CMD_XL = (u8)(a & 255); CMD_XH = (u8)((a >> 8) & 255);
    CMD_ZL = (u8)(b & 255); CMD_ZH = (u8)((b >> 8) & 255);
}


int main(void) {
    u16 st, ms, pad, h, held;

    REG(0x002100) = 0x80;
    hx_text_init();
    REG(0x002121) = 0;
    REG(0x002122) = 0; REG(0x002122) = 0;
    hx_text_print(3, 3, "HX-422  3D WORLD");
    hx_text_print(3, 5, "LOADING THE 3D CORE");
    hx_text_screen_on();
    if (!hx_sig_ok || hx_core_rev < 36) stop_here("NEEDS THE HX-422 CORE", hx_core_rev);
    hx_apu_init();

    st = hx_core_swap("fpga_hx422_3d.bi3", &ms);
    if (st) stop_here("NO 3D CORE", st);
    REG(0x002100) = 0x80;                /* hx_init after the swap: the text again */
    hx_text_init();
    hx_text_print(3, 3, "HX-422  3D WORLD");
    hx_text_screen_on();
    st = hx_audio_init();
    if (st) stop_here("NO AUDIO ENGINE", st);
    setup();
    P(0) = 1;                            /* FRAME DONE: the tables are the game's */

    st = hx_fmv_start_core("r3dlive.hxv", HX_3D_RENDER);   /* the core fills the ring itself */
    if (st) stop_here("R3DLIVE.HXV", st);

    low = 0xFFFF; still = 0;
    for (;;) {
        hx_wait_vblank();
        if (!hx_fmv_running()) { hx_fmv_stop(); stop_here("THE PICTURE STOPPED", 0); }
        held = hx_pad_held[0];
        if (mode == WALK && (held & HX_PAD_Y)) {
            if (held & HX_PAD_UP) { tilt -= TILT_STEP; if (tilt < TILT_UP) tilt = TILT_UP; }
            if (held & HX_PAD_DOWN) { tilt += TILT_STEP; if (tilt > TILT_DOWN) tilt = TILT_DOWN; }
            held &= (u16)~(HX_PAD_UP | HX_PAD_DOWN);   /* tilting, not walking */
            walk_pitch();
        }
        pad = mode == WALK ? walk_controls(held) : controls(held);
        if (hx_pad_new[0] & HX_PAD_START) P(15) ^= 1;   /* the ground: flat or lit */
        if (hx_pad_new[0] & HX_PAD_X) {
            if (mode == WALK) board();
            else if (mode == FLY || mode == RISE) { mode = LAND; low = 0xFFFF; still = 0; }
            else mode = FLY;
        }
        h = (u16)T(SHIP + 7) | ((u16)T(SHIP + 8) << 8);          /* the airship's height, units */
        if (mode == RISE) {
            pad = (pad | HX_PAD_UP) & (u16)~HX_PAD_DOWN;
            if (h >= 287) mode = FLY;    /* over every mountain: the walls' top 255, its clearance and a margin */
        } else if (mode == LAND) {
            pad = (pad | HX_PAD_DOWN) & (u16)~HX_PAD_UP;
            if (h < low) { low = h; still = 0; }
            else if (++still >= 10) land_done();   /* as low as it goes */
        }
        Q(4) = (u8)pad; Q(5) = (u8)(pad >> 8);
        tod += (hx_pad_held[0] & HX_PAD_SELECT) ? 64 : 1;
        P(2) = (u8)tod; P(3) = (u8)(tod >> 8);
        cmd_frames++;
        if (cmd_frames == 120) { CMD_ARG = 1 | (16 << 3); CMD_OP = 1; }   /* weather: snow at 16 */
        if (cmd_frames == 300) { words(0x4210, 0); CMD_ARG = 0; CMD_OP = 4; }    /* the sky: gray (BGR555) */
        if (cmd_frames == 350) { words(0, 60); CMD_ARG = 0; CMD_OP = 5; }        /* the sun: azimuth 0, 60 up */
        if (cmd_frames == 600) { CMD_ARG = 2 | (16 << 3); CMD_OP = 1; }         /* weather: sand at 16 */
        if (cmd_frames == 600) { words(6623, 0); CMD_ARG = 0; CMD_OP = 4; }     /* the sky: sunset orange */
        if (cmd_frames == 600) { words(0, -100); CMD_ARG = 0; CMD_OP = 5; }     /* the sun: 100 below: night */
        if (cmd_frames == 800) { words(25030, 0); CMD_ARG = 0; CMD_OP = 4; }    /* the sky: blue */
        if (cmd_frames == 800) { words(512, 200); CMD_ARG = 0; CMD_OP = 5; }    /* the sun: azimuth 512, 200 up */
        if (cmd_frames == 800) { words(0, 150); CMD_ARG = 0; CMD_OP = 6; }      /* the moon: azimuth 0, 150 up */
        if (cmd_frames == 800) { words(300, 0); CMD_ARG = 0; CMD_OP = 7; }      /* the star globe: 300 */
        if (cmd_frames == 260) bolt_clear();
        if (cmd_frames == 900) { CMD_ARG = 0; CMD_OP = 1; }               /* weather off */
        if (cmd_frames == 200) { words(0x7FFF, 0); CMD_ARG = 0; CMD_OP = 4; }   /* the sky flashes white with the strikes (op 4) */
        if (cmd_frames == 204) { words(25030, 0); CMD_ARG = 0; CMD_OP = 4; }    /* and back to blue: four frames of white (the test; a real flash may be one or two) */
        if (cmd_frames == 200) {                                  /* two shaped strikes near the camera, and one straight at the game's cell */
            bolt_stage(); bolt_commit();
        }
        P(0) = 1;                        /* FRAME DONE */
    }
    return 0;
}
