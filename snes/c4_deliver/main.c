/* ============================================================
 *  hx422_c4 -- C4: the 3D core, step 2 (docs/3d-core.md): the core fills
 *  the player's ring itself. It swaps the 3D core in (fpga_hx422_3d.bi3),
 *  starts its test pattern (hx_fmv_start_core, HX_3D_PATTERN) under the
 *  game's loop with r3dlive.hxv (the layout and a silent soundtrack; the
 *  ARM opens nothing else), lets it play 30 s (START stops it sooner), then
 *  shows the player's counters and swaps back.
 *
 *  The picture: diagonal bands of colour, moving a tile a frame, and along
 *  the top-left 16 tiles the frame number in binary (white 1s), counting.
 *  A picture that freezes, tears or shows garbage means the core's records
 *  or its count are wrong.
 *
 *  Rows: SHOWN (frames flipped; of about 600 in 30 s), SKIP, STALL (no
 *  record in time), LATE, SIPMISS, STALE (windows held past a frame),
 *  LINES (the bursts' most lines). Pass (green, ALL OK): SHOWN 570 or more
 *  and every fault count 0.
 *
 *  Needs: the 3D core (build-fpga -Core3D) and r3dlive.hxv (emu/build.ps1
 *  makes it) beside this ROM.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "hx422_int.h"
#include "hx_audio.h"
#include "hx_internal.h"
#include "hx_fmv.h"
#include "hx_fmv2.h"
#include "build_id.h"

#define REG(a)        (*(volatile u8 *)(a))
#define REG_HVBJOY    REG(0x004212)
#define K_START       0x1000

static void text_screen(void) {          /* the player's PPU setup, undone, and the text back */
    REG(0x002100) = 0x80;
    REG(0x00420C) = 0;
    REG(0x002123) = 0; REG(0x002124) = 0; REG(0x002125) = 0;
    REG(0x00212E) = 0; REG(0x00212F) = 0;
    REG(0x002130) = 0; REG(0x002131) = 0; REG(0x00212D) = 0;
    hx_text_init();
    REG(0x002121) = 0;
    REG(0x002122) = 0; REG(0x002122) = 0;
    REG(0x00210D) = 0; REG(0x00210D) = 0;
    REG(0x00210E) = 0xFF; REG(0x00210E) = 0x03;
    REG(0x002111) = 0; REG(0x002111) = 0;
    REG(0x002112) = 0xFF; REG(0x002112) = 0x03;
}

static void backdrop(u16 c) {
    while (REG_HVBJOY & 0x80) ;
    while (!(REG_HVBJOY & 0x80)) ;
    REG(0x002121) = 0;
    REG(0x002122) = (u8)c;
    REG(0x002122) = (u8)(c >> 8);
}

static void stop_here(const char *a, u16 st) {
    REG(0x002100) = 0x80;
    hx_text_print(3, 12, a);
    hx_text_hex16(3, 14, st);
    REG(0x002100) = 0x0F;
    for (;;) ;
}

int main(void) {
    u16 st, ms, t, ok;

    REG(0x002100) = 0x80;
    hx_text_init();
    hx_text_print(3, 3, "HX422 C4 THE CORE DELIVERS");
    hx_text_print(3, 5, "LOADING THE 3D CORE");
    hx_text_screen_on();
    if (!hx_sig_ok || hx_core_rev < 60) stop_here("NEEDS THE HX-422 CORE 0.60", hx_core_rev);
    hx_apu_init();
    st = hx_core_swap("fpga_hx422_3d.bi3", &ms);
    if (st) stop_here("NO 3D CORE", st);
    REG(0x003C72) = 5;                   /* a fresh core: the SRAM's access length is the game's */
    st = hx_audio_init();
    if (st) stop_here("NO AUDIO ENGINE", st);

    st = hx_fmv_start_core("r3dlive.hxv", HX_3D_PATTERN);
    if (st) { text_screen(); hx_text_screen_on(); stop_here("COULDN'T START: R3DLIVE.HXV?", st); }
    for (t = 0; t < 1800 && hx_fmv_running(); t++) {
        hx_wait_vblank();
        if (hx_pad_new[0] & K_START) break;
    }
    hx_fmv_stop();

    text_screen();
    hx_text_print(3, 2, "HX422 C4 THE CORE DELIVERS");
    hx_text_print(21, 3, HX_BUILD);
    hx_text_print(3, 5, "SECONDS"); hx_text_dec2(12, 5, t / 60);
    hx_text_print(3, 7, "SHOWN");   hx_text_hex16(12, 7, hx_fv2_shown);
    hx_text_print(3, 8, "SKIP");    hx_text_hex16(12, 8, hx_fv2_skipped);
    hx_text_print(3, 9, "STALL");   hx_text_hex16(12, 9, hx_fv2_stalls);
    hx_text_print(3, 10, "LATE");   hx_text_hex16(12, 10, hx_fv2_late);
    hx_text_print(3, 11, "SIPMISS"); hx_text_hex16(12, 11, hx_fv2_sipmiss);
    hx_text_print(3, 12, "STALE");  hx_text_hex16(12, 12, hx_fv2_stale);
    hx_text_print(3, 14, "LINES V1"); hx_text_dec2(12, 14, hx_fv2_vmax[0]);
    hx_text_print(15, 14, "V2"); hx_text_dec2(18, 14, hx_fv2_vmax[1]);
    hx_text_print(21, 14, "V0"); hx_text_dec2(24, 14, hx_fv2_vmax[2]);
    ok = t >= 1800 && hx_fv2_shown >= 570 && !hx_fv2_stalls && !hx_fv2_late && !hx_fv2_sipmiss && !hx_fv2_stale;
    hx_text_print(3, 17, ok ? "ALL OK" : (t < 1800 ? "STOPPED EARLY" : "FAILS"));
    hx_text_screen_on();

    st = hx_core_swap("", &ms);          /* back to the game's own core */
    REG(0x002100) = 0x0F;
    hx_text_print(3, 19, st ? "BACK TO 2D: NO" : "BACK TO 2D: OK");
    backdrop(ok && !st ? 0x03E0 : 0x001F);
    for (;;) hx_wait_vblank();
    return 0;
}
