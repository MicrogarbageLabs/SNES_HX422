/* ============================================================
 *  hx422_c7 -- C7: the 3D core, the demo's step 1 (docs/3d-core.md, "The
 *  demo on the cart"): the current look on the cart, still scenes. It swaps
 *  the 3D core in, loads a scene (r3dlook0.vf2 ... r3dlook5.vf2: R3F2, a
 *  frame of the model's triangles in camera space with the frame's colour
 *  tables) onto the second bus, and the core renders it into the player's
 *  ring every frame (hx_fmv_start_core, HX_3D_SCENE): the clip, the
 *  projection, the setup, the raster, Z, the colour families' resolve, the
 *  dither and the encode, all in the FPGA.
 *
 *  A or RIGHT: the next scene; LEFT: the one before; START: stop, and the
 *  player's counters and the core's frame times, then back to the 2D core.
 *
 *  The pictures must look as the model draws them (build\sd\hx422\
 *  r3dlook0.png ...): the mesh's ground in the families' colours, the
 *  dithered sky, the cliffs, the roofs, the lava. No sun, moon or stars, no
 *  flow patterns, the trees and clouds as triangles: those come later.
 *  Garbage, holes, wrong colours, or a picture that differs from frame to
 *  frame mean the core is wrong.
 *
 *  Rows at the end: SHOWN, SKIP, STALL, LATE, SIPMISS, STALE as C4, for the
 *  last scene; RENDER MS: the core's last frame and its longest since the
 *  swap, from start to the record written. Over 50 the picture still
 *  shows, at fewer frames a second.
 *
 *  Needs: the 3D core of this step (build-fpga -Core3D), r3dlive.hxv (a
 *  families clip) and r3dlook0.vf2 ... beside this ROM (emu\build.ps1 makes
 *  them).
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
#define NSCENE        6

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

/* scene n onto the bus, above the ring (each name a constant: a path built at run time loses its bank) */
static u16 scene_load(u16 n) {
    switch (n) {
    case 0:  return hx_3d_scene_load("r3dlook0.vf2", HX_3D_FREE);
    case 1:  return hx_3d_scene_load("r3dlook1.vf2", HX_3D_FREE);
    case 2:  return hx_3d_scene_load("r3dlook2.vf2", HX_3D_FREE);
    case 3:  return hx_3d_scene_load("r3dlook3.vf2", HX_3D_FREE);
    case 4:  return hx_3d_scene_load("r3dlook4.vf2", HX_3D_FREE);
    default: return hx_3d_scene_load("r3dlook5.vf2", HX_3D_FREE);
    }
}

int main(void) {
    u16 st, ms, n, go, tl, tm, shown;

    REG(0x002100) = 0x80;
    hx_text_init();
    hx_text_print(3, 3, "HX422 C7 THE CURRENT LOOK");
    hx_text_print(3, 5, "LOADING THE 3D CORE");
    hx_text_screen_on();
    if (!hx_sig_ok || hx_core_rev < 60) stop_here("NEEDS THE HX-422 CORE 0.60", hx_core_rev);
    hx_apu_init();
    st = hx_core_swap("fpga_hx422_3d.bi3", &ms);
    if (st) stop_here("NO 3D CORE", st);
    REG(0x003C72) = 5;                   /* a fresh core: the SRAM's access length is the game's */
    st = hx_audio_init();
    if (st) stop_here("NO AUDIO ENGINE", st);

    n = 0; shown = 0; tl = 0; tm = 0;
    for (;;) {
        /* the scene above the 3-record ring ($44800 on), then the start */
        st = scene_load(n);
        if (st && n) { n = 0; st = scene_load(0); }      /* past the last one there: the first again */
        if (st) { text_screen(); hx_text_screen_on(); stop_here("NO SCENE: R3DLOOK0.VF2?", st); }
        st = hx_fmv_start_core("r3dlive.hxv", HX_3D_SCENE);
        if (st) { text_screen(); hx_text_screen_on(); stop_here("COULDN'T START: R3DLIVE.HXV?", st); }
        go = 0;
        while (!go && hx_fmv_running()) {
            hx_wait_vblank();
            if (hx_pad_new[0] & HX_PAD_START) go = 1;
            else if (hx_pad_new[0] & (HX_PAD_A | HX_PAD_RIGHT)) go = 2;
            else if (hx_pad_new[0] & HX_PAD_LEFT) go = 3;
        }
        tl = REG(0x3269F0) | (u16)REG(0x3269F1) << 8;   /* the core's frame times, 1024 clocks a unit */
        tm = REG(0x3269F2) | (u16)REG(0x3269F3) << 8;
        hx_fmv_stop();
        shown = hx_fv2_shown;
        if (go == 2) n = n + 1 < NSCENE ? n + 1 : 0;
        else if (go == 3) n = n ? n - 1 : NSCENE - 1;
        else break;
    }

    text_screen();
    hx_text_print(3, 2, "HX422 C7 THE CURRENT LOOK");
    hx_text_print(21, 3, HX_BUILD);
    hx_text_print(3, 5, "SCENE");   hx_text_dec2(12, 5, n);
    hx_text_print(3, 7, "SHOWN");   hx_text_hex16(12, 7, shown);
    hx_text_print(3, 8, "SKIP");    hx_text_hex16(12, 8, hx_fv2_skipped);
    hx_text_print(3, 9, "STALL");   hx_text_hex16(12, 9, hx_fv2_stalls);
    hx_text_print(3, 10, "LATE");   hx_text_hex16(12, 10, hx_fv2_late);
    hx_text_print(3, 11, "SIPMISS"); hx_text_hex16(12, 11, hx_fv2_sipmiss);
    hx_text_print(3, 12, "STALE");  hx_text_hex16(12, 12, hx_fv2_stale);
    hx_text_print(3, 14, "RENDER MS"); hx_text_dec2(13, 14, tl / 94);   /* 1024 / 96 MHz: 1/93.75 ms */
    hx_text_print(16, 14, "MAX");   hx_text_dec2(20, 14, tm / 94);
    hx_text_print(3, 15, "UNITS");  hx_text_hex16(12, 15, tl); hx_text_hex16(17, 15, tm);
    hx_text_screen_on();

    st = hx_core_swap("", &ms);          /* back to the game's own core */
    REG(0x002100) = 0x0F;
    hx_text_print(3, 17, st ? "BACK TO 2D: NO" : "BACK TO 2D: OK");
    backdrop(st ? 0x001F : 0x03E0);
    for (;;) hx_wait_vblank();
    return 0;
}
