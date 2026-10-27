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

u16 x, y, presses, held, nw;    /* globals: 816-tcc is much faster with them than with locals */

int main(void) {
    hx_text_init();                 /* the text layer, in forced blank */
    if (hx_sig_ok) hx_text_shadow_on();   /* print anywhere: the vblank uploads the text */
    hx_text_print(1, 1, "HX-422 MINIMAL");
    hx_text_print(24, 1, HX_BUILD);
    hx_text_screen_on();
    if (!hx_sig_ok) hx_fail("NO HX-422 CORE", 0);   /* not an HX-422, or the wrong core on the card */
    hx_text_print(1, 3, "CORE REV");
    hx_text_hex8(10, 3, hx_core_rev);
    hx_text_print(1, 5, "PAD");
    hx_text_print(1, 6, "PRESSES");
    hx_text_print(1, 7, "LAG");
    hx_text_print(1, 12, "D-PAD MOVES THE ARROW");
    hx_text_print(1, 15, "Hello, world! (a+b)=[c]");
    hx_text_print(0, 17, " !\"#$%&'()*+,-./0123456789:;<=>?");   /* the whole font */
    hx_text_print(0, 18, "@ABCDEFGHIJKLMNOPQRSTUVWXYZ[\\]^_");
    hx_text_print(0, 19, "`abcdefghijklmnopqrstuvwxyz{|}~");
    x = 15; y = 9;

    for (;;) {
        hx_wait_vblank();       /* one pass a frame */
        held = hx_pad_held[0];
        nw = hx_pad_new[0];     /* pressed since the last frame */

        /* the game */
        hx_text_print(x, y, " ");
        if ((nw & HX_PAD_LEFT) && x > 0) x--;
        if ((nw & HX_PAD_RIGHT) && x < 31) x++;
        if ((nw & HX_PAD_UP) && y > 9) y--;
        if ((nw & HX_PAD_DOWN) && y < 11) y++;
        if (nw) presses++;

        /* drawing */
        hx_text_print(x, y, ">");
        hx_text_hex16(10, 5, held);
        hx_text_hex16(10, 6, presses);
        hx_text_hex16(10, 7, hx_lag_frames);
    }
    return 0;
}
