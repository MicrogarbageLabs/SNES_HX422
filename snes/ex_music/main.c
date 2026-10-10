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
 *    Y       load g4asset.bin (256 KB) into PSRAM at $D0:0000
 *
 *  UND must stay 00: the ARM tops the ring up through the load.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "hx_audio.h"
#include "build_id.h"

#define K_UP     0x0800
#define K_DOWN   0x0400
#define K_B      0x8000
#define K_Y      0x4000
#define K_START  0x1000

#define LOOP_FRAME  88200UL               /* 2 s in: where the song loops back to */

u16 vol, faded, loads, load_ms, load_st;

int main(void) {
    u16 st, nw, held, frame;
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
    tm_print(1, 16, "Y ASSET LOAD");

    vol = 200;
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
        if (nw & K_Y) {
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
        }
    }
    return 0;
}
