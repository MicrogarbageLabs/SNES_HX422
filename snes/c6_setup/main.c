/* ============================================================
 *  hx422_c6 -- C6: the 3D core, step 3b (docs/3d-core.md): the setup on the
 *  cart. It swaps the 3D core in, loads a scene (r3dvert.vt2: a frame of the
 *  model's triangles in camera space, as its triangle() takes them) onto the
 *  second bus, and the core renders it into the player's ring every frame
 *  (hx_fmv_start_core, HX_3D_SCENE): the near-plane clip, the projection,
 *  the setup, then raster, Z, shading, dither, encode, all in the FPGA. It
 *  plays 30 s (START stops it sooner), then shows the player's counters and
 *  the core's frame times, and swaps back.
 *
 *  The picture: the airship over the sea and the hills, still (the scene
 *  doesn't move; each frame is rendered again), C5's scene. It must look as
 *  the model draws it (build\sd\hx422\r3dvert.png). Garbage, holes, missing
 *  or stray triangles, or a picture that differs from frame to frame mean
 *  the setup is wrong.
 *
 *  Rows: SHOWN (of about 600), SKIP, STALL, LATE, SIPMISS, STALE as C4;
 *  RENDER MS: the core's last and longest frame, from start to the record
 *  written (it must stay under 50). Pass (ALL OK): SHOWN 570 or more, every
 *  fault 0.
 *
 *  Needs: the 3D core of step 3b (build-fpga -Core3D), r3dlive.hxv and
 *  r3dvert.vt2 beside this ROM (emu\build.ps1 makes both).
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
    u16 st, ms, t, ok, tl, tm;

    REG(0x002100) = 0x80;
    hx_text_init();
    hx_text_print(3, 3, "HX422 C6 THE CORE SETS UP");
    hx_text_print(3, 5, "LOADING THE 3D CORE");
    hx_text_screen_on();
    if (!hx_sig_ok || hx_core_rev < 60) stop_here("NEEDS THE HX-422 CORE 0.60", hx_core_rev);
    hx_apu_init();
    st = hx_core_swap("fpga_hx422_3d.bi3", &ms);
    if (st) stop_here("NO 3D CORE", st);
    REG(0x003C72) = 5;                   /* a fresh core: the SRAM's access length is the game's */
    st = hx_audio_init();
    if (st) stop_here("NO AUDIO ENGINE", st);

    /* the scene above the 3-record ring ($44800 on; the start touches only the ring, the music
       ring below it and the core's registers), then the start */
    st = hx_3d_scene_load("r3dvert.vt2", HX_3D_FREE);
    if (st) stop_here("NO SCENE: R3DVERT.VT2?", st);
    st = hx_fmv_start_core("r3dlive.hxv", HX_3D_SCENE);
    if (st) { text_screen(); hx_text_screen_on(); stop_here("COULDN'T START: R3DLIVE.HXV?", st); }
    for (t = 0; t < 1800 && hx_fmv_running(); t++) {
        hx_wait_vblank();
        if (hx_pad_new[0] & K_START) break;
    }
    tl = REG(0x3269F0) | (u16)REG(0x3269F1) << 8;   /* the core's frame times, 1024 clocks a unit */
    tm = REG(0x3269F2) | (u16)REG(0x3269F3) << 8;
    hx_fmv_stop();

    text_screen();
    hx_text_print(3, 2, "HX422 C6 THE CORE SETS UP");
    hx_text_print(21, 3, HX_BUILD);
    hx_text_print(3, 5, "SECONDS"); hx_text_dec2(12, 5, t / 60);
    hx_text_print(3, 7, "SHOWN");   hx_text_hex16(12, 7, hx_fv2_shown);
    hx_text_print(3, 8, "SKIP");    hx_text_hex16(12, 8, hx_fv2_skipped);
    hx_text_print(3, 9, "STALL");   hx_text_hex16(12, 9, hx_fv2_stalls);
    hx_text_print(3, 10, "LATE");   hx_text_hex16(12, 10, hx_fv2_late);
    hx_text_print(3, 11, "SIPMISS"); hx_text_hex16(12, 11, hx_fv2_sipmiss);
    hx_text_print(3, 12, "STALE");  hx_text_hex16(12, 12, hx_fv2_stale);
    hx_text_print(3, 14, "RENDER MS"); hx_text_dec2(13, 14, tl / 94);   /* 1024 / 96 MHz: 1/93.75 ms */
    hx_text_print(16, 14, "MAX");   hx_text_dec2(20, 14, tm / 94);
    hx_text_print(3, 15, "UNITS");  hx_text_hex16(12, 15, tl); hx_text_hex16(17, 15, tm);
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
