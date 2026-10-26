/* ============================================================
 *  minimal -- the smallest HX-422 game: text on the screen, the pad, a
 *  frame loop. Start here when you want nothing in the way. The text
 *  font is space, 0-9, A-Z, > (an arrow), - . : /
 *
 *    .\devkit\new-project.ps1 mygame -From minimal
 *    .\devkit\build.ps1 projects\mygame
 *
 *  What the runtime (hxrt) has done before main: the 65816 set up, RAM
 *  cleared, the HX-422 checked for (hx_sig_ok, hx_core_rev) and its
 *  vblank handler installed. That handler reads the pads every frame
 *  (hx_pad_held / hx_pad_new) and counts the frames the game missed
 *  (hx_lag_frames).
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "build_id.h"

/* the pad's bits, in hx_pad_held / hx_pad_new */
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

u16 x, y, presses, held, nw;    /* globals: 816-tcc is much faster with them than with locals */

int main(void) {
    tm_setup();                 /* the text layer, in forced blank */
    if (hx_sig_ok) tm_shadow_on();   /* print anywhere: the vblank uploads the text */
    tm_print(1, 1, "HX-422 MINIMAL");
    tm_print(24, 1, HX_BUILD);
    tm_screen_on();
    if (!hx_sig_ok) {           /* not an HX-422 (or the wrong core on the card) */
        tm_print(1, 3, "NO HX-422 CORE");
        for (;;) hx_wait_vblank();
    }
    tm_print(1, 3, "CORE REV");
    tm_hex8(10, 3, hx_core_rev);
    tm_print(1, 5, "PAD");
    tm_print(1, 6, "PRESSES");
    tm_print(1, 7, "LAG");
    tm_print(1, 12, "D-PAD MOVES THE ARROW");
    x = 15; y = 9;

    for (;;) {
        hx_wait_vblank();       /* one pass a frame */
        held = hx_pad_held[0];
        nw = hx_pad_new[0];     /* pressed since the last frame */

        /* the game */
        tm_print(x, y, " ");
        if ((nw & K_LEFT) && x > 0) x--;
        if ((nw & K_RIGHT) && x < 31) x++;
        if ((nw & K_UP) && y > 9) y--;
        if ((nw & K_DOWN) && y < 11) y++;
        if (nw) presses++;

        /* drawing */
        tm_print(x, y, ">");
        tm_hex16(10, 5, held);
        tm_hex16(10, 6, presses);
        tm_hex16(10, 7, hx_lag_frames);
    }
    return 0;
}
