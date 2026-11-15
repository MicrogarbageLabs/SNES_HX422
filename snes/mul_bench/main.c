/* ============================================================
 *  sky_clock -- the sun and the moon placed by the 65816 (snes/sky_clock/sky.c).
 *
 *  The world as cmd_world has it (the hero stands at its start, the camera orbits it). Each frame the test turns the
 *  camera through the sweep (sky_test_yaw, sky_test_pitch; the same sweep as sky_check seq) and the 65816 sends the
 *  sun and the moon: their azimuth and elevation (ops 5, 6), and their screen positions and the moon's phase (ops 12,
 *  13), which the renderer draws as stamps. With HX422CMDLOG=1 the emulator logs each op; sky_check seq prints the
 *  same lines from the host, and they should agree.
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


#define BM_MUL_A  (*(volatile u16 *)0x003C30)
#define BM_MUL_B  (*(volatile u16 *)0x003C32)
#define BM_MUL_LO (*(volatile u16 *)0x003C38)
#define BM_MUL_HI (*(volatile s16 *)0x003C3A)
#define BM_CMD_ARG (*(volatile u8 *)0x003CD1)
#define BM_CMD_OP  (*(volatile u8 *)0x003CD2)
#define BM_CMD_XL  (*(volatile u8 *)0x003CD3)
#define BM_CMD_XH  (*(volatile u8 *)0x003CD4)
#define BM_CMD_ZL  (*(volatile u8 *)0x003CD5)
#define BM_CMD_ZH  (*(volatile u8 *)0x003CD6)

static s32 bm_v[42];                       /* the operands: file scope (the 816's array code) */
static volatile s32 bm_sink;
static volatile u16 bm_sink16;

/* one 16 x 16 signed product, the low and high words out: the multiplier's own work */
static void hwmul(u16 a, u16 b, u16 *lo, s16 *hi) {
    BM_MUL_A = a;
    BM_MUL_B = b;
    *lo = BM_MUL_LO;
    *hi = BM_MUL_HI;
}

/* the low 32 bits of a * b from three 16 x 16 products */
static s32 wmul(s32 a, s32 b) {
    u16 al = (u16)a, ah = (u16)((u32)a >> 16), bl = (u16)b, bh = (u16)((u32)b >> 16);
    u16 l0, l1, l2;
    s16 h0, h1, h2;
    hwmul(al, bl, &l0, &h0);
    hwmul(al, bh, &l1, &h1);
    hwmul(ah, bl, &l2, &h2);
    return (s32)(((u32)(u16)h0 << 16) | l0) + ((s32)(u16)(l1 + l2) << 16);
}

static void body_empty(void) { }

static void body_hw(void) {
    u16 lo;
    s16 hi;
    hwmul((u16)bm_v[3], 1234, &lo, &hi);
    bm_sink16 ^= lo ^ (u16)hi;
}

static void body_mul38(void) {
    s32 acc = 0;
    u16 k;
    for (k = 0; k < 38; k++) acc += wmul(bm_v[k], bm_v[k + 1]);
    bm_sink = acc;
}

static void body_add40(void) {
    s32 acc = 0;
    u16 k;
    for (k = 0; k < 40; k++) acc = (acc >> 1) + bm_v[k];
    bm_sink = acc;
}

static void body_sphere(void) {
    s32 acc = 0;
    u16 k;
    for (k = 0; k < 38; k++) acc += wmul(bm_v[k], bm_v[k + 1]);
    for (k = 0; k < 40; k++) acc = (acc >> 1) + bm_v[k];
    bm_sink = acc;
}

static void body(u8 id) {
    switch (id) {
    case 1: body_empty(); break;
    case 2: body_hw(); break;
    case 3: bm_sink = wmul(bm_v[1], bm_v[2]); break;
    case 4: body_mul38(); break;
    case 5: body_add40(); break;
    default: body_sphere(); break;
    }
}

static u8 vblank(void) { return (u8)(REG(0x004212) >> 7); }

/* the bodies that run in `frames` TV frames, counted from a vblank's start */
static u32 count_bodies(u8 id, u16 frames) {
    u32 n = 0;
    u16 f = 0;
    u8 prev, cur;
    while (vblank()) ;                     /* leave a vblank that is running */
    while (!vblank()) ;                    /* then the next one's start */
    prev = 1;
    while (f < frames) {
        body(id);
        n++;
        cur = vblank();
        if (cur && !prev) {                /* a new vblank: one more frame done */
            f++;
            P(0) = 1;                      /* FRAME DONE for the 3D core, each frame */
        }
        prev = cur;
    }
    return n;
}

/* the vblank flag's rising edges over 60000 polls (about one a frame per 1000 polls if it moves) */
static u32 edge_count(void) {
    u16 k;
    u32 e = 0;
    u8 pv = vblank(), cv;
    for (k = 0; k < 60000; k++) {
        cv = vblank();
        if (cv && !pv) e++;
        pv = cv;
    }
    return e;
}

static void send(u8 id, u32 n) {
    P(0) = 1;                              /* FRAME DONE, so the renderer is not left waiting on this command */
    BM_CMD_XL = (u8)n;
    BM_CMD_XH = (u8)(n >> 8);
    BM_CMD_ZL = (u8)(n >> 16);
    BM_CMD_ZH = (u8)(n >> 24);
    BM_CMD_ARG = id;
    BM_CMD_OP = 14;
}

static void fill_operands(void) {
    u16 k;
    for (k = 0; k < 42; k++) bm_v[k] = (s32)(k * 1237 + 61) * 977 - 300000;
}


int main(void) {
    u16 st, ms;

    REG(0x002100) = 0x80;
    hx_text_init();
    REG(0x002121) = 0;
    REG(0x002122) = 0; REG(0x002122) = 0;
    hx_text_print(3, 3, "HX-422  MUL BENCH");
    hx_text_print(3, 5, "LOADING THE 3D CORE");
    hx_text_screen_on();
    if (!hx_sig_ok || hx_core_rev < 36) stop_here("NEEDS THE HX-422 CORE", hx_core_rev);
    hx_apu_init();

    st = hx_core_swap("fpga_hx422_3d.bi3", &ms);
    if (st) stop_here("NO 3D CORE", st);
    REG(0x002100) = 0x80;
    hx_text_init();
    hx_text_print(3, 3, "HX-422  MUL BENCH");
    hx_text_print(3, 5, "MEASURING");
    hx_text_screen_on();
    st = hx_audio_init();
    if (st) stop_here("NO AUDIO ENGINE", st);
    setup();                               /* the world as the sky ROM sets it: the renderer needs its tables */
    P(0) = 1;
    st = hx_fmv_start_core("r3dlive.hxv", HX_3D_RENDER);
    if (st) stop_here("R3DLIVE.HXV", st);

    fill_operands();
    REG(0x004200) = 0;                     /* NMI off while timing: the runtime's NMI would take cycles from the bodies */
    send(7, edge_count());
    send(1, count_bodies(1, 20));
    send(2, count_bodies(2, 20));
    send(3, count_bodies(3, 20));
    send(5, count_bodies(5, 20));
    send(0, 0);                            /* done */

    hx_text_print(3, 7, "DONE: SEE THE COMMAND LOG");
    REG(0x002100) = 0x0F;
    for (;;) ;
    return 0;
}
