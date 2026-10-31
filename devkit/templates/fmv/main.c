/* ============================================================
 *  fmv -- full-motion video from a file on the card.
 *
 *    hx-new mygame -From fmv
 *    hx-encode movie.mp4 -Mode 192hq -Out projects\mygame\assets\intro.hxv
 *    hx-build mygame
 *
 *  hx-encode needs ffmpeg.exe: put it in tools\ffmpeg (README.md, "Video").
 *  The two modes are one file type, and hx_fmv_play plays either:
 *
 *    192hq  240x192, 20 fps: the better picture, with subtitle tracks
 *    200    240x200, 20 fps: one layer, leaving the sprites free
 *
 *  hx_fmv_play takes over the screen and blocks until the clip ends or
 *  START stops it. It leaves the screen blanked and VRAM full of the
 *  clip's tiles, so set the screen up again afterwards, as show_menu does.
 *  To keep a game's loop running under a clip, use hx_fmv_start (hx_fmv.h).
 *
 *    A      play intro.hxv
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "hx_audio.h"
#include "hx_fmv.h"
#include "build_id.h"

#define CLIP "intro.hxv"

static void show_menu(u16 st)
{
    (*(volatile u8 *)0x002100) = 0x80;  /* blank, to write the screen */
    hx_text_init();
    hx_text_print(2, 2, "FMV");
    hx_text_print(22, 2, HX_BUILD);
    if (st == 0x44) {
        hx_text_print(2, 6, "NO INTRO.HXV ON THE CARD");
        hx_text_print(2, 8, "MAKE ONE WITH HX-ENCODE");
    } else if (st) {
        hx_text_print(2, 6, "COULDN'T PLAY IT, STATUS");
        hx_text_hex8(27, 6, st);
    } else {
        hx_text_print(2, 6, "A PLAYS INTRO.HXV");
    }
    hx_text_screen_on();
}

int main(void)
{
    u16 st;

    hx_text_init();
    hx_text_screen_on();
    if (!hx_sig_ok) hx_fail("NO HX-422 CORE", 0);
    st = hx_boot(0);
    if (st) hx_fail("BOOT FAILED", st);

    show_menu(hx_fmv_info(CLIP));

    for (;;) {
        hx_wait_vblank();
        if (hx_pad_new[0] & HX_PAD_A) {
            st = hx_fmv_play(CLIP, 0, 0);       /* first subtitle and sound tracks */
            show_menu(st);
        }
    }
    return 0;
}
