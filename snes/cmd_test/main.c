/* ============================================================
 *  hx422_cmd_test -- the 3D command block, from the 65816.
 *
 *  $3CD1 is the argument; $3CD3-$3CD6 hold a 16-bit pair (low byte first); writing $3CD2 runs the
 *  op: 1 the weather (kind in bits 0-2, intensity in bits 3-7), 4 the sky's colour (BGR555), 5 the
 *  sun, 6 the moon (azimuth and elevation, 1024ths), 7 the star globe's angle.
 *  This sends six, a frame apart: snow at 16, sky gray, sun up, moon up, star globe turned,
 *  weather off, then shows SENT. The emulator logs each command it receives with HX422CMDLOG=1.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "hx422_int.h"
#include "hx_cmd.h"

#define REG_HVBJOY (*(volatile u8 *)0x004212)
#define CMD_ARG    (*(volatile u8 *)0x003CD1)
#define CMD_OP     (*(volatile u8 *)0x003CD2)
#define CMD_XL     (*(volatile u8 *)0x003CD3)
#define CMD_XH     (*(volatile u8 *)0x003CD4)
#define CMD_ZL     (*(volatile u8 *)0x003CD5)
#define CMD_ZH     (*(volatile u8 *)0x003CD6)

static void wait_frame(void) {
    while (REG_HVBJOY & 0x80) ;       /* leave any vblank we are already in */
    while (!(REG_HVBJOY & 0x80)) ;    /* wait for the next one */
}

/* two 16-bit values in the latch, low byte first */
static void words(int a, int b) {
    CMD_XL = (u8)(a & 255); CMD_XH = (u8)((a >> 8) & 255);
    CMD_ZL = (u8)(b & 255); CMD_ZH = (u8)((b >> 8) & 255);
}

static void command(u8 op, u8 arg) {              /* the argument, then the op: one command a frame */
    CMD_ARG = arg;
    CMD_OP = op;
    wait_frame();
}

int main(void) {
    u16 st, ms;

    hx_text_init();
    hx_text_print(1, 1, "HX422 CMD TEST");
    hx_text_screen_on();
    st = hx_core_swap("fpga_hx422_3d.bi3", &ms);   /* the 3D core: the command block answers only with it */
    if (st) {
        hx_text_print(1, 3, "NO 3D CORE");
        for (;;) wait_frame();
    }
    command(1, 1 | (16 << 3));        /* weather: snow at 16 */
    words(0x4210, 0); command(4, 0);  /* the sky: gray */
    words(0, 60); command(5, 0);      /* the sun: azimuth 0, 60 up */
    words(512, 100); command(6, 0);   /* the moon: azimuth 512, 100 up */
    words(300, 0); command(7, 0);     /* the star globe: 300 */
    command(1, 0);                    /* weather off */
    hx_text_print(1, 3, "SENT 6 COMMANDS");
    for (;;) wait_frame();
}
