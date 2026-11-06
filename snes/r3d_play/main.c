/* ============================================================
 *  r3d_play -- the 3D core's picture on the cart before the core exists
 *  (docs/3d-core.md, build order step 2).
 *
 *  r3d.hxv, from the ROM's folder, is the reference model's circling
 *  flight (fpga/hx422_3d/ref/r3d_ref.c fly, packed by tools/r3d_hxv.c).
 *  It plays through the 192hq FMV player, whose run table carries the 3D
 *  layout as data: the one static tilemap, the char bases flipped between
 *  even (slots 0-719) and odd (512-1231) frames, BG3 through the siphon,
 *  BG1 in two vblanks, the shared slots and the palette in the flip window.
 *  So this proves the layout, the bandwidth and the tear-free flip at
 *  20 fps on the hardware, with the frames the core will make.
 *
 *  It loops. After each pass the player's counters show for two seconds:
 *  SHOWN should be the clip's frames, and SKIP, STALL, LATE and SIPMISS 0;
 *  LINES are the most lines each vblank burst took (under 69 fits).
 *  START during the flight ends it and stays on the counters; A plays
 *  again.
 *
 *  Needs core rev 0.36+ and firmware with op 16.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "hx_audio.h"
#include "hx_internal.h"
#include "hx_fmv.h"
#include "hx_fmv2.h"

#define K_A      0x0080
#define K_START  0x1000

#define REG(a)   (*(volatile u8 *)(a))

static const char clip[] = "r3d.hxv";
u16 passes;

static void text_screen(void) {
    REG(0x002100) = 0x80;
    REG(0x00420C) = 0;
    REG(0x002123) = 0; REG(0x002124) = 0; REG(0x002125) = 0;
    REG(0x00212E) = 0; REG(0x00212F) = 0;
    REG(0x002130) = 0; REG(0x002131) = 0; REG(0x00212D) = 0;
    hx_text_init();
    REG(0x002121) = 0;                    /* black: backdrop colour 0 */
    REG(0x002122) = 0; REG(0x002122) = 0;
    REG(0x00210D) = 0; REG(0x00210D) = 0;         /* the clip's scroll, undone */
    REG(0x00210E) = 0xFF; REG(0x00210E) = 0x03;
    REG(0x002111) = 0; REG(0x002111) = 0;
    REG(0x002112) = 0xFF; REG(0x002112) = 0x03;
}

static void stop_here(const char *a, const char *b) {
    REG(0x002100) = 0x80;
    hx_text_print(3, 12, a);
    if (b) hx_text_print(3, 14, b);
    REG(0x002100) = 0x0F;
    for (;;) ;
}

static void counters(u16 st) {
    text_screen();
    hx_text_print(3, 3, "HX-422  3D FLIGHT");
    hx_text_print(3, 5, "PASS"); hx_text_hex16(12, 5, passes);
    hx_text_print(3, 7, "STATUS"); hx_text_hex16(12, 7, st);
    hx_text_print(3, 8, "SHOWN"); hx_text_hex16(12, 8, hx_fv2_shown);
    hx_text_print(17, 8, "OF"); hx_text_hex16(20, 8, hx_fv2_frames);
    hx_text_print(3, 9, "SKIP"); hx_text_hex16(12, 9, hx_fv2_skipped);
    hx_text_print(3, 10, "STALL"); hx_text_hex16(12, 10, hx_fv2_stalls);
    hx_text_print(3, 11, "LATE"); hx_text_hex16(12, 11, hx_fv2_late);
    hx_text_print(3, 12, "SIPMISS"); hx_text_hex16(12, 12, hx_fv2_sipmiss);
    hx_text_print(3, 13, "WAITS"); hx_text_hex16(12, 13, hx_fv2_waits);
    hx_text_print(3, 15, "LINES V1"); hx_text_dec2(12, 15, hx_fv2_vmax[0]);
    hx_text_print(15, 15, "V2"); hx_text_dec2(18, 15, hx_fv2_vmax[1]);
    hx_text_print(21, 15, "V0"); hx_text_dec2(24, 15, hx_fv2_vmax[2]);
    if (st == HX_OK && hx_fv2_shown == hx_fv2_frames && !hx_fv2_skipped && !hx_fv2_stalls
        && !hx_fv2_late && !hx_fv2_sipmiss)
        hx_text_print(3, 17, "CLEAN");
    else if (!hx_fv2_quit)
        hx_text_print(3, 17, "NOT CLEAN");
    hx_text_print(3, 20, hx_fv2_quit ? "A  FLY AGAIN" : "LOOPING  START  STOP");
    hx_text_screen_on();
}

int main(void) {
    u16 st, t;

    REG(0x002100) = 0x80;
    hx_text_init();
    REG(0x002121) = 0;
    REG(0x002122) = 0; REG(0x002122) = 0;
    hx_text_screen_on();
    if (!hx_sig_ok || hx_core_rev < 36) stop_here("NEEDS THE HX-422 CORE 0.36", 0);
    hx_apu_init();
    st = hx_audio_init();
    if (st) stop_here("NEEDS THE LEAN-AUDIO CORE", 0);
    if (hx_fmv_info(clip)) stop_here("R3D.HXV MISSING", "TOOLS R3D_HXV.C MAKES IT");

    passes = 0;
    for (;;) {
        st = hx_fmv_play(clip, HX_FMV_SUBS_OFF, 0);
        passes++;
        counters(st);
        if (hx_fv2_quit || st) {
            do hx_wait_vblank(); while (hx_pad_held[0] & K_START);
            do hx_wait_vblank(); while (!(hx_pad_new[0] & K_A));
            continue;
        }
        for (t = 0; t < 120; t++) {          /* two seconds, START holds it */
            hx_wait_vblank();
            if (hx_pad_new[0] & K_START) {
                hx_fv2_quit = 1;
                hx_text_print(3, 20, "A  FLY AGAIN          ");
                do hx_wait_vblank(); while (!(hx_pad_new[0] & K_A));
                break;
            }
        }
    }
    return 0;
}
