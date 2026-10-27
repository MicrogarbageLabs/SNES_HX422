/* ============================================================
 *  ex_sfx -- sound effects through the hxaudio library.
 *
 *  Shows: loading WAVs into the SFX bank, playing them on pool voices
 *  with volume and pan, a looping effect with a pitch bend, stopping a
 *  voice, and a scene's sounds dropped with a bank mark.
 *
 *    A       chime (g2bone.wav, IMA 22 kHz) at the current pan
 *    B       zap   (g2b8k.wav,  IMA 8 kHz)
 *    Y       blip  (g2bpcm8.wav, 8-bit 11 kHz)
 *    LEFT/RIGHT  hold: pan
 *    X       a looping hum (g2bloop.wav from frame 3,333) on/off
 *    L / R   hold, while it hums: bend it down / up
 *    SELECT  load or drop the "scene" sounds (a second chime, an octave up)
 *    START   the scene chime
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "hx_audio.h"
#include "hx_internal.h"
#include "build_id.h"

#define K_RIGHT  0x0100
#define K_LEFT   0x0200
#define K_A      0x0080
#define K_X      0x0040
#define K_L      0x0020
#define K_R      0x0010
#define K_B      0x8000
#define K_Y      0x4000
#define K_SELECT 0x2000
#define K_START  0x1000

hx_sfx chime, zap, blip, hum, scene_chime;
u32 scene_mark, hum_step;
u16 scene_loaded, hum_voice, last_voice, last_status;
s16 pan;

static void show_status(u16 st) {
    last_status = st;
    hx_text_hex8(26, 3, st);
}

static void scene_toggle(void) {
    if (scene_loaded) {
        hx_bank_release(scene_mark);       /* everything since the mark goes */
        scene_loaded = 0;
        return;
    }
    scene_mark = hx_bank_mark();
    show_status(hx_sfx_load("g2bone.wav", &scene_chime));
    scene_chime.step += scene_chime.step;  /* this scene's chime: an octave up */
    scene_loaded = (last_status == HX_OK);
}

int main(void) {
    u16 st, nw, held, frame;

    hx_text_init();
    if (hx_sig_ok) hx_text_shadow_on();
    hx_text_print(1, 1, "EX SFX");
    hx_text_print(10, 1, HX_BUILD);
    hx_text_screen_on();

    hx_apu_init();                          /* unmutes the console's audio */
    st = hx_audio_init();
    if (st) { hx_text_print(1, 3, "NEEDS LEAN CORE 0 30"); for (;;) ; }

    /* the sounds every scene uses: loaded first, below any mark */
    st  = hx_sfx_load("g2bone.wav", &chime);
    st |= hx_sfx_load("g2b8k.wav", &zap);
    st |= hx_sfx_load("g2bpcm8.wav", &blip);
    st |= hx_sfx_load("g2bloop.wav", &hum);
    hx_text_print(1, 3, st ? "LOAD FAILED          ST" : "READY                ST");
    show_status(st);

    hx_text_print(1, 5,  "PAN");
    hx_text_print(1, 6,  "VOICE");
    hx_text_print(1, 7,  "ACTIVE");
    hx_text_print(1, 8,  "BANK FREE");
    hx_text_print(1, 9,  "SCENE");
    hx_text_print(1, 10, "HUM STEP");
    hx_text_print(1, 11, "OVERRUNS");
    hx_text_print(1, 14, "A CHIME  B ZAP  Y BLIP");
    hx_text_print(1, 15, "LEFT RIGHT PAN");
    hx_text_print(1, 16, "X HUM  L R BEND");
    hx_text_print(1, 17, "SELECT SCENE  START ITS CHIME");

    hum_voice = HX_NO_VOICE;
    frame = 0;
    for (;;) {
        hx_wait_vblank();
        nw = hx_pad_new[0];
        held = hx_pad_held[0];

        if ((held & K_LEFT) && pan > -124) pan -= 4;
        if ((held & K_RIGHT) && pan < 123) pan += 4;

        if (nw & K_A) last_voice = hx_sfx_play(&chime, 256, pan);
        if (nw & K_B) last_voice = hx_sfx_play(&zap, 256, pan);
        if (nw & K_Y) last_voice = hx_sfx_play(&blip, 220, pan);
        if ((nw & K_START) && scene_loaded) last_voice = hx_sfx_play(&scene_chime, 256, pan);

        if (nw & K_X) {
            if (hum_voice == HX_NO_VOICE) {
                hum_step = hum.step;
                hum_voice = hx_sfx_loop(&hum, 3333UL, 200, 0);
            } else {
                hx_voice_stop(hum_voice);
                hum_voice = HX_NO_VOICE;
            }
        }
        if (hum_voice != HX_NO_VOICE && (held & (K_L | K_R))) {
            if ((held & K_R) && hum_step < 120000UL) hum_step += hum_step >> 6;
            if ((held & K_L) && hum_step > 4000UL)   hum_step -= hum_step >> 6;
            hx_voice_pitch(hum_voice, hum_step);
        }
        if (hum_voice != HX_NO_VOICE) hx_voice_mix(hum_voice, 200, pan);

        if (nw & K_SELECT) scene_toggle();

        frame++;
        if ((frame & 3) == 0) {
            hx_text_print(12, 5, pan < 0 ? "LEFT " : pan > 0 ? "RIGHT" : "     ");
            hx_text_hex8(18, 5, (u16)(pan < 0 ? -pan : pan));
            if (last_voice == HX_NO_VOICE) hx_text_print(12, 6, "NONE");
            else { hx_text_print(12, 6, "    "); hx_text_hex8(12, 6, last_voice); }
            hx_text_hex16(12, 7, hx_voices_active());
            {
                u32 f = hx_bank_free();
                hx_text_hex8(12, 8, (u16)(f >> 16));
                hx_text_hex16(14, 8, (u16)f);
            }
            hx_text_print(12, 9, scene_loaded ? "LOADED " : "DROPPED");
            hx_text_hex8(12, 10, (u16)(hum_step >> 16));
            hx_text_hex16(14, 10, (u16)hum_step);
            hx_text_hex8(12, 11, hx_mixer_overruns());
        }
    }
    return 0;
}
