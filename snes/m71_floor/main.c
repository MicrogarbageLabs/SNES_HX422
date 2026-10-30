/* ============================================================
 *  hx422_m71 -- M71: the mode 7 unit's floor, on the cart.
 *
 *  A mode 7 field of green squares with a white cross through the map's
 *  middle and a red landmark at texels 512-527. The mode 7 unit builds the
 *  matrix for every line (TABLE); four HDMA channels feed it to M7A-M7D
 *  straight from the unit's window at $34:6000, and a fifth switches the
 *  floor off above the horizon (the unit's FLOOR LINE), so the sky is the
 *  backdrop. Every frame: LATCH, the frame's M7X/M7Y/M7HOFS/M7VOFS from
 *  the image's tail, then the next camera and TABLE + PROJECT.
 *
 *    LEFT / RIGHT  turn                 UP / DOWN   forward / back
 *    L / R         look up / down       X / B       rise / sink
 *    A             POINT_AT: face the landmark (yaw and pitch from the unit)
 *    SELECT        back to the start
 *
 *  Sprites check the unit against itself on real hardware:
 *    - a yellow cross at the screen centre;
 *    - a yellow ring placed by PROJECT on the landmark's centre: it must
 *      sit on the red square however the camera moves (a line or two of
 *      drift says the PPU's line counter base, M7_YB, is not 1);
 *    - with A held, the landmark stays under the cross.
 *
 *  Needs core rev 0.48+ built with the unit (tools\build-fpga.ps1 -M7).
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "build_id.h"

#define REG_INIDISP (*(volatile u8 *)0x002100)
#define REG_OBSEL   (*(volatile u8 *)0x002101)
#define REG_BGMODE  (*(volatile u8 *)0x002105)
#define REG_M7HOFS  (*(volatile u8 *)0x00210D)
#define REG_M7VOFS  (*(volatile u8 *)0x00210E)
#define REG_VMAIN   (*(volatile u8 *)0x002115)
#define REG_VMADD   (*(volatile u16 *)0x002116)
#define REG_VMDATAL (*(volatile u8 *)0x002118)
#define REG_VMDATAH (*(volatile u8 *)0x002119)
#define REG_VMDATA  (*(volatile u16 *)0x002118)
#define REG_M7SEL   (*(volatile u8 *)0x00211A)
#define REG_M7X     (*(volatile u8 *)0x00211F)
#define REG_M7Y     (*(volatile u8 *)0x002120)
#define REG_CGADD   (*(volatile u8 *)0x002121)
#define REG_CGDATA  (*(volatile u8 *)0x002122)
#define REG_TM      (*(volatile u8 *)0x00212C)
#define REG_HDMAEN  (*(volatile u8 *)0x00420C)

#define K_B      0x8000
#define K_SELECT 0x2000
#define K_UP     0x0800
#define K_DOWN   0x0400
#define K_LEFT   0x0200
#define K_RIGHT  0x0100
#define K_A      0x0080
#define K_X      0x0040
#define K_L      0x0020
#define K_R      0x0010

#define LANDMARK  (520 * 16)              /* the red square's centre, s12.4 */

s16 cam_x, cam_y, cam_z;
u16 cam_yaw, cam_pitch;
u16 i, k, tx, ty, v, held, nw, floor_line, fl;
s16 sx, sy, sn, cs;
u8  HX_WRAM tm_hdma[8];           /* HDMA reads it: WRAM ($7E, below), not cart RAM */

static void halt(void) {
    for (;;) hx_wait_vblank();
}

static void cg(u16 c) {
    REG_CGDATA = (u8)c;
    REG_CGDATA = (u8)(c >> 8);
}

/* the map: 32-texel squares, a white cross on row and column 64, the red
   landmark at tiles 64-65 */
static u8 map_at(void) {
    if (tx >= 64 && tx < 66 && ty >= 64 && ty < 66) return 3;
    if (tx == 64 || ty == 64) return 4;
    return (u8)((((tx >> 2) ^ (ty >> 2)) & 1) + 1);
}

/* char c's pixel at (x, y): squares 1 and 2 have a dark one-texel border */
static u8 char_px(u16 c, u16 x, u16 y) {
    if (c == 0) return 0;
    if ((c == 1 || c == 2) && (x == 0 || y == 0)) return 5;
    return (u8)c;
}

static void vram_setup(void) {
    /* the 128 x 128 map in the low bytes of words 0-16383 */
    REG_VMAIN = 0x00;
    REG_VMADD = 0;
    for (ty = 0; ty < 128; ty++)
        for (tx = 0; tx < 128; tx++) REG_VMDATAL = map_at();
    /* chars 0-4 in the high bytes of words 0-319 */
    REG_VMAIN = 0x80;
    REG_VMADD = 0;
    for (k = 0; k < 5; k++)
        for (i = 0; i < 64; i++) REG_VMDATAH = char_px(k, i & 7, i >> 3);
    /* sprite tiles at word $6000: 0 a cross, 1 a ring (4bpp, colour 1) */
    REG_VMAIN = 0x80;
    REG_VMADD = 0x6000;
    for (i = 0; i < 8; i++) REG_VMDATA = (i == 3 || i == 4) ? 0x00FF : 0x0018;    /* planes 0, 1 */
    for (i = 0; i < 8; i++) REG_VMDATA = 0;                                        /* planes 2, 3 */
    for (i = 0; i < 8; i++) REG_VMDATA = (i == 0 || i == 7) ? 0x003C : (i == 1 || i == 6) ? 0x0042 : 0x0081;
    for (i = 0; i < 8; i++) REG_VMDATA = 0;

    REG_CGADD = 0;
    cg(0x7E8C);                    /* 0 sky */
    cg(0x230A);                    /* 1 light grass */
    cg(0x1206);                    /* 2 dark grass */
    cg(0x001F);                    /* 3 red */
    cg(0x7FFF);                    /* 4 white */
    cg(0x0903);                    /* 5 border */
    REG_CGADD = 128;
    cg(0);
    cg(0x03FF);                    /* sprites: yellow */
}

static void oam_setup(void) {
    for (i = 0; i < 128; i++) {
        hx_oam[i * 4] = 0;
        hx_oam[i * 4 + 1] = 224;
        hx_oam[i * 4 + 2] = 0;
        hx_oam[i * 4 + 3] = 0x30;
    }
    for (i = 512; i < 544; i++) hx_oam[i] = 0;
    hx_oam[0] = 124;               /* the cross at the centre (OAM y is a line early) */
    hx_oam[1] = 112 - 4 - 1;
    hx_oam[6] = 1;                 /* the ring */
}

/* HDMA: M7A-M7D from the unit's window, TM from tm_hdma (sky above the floor) */
static void hdma_setup(void) {
    *(volatile u8 *)0x004320 = 0x02; *(volatile u8 *)0x004321 = 0x1B;
    *(volatile u16 *)0x004322 = HX_M7_HDMA_A; *(volatile u8 *)0x004324 = HX_M7_BANK;
    *(volatile u8 *)0x004330 = 0x02; *(volatile u8 *)0x004331 = 0x1C;
    *(volatile u16 *)0x004332 = HX_M7_HDMA_B; *(volatile u8 *)0x004334 = HX_M7_BANK;
    *(volatile u8 *)0x004340 = 0x02; *(volatile u8 *)0x004341 = 0x1D;
    *(volatile u16 *)0x004342 = HX_M7_HDMA_C; *(volatile u8 *)0x004344 = HX_M7_BANK;
    *(volatile u8 *)0x004350 = 0x02; *(volatile u8 *)0x004351 = 0x1E;
    *(volatile u16 *)0x004352 = HX_M7_HDMA_D; *(volatile u8 *)0x004354 = HX_M7_BANK;
    *(volatile u8 *)0x004360 = 0x00; *(volatile u8 *)0x004361 = 0x2C;
    *(volatile u16 *)0x004362 = (u16)tm_hdma; *(volatile u8 *)0x004364 = 0x7E;
}

/* TM per line: sprites only above the floor line, BG1 + sprites from it */
static void tm_table(void) {
    k = 0;
    fl = floor_line;
    while (fl > 127) { tm_hdma[k++] = 127; tm_hdma[k++] = 0x10; fl -= 127; }
    if (fl) { tm_hdma[k++] = (u8)fl; tm_hdma[k++] = 0x10; }
    tm_hdma[k++] = 1;
    tm_hdma[k++] = 0x11;
    tm_hdma[k] = 0;
}

static void cam_start(void) {
    cam_x = LANDMARK;
    cam_y = 700 * 16;
    cam_z = 40 * 16;
    cam_yaw = 0;
    cam_pitch = 2500;
}

static void cam_write(void) {
    HX_M7_X = cam_x;
    HX_M7_Y = cam_y;
    HX_M7_Z = cam_z;
    HX_M7_YAW = cam_yaw;
    HX_M7_PITCH = cam_pitch;
}

/* the latched frame's registers into the PPU (write-twice registers) */
static void ppu_frame(void) {
    floor_line = HX_M7_TAIL_FLOOR;
    v = (u16)HX_M7_TAIL_M7X;  REG_M7X = (u8)v;    REG_M7X = (u8)(v >> 8);
    v = (u16)HX_M7_TAIL_M7Y;  REG_M7Y = (u8)v;    REG_M7Y = (u8)(v >> 8);
    v = (u16)HX_M7_TAIL_HOFS; REG_M7HOFS = (u8)v; REG_M7HOFS = (u8)(v >> 8);
    v = (u16)HX_M7_TAIL_VOFS; REG_M7VOFS = (u8)v; REG_M7VOFS = (u8)(v >> 8);
    tm_table();
    /* the ring: point 0's projection */
    sx = (s16)(HX_M7_POINTS[8] | (HX_M7_POINTS[9] << 8));
    sy = (s16)(HX_M7_POINTS[10] | (HX_M7_POINTS[11] << 8));
    if (HX_M7_POINTS[14] & HX_M7_P_VISIBLE) {
        hx_oam[4] = (u8)(sx - 4);
        hx_oam[5] = (u8)(sy - 4 - 1);
    } else {
        hx_oam[5] = 224;
    }
}

static void wait_unit(void) {
    while (HX_M7_STATUS & HX_M7_BUSY) ;
}

int main(void) {
    hx_text_init();
    hx_text_print(1, 1, "M71 MODE 7 FLOOR");
    hx_text_print(22, 1, HX_BUILD);
    if (!hx_sig_ok || hx_core_rev < 48) {
        hx_text_screen_on();
        hx_text_print(1, 3, "NEEDS CORE REV 0.48+   REV");
        hx_text_hex8(28, 3, hx_core_rev);
        halt();
    }
    if (HX_M7_STATUS & HX_M7_ABSENT) {
        hx_text_screen_on();
        hx_text_print(1, 3, "CORE BUILT WITHOUT MODE 7");
        hx_text_print(1, 4, "BUILD-FPGA -M7 ADDS IT");
        halt();
    }

    REG_INIDISP = 0x80;
    vram_setup();
    oam_setup();
    REG_OBSEL = 0x03;              /* 8x8 / 16x16, sprite tiles at word $6000 */
    REG_BGMODE = 7;
    REG_M7SEL = 0x00;
    REG_TM = 0x11;

    /* the unit: the camera, the landmark as point 0, the first table */
    cam_start();
    HX_M7_FOCAL = 256;
    HX_M7_CY = 112;
    HX_M7_FAR = 1500;
    HX_M7_NPTS = 1;
    *(volatile s16 *)0x346800 = LANDMARK;
    *(volatile s16 *)0x346802 = LANDMARK;
    *(volatile s16 *)0x346804 = 0;
    cam_write();
    HX_M7_CMD = HX_M7_C_TABLE | HX_M7_C_PROJECT;
    wait_unit();
    HX_M7_CMD = HX_M7_C_LATCH;
    ppu_frame();
    hdma_setup();

    hx_wait_vblank();
    REG_HDMAEN = 0x7C;             /* channels 2-6 */
    REG_INIDISP = 0x0F;

    for (;;) {
        hx_wait_vblank();
        if (HX_M7_STATUS & HX_M7_BUSY) continue;      /* late: keep the last frame */
        HX_M7_CMD = HX_M7_C_LATCH;
        ppu_frame();

        held = hx_pad_held[0];
        nw = hx_pad_new[0];
        if (held & K_LEFT) cam_yaw -= 256;
        if (held & K_RIGHT) cam_yaw += 256;
        if ((held & K_L) && cam_pitch > 64) cam_pitch -= 64;
        if ((held & K_R) && cam_pitch < 15000) cam_pitch += 64;
        if ((held & K_X) && cam_z < 30000) cam_z += 8;
        if ((held & K_B) && cam_z > 24) cam_z -= 8;
        if (nw & K_SELECT) cam_start();
        if (held & (K_UP | K_DOWN)) {
            /* forward is (sin, -cos) of the yaw: 2 texels a frame */
            HX_M7_IN0 = (s16)cam_yaw;
            HX_M7_CMD = HX_M7_C_SINCOS;
            wait_unit();
            sn = HX_M7_OUT0 / 512;
            cs = HX_M7_OUT1 / 512;
            if (held & K_UP)   { cam_x += sn; cam_y -= cs; }
            if (held & K_DOWN) { cam_x -= sn; cam_y += cs; }
        }
        cam_write();
        if (held & K_A) {
            HX_M7_IN0 = LANDMARK;
            HX_M7_IN1 = LANDMARK;
            HX_M7_IN2 = 0;
            HX_M7_CMD = HX_M7_C_POINT_AT | HX_M7_C_TABLE | HX_M7_C_PROJECT;
            wait_unit();
            cam_yaw = HX_M7_YAW;
            cam_pitch = HX_M7_PITCH;
        } else {
            HX_M7_CMD = HX_M7_C_TABLE | HX_M7_C_PROJECT;
        }
    }
    return 0;
}
