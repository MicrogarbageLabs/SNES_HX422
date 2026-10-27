/* ============================================================
 *  fmv_demo -- the HX-422's full-motion video, both modes, with live
 *  subtitle and soundtrack switching: an interactive demo.
 *
 *  Two clips from the ROM's folder (tools/encode-hxv.ps1):
 *
 *    fmv200.hxv   -Mode 200    240x200, one 4bpp layer: leaves the
 *                              sprites free for a game's own overlay
 *    fmv192.hxv   -Mode 192hq  240x192, 4bpp + a gray layer added by
 *                              colour math, and subtitle tracks
 *
 *  A plain black menu: the two clips, an arrow, the controls below.
 *
 *    UP / DOWN   choose a clip            A / START   play it
 *
 *  While a clip plays, everything changes on the fly:
 *
 *    L / R       subtitle track, then off (the 192hq clip): the ARM swaps
 *                the subtitle bitmaps in the records already buffered too,
 *                so the new text shows in a frame or two
 *    UP / DOWN   soundtrack (both clips): the ARM moves the stream to the
 *                other language's full mix at the same moment and rewrites
 *                what it had buffered, so it's heard within ~0.1 s
 *    SELECT      the subtitle box on / off (the 192hq clip, if encoded
 *                with one): the picture behind the text at half brightness
 *    START       back to the menu
 *
 *  Each clip remembers the tracks it was left on. A clip that isn't on
 *  the card says MISSING on its line.
 *
 *  Needs core rev 0.36 and firmware 20261022130724 or later.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "hx_audio.h"
#include "hx_internal.h"
#include "hx_fmv.h"
#include "hx_fmv2.h"                  /* the 192hq counters (hx_fv2_*) */

#define K_A      0x0080
#define K_START  0x1000
#define K_UP     0x0800
#define K_DOWN   0x0400

#define REG(a)   (*(volatile u8 *)(a))

#define NCLIPS 2
static const char *const clip_file[NCLIPS] = { "fmv200.hxv", "fmv192.hxv" };
static const char *const clip_name[NCLIPS] = { "240 X 200", "240 X 192  HQ" };

#define ROW0   10                         /* the first option's row; the second is 2 below */
#define ARROWX 7
#define NAMEX  10

u16 c_st[NCLIPS];                         /* hx_fmv_info's status at boot: 0 = there */
u16 c_sub[NCLIPS], c_aud[NCLIPS];         /* the tracks each clip was left on */
u16 sel;

/* only the arrow moves: no forced-blank flash on the rest */
static void arrow(void) {
    u16 c;
    REG(0x002100) = 0x80;
    for (c = 0; c < NCLIPS; c++) hx_text_print(ARROWX, ROW0 + c * 2, c == sel ? ">" : " ");
    REG(0x002100) = 0x0F;
}

static void menu(void) {
    u16 c;
    REG(0x002100) = 0x80;
    REG(0x00420C) = 0;
    REG(0x002125) = 0; REG(0x002130) = 0; REG(0x002131) = 0;   /* a clip's window and colour math, off */
    REG(0x00212D) = 0;
    hx_text_init();
    REG(0x002121) = 0;                    /* a black screen: backdrop colour 0 */
    REG(0x002122) = 0; REG(0x002122) = 0;
    REG(0x00210D) = 0; REG(0x00210D) = 0;         /* a clip's scroll, undone */
    REG(0x00210E) = 0xFF; REG(0x00210E) = 0x03;

    hx_text_print(3, 4, "HX-422  FULL MOTION VIDEO");
    for (c = 0; c < NCLIPS; c++) {
        hx_text_print(NAMEX, ROW0 + c * 2, clip_name[c]);
        if (c_st[c]) hx_text_print(NAMEX + 14, ROW0 + c * 2, "MISSING");
    }
    hx_text_print(5, 18, "UP/DOWN   CHOOSE");
    hx_text_print(5, 19, "A         PLAY");
    hx_text_print(5, 21, "WHILE PLAYING:");
    hx_text_print(5, 22, "L/R       SUBTITLES - HQ");
    hx_text_print(5, 23, "UP/DOWN   SOUNDTRACK");
    hx_text_print(5, 24, "SELECT    SUB BOX - HQ");
    hx_text_print(5, 25, "START     MENU");
    hx_text_screen_on();
    arrow();
}

static void play(u16 c) {
    hx_fmv_play(clip_file[c], c_sub[c], c_aud[c]);
    if (hx_fmv_mode == HX_FMV_192HQ) { c_sub[c] = hx_fv2_sub; c_aud[c] = hx_fv2_aud; }   /* where L/R, Up/Down left them */
    else c_aud[c] = hx_fmv_aud;
}

int main(void) {
    u16 c, st;

    REG(0x002100) = 0x80;
    hx_text_init();
    REG(0x002121) = 0;
    REG(0x002122) = 0; REG(0x002122) = 0;
    hx_text_screen_on();
    if (!hx_sig_ok || hx_core_rev < 36) {
        REG(0x002100) = 0x80;
        hx_text_print(3, 12, "NEEDS THE HX-422 CORE 0.36");
        REG(0x002100) = 0x0F;
        for (;;) ;
    }
    hx_apu_init();
    st = hx_audio_init();
    if (st) { REG(0x002100) = 0x80; hx_text_print(3, 12, "NEEDS THE LEAN-AUDIO CORE"); REG(0x002100) = 0x0F; for (;;) ; }

    for (c = 0; c < NCLIPS; c++) {               /* power-on WRAM is $55s, not zeros */
        c_sub[c] = 0; c_aud[c] = 0;
        c_st[c] = hx_fmv_info(clip_file[c]);
    }
    sel = 0;
    menu();
    for (;;) {
        hx_wait_vblank();
        if (hx_pad_new[0] & K_UP)   { sel = sel ? sel - 1 : NCLIPS - 1; arrow(); }
        if (hx_pad_new[0] & K_DOWN) { sel = sel + 1 < NCLIPS ? sel + 1 : 0; arrow(); }
        if ((hx_pad_new[0] & (K_A | K_START)) && !c_st[sel]) {
            play(sel);
            menu();
            do hx_wait_vblank(); while (hx_pad_held[0] & (K_START | K_A));   /* the press that ended it */
        }
    }
    return 0;
}
