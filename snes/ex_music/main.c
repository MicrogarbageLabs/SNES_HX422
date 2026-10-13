/* ============================================================
 *  ex_music -- music through the hxaudio library.
 *
 *  Shows: loading a song's head, playing it with an intro and a loop,
 *  stopping it, its volume, a fade on the master volume, and an asset
 *  load into PSRAM while it plays.
 *
 *    START   play / stop (g3song.wav, 44.1 kHz stereo; loops from 2 s)
 *    UP/DOWN volume
 *    B       fade out / back in (the master volume ramps)
 *    Y       load g4asset.bin (256 KB) into PSRAM at $D0:0000, again and
 *            again while held (SD DMA into PSRAM, as the FMV's records)
 *    X       the same file into the second bus's SRAM at $40000 by SD DMA,
 *            again and again while held (where the FMV ring could live)
 *    A       the staging copier, second bus -> its block-RAM window, 16
 *            copies back to back each frame while held (the FMV's copy;
 *            core rev 0.32)
 *    SELECT  backdrop grey / black: video noise shows best on grey
 *    L       held: the FMV player's blanking and nothing else -- force
 *            blank at line 212, unblank in line 12's hblank, every frame
 *            (is the top-of-picture flicker the display reacting to it?)
 *
 *  UND must stay 00: the ARM tops the ring up through the load.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "hx_audio.h"
#include "hx_audio_hw.h"
#include "build_id.h"

#define K_UP     0x0800
#define K_DOWN   0x0400
#define K_B      0x8000
#define K_Y      0x4000
#define K_START  0x1000
#define K_X      0x0040
#define K_SELECT 0x2000
#define K_A      0x0080
#define K_L      0x0020

#define REG(a)   (*(volatile u8 *)(a))

#define LOOP_FRAME  88200UL               /* 2 s in: where the song loops back to */

u16 vol, faded, loads, load_ms, load_st, loads2, load2_ms, load2_st, grey, copies;

u8 vl_dummy;
static u16 vline(void) {
    u16 lo;
    /* assigned: 816-tcc drops a bare volatile read, and these reads ARE the
     * operation */
    vl_dummy = REG(0x002137);             /* latch ($4201 = $FF) */
    vl_dummy = REG(0x00213F);             /* reset the read flip-flops */
    lo = REG(0x00213D);
    return lo | ((u16)(REG(0x00213D) & 1) << 8);
}

/* the FMV loop's window, alone: 24 lines of forced blank around vblank */
static void blank_band(void) {
    while (vline() != 212) ;
    REG(0x002100) = 0x80;
    while (vline() != 12) ;
    while (REG(0x004212) & 0x40) ;      /* out of any hblank */
    while (!(REG(0x004212) & 0x40)) ;   /* into the next */
    REG(0x002100) = 0x0F;
}

int main(void) {
    u16 st, nw, held, frame, i;
    u32 t0;

    tm_setup();
    if (hx_sig_ok) tm_shadow_on();
    tm_print(1, 1, "EX MUSIC");
    tm_print(10, 1, HX_BUILD);
    tm_screen_on();

    hx_apu_init();
    st = hx_audio_init();
    if (st) { tm_print(1, 3, "NEEDS LEAN CORE 0 30"); for (;;) ; }

    st = hx_music_load("g3song.wav", LOOP_FRAME);
    tm_print(1, 3, st ? "LOAD FAILED          ST" : "READY                ST");
    tm_hex8(24, 3, st);
    if (!st) st = hx_music_play();

    tm_print(1, 5,  "PLAYING");
    tm_print(1, 6,  "VOLUME");
    tm_print(1, 7,  "MASTER");
    tm_print(1, 8,  "UND");
    tm_print(1, 10, "LOADS        MS       ST");
    tm_print(1, 14, "START PLAY STOP");
    tm_print(1, 15, "UP DOWN VOLUME  B FADE");
    tm_print(1, 11, "SRAM");
    tm_print(1, 16, "Y ASSET LOAD  X SRAM LOAD");
    tm_print(1, 12, "COPIES");
    tm_print(1, 17, "SELECT GREY  A COPIER");
    tm_print(1, 18, "L FMV BLANKING");

    vol = 200;
    loads = 0; load_ms = 0; load_st = 0;  /* power-on WRAM is $55s, not zeros */
    loads2 = 0; load2_ms = 0; load2_st = 0; grey = 0; copies = 0;
    frame = 0;
    for (;;) {
        hx_wait_vblank();
        nw = hx_pad_new[0];
        held = hx_pad_held[0];

        if (nw & K_START) {
            if (hx_music_playing()) hx_music_stop();
            else hx_music_play();
        }
        if ((held & K_UP) && vol < 508) { vol += 4; hx_music_volume(vol); }
        if ((held & K_DOWN) && vol > 3) { vol -= 4; hx_music_volume(vol); }
        if (nw & K_B) {
            faded ^= 1;
            hx_master(faded ? 0 : 256);
        }
        if (nw & K_SELECT) {                  /* still in vblank: CGRAM 0 */
            grey ^= 1;
            REG(0x002121) = 0;
            REG(0x002122) = grey ? 0x10 : 0;  /* $4210: mid grey */
            REG(0x002122) = grey ? 0x42 : 0;
        }
        if (held & K_L) {                    /* every frame, until L lets go */
            do blank_band(); while (REG(0x004218) & 0x20);
        }
        if (held & K_A) {                    /* about 9 ms of copier reads */
            REG(0x003C15) = 1;
            for (i = 0; i < 16; i++) {
                REG(0x003C10) = 0; REG(0x003C11) = 0;
                REG(0x003C12) = 4;            /* $40000: starts the copy */
                while (REG(0x003C13) & 1) ;
            }
            REG(0x003C15) = 0;
            copies += 16;
        }
        if (held & K_X) {
            t0 = hx_ticks();
            hx_cmd_wait();
            hx_cmd_path("g4asset.bin");
            HX_BLK(20) = 0;                   /* SD DMA (target 3), not buffered */
            hx_cmd_put32(4, 0UL);
            hx_cmd_put24(8, 0x40000UL);
            hx_cmd_put24(11, 262144UL);
            hx_cmd_submit(HX_OP_LOAD2);
            load2_st = hx_cmd_wait();
            load2_ms = (u16)((hx_ticks() - t0) / 1000UL);
            loads2++;
        }
        if (held & K_Y) {
            t0 = hx_ticks();
            load_st = hx_asset_load("g4asset.bin", 0x100000UL, 262144UL);
            load_ms = (u16)((hx_ticks() - t0) / 1000UL);
            loads++;
        }

        frame++;
        if ((frame & 3) == 0) {
            tm_print(12, 5, hx_music_playing() ? "YES" : "NO ");
            tm_hex16(12, 6, vol);
            tm_print(12, 7, faded ? "FADED" : "FULL ");
            tm_hex8(12, 8, hx_music_underruns());
            tm_hex16(7, 10, loads);
            tm_hex16(15, 10, load_ms);
            tm_hex8(26, 10, load_st);
            tm_hex16(7, 11, loads2);
            tm_hex16(15, 11, load2_ms);
            tm_hex8(26, 11, load2_st);
            tm_hex16(12, 12, copies);
        }
    }
    return 0;
}
