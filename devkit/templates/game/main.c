/* ============================================================
 *  game -- the shape of an HX-422 game: boot, a title, play, pause, and
 *  the frame loop, with sound the way a game uses it.
 *
 *    .\devkit\new-project.ps1 mygame -From game
 *    .\devkit\build.ps1 projects\mygame
 *
 *    boot        the APU and the mixer; the sounds, loaded once into
 *                handles (a handle is a record in the FPGA: playing one is
 *                a single store, HX_SFX_PLAY)
 *    title       START begins
 *    play        the d-pad moves the player. A hum follows it: steered
 *                every frame, panned with x, pitched with y (HX_STEER).
 *                A blips, B zaps from where the player stands
 *    pause       START: the hum stops, the music turns down, the screen
 *                dims
 *    vblank      vblank.asm, yours to change: the game writes shadows
 *                (vb_*) during its frame, game_vblank puts them in the PPU
 *                (brightness, BG1 scroll: B shakes the screen)
 *    the frame   wait for the vblank, hx_frame_begin, input, the game,
 *                drawing
 *
 *  The sounds are in assets\ (copied next to the ROM by build.ps1);
 *  replace them with your own WAVs: 16-bit or 8-bit PCM, or IMA ADPCM,
 *  mono, any rate. Music is optional: put a 16-bit PCM WAV (44.1 kHz
 *  stereo is the plan) in assets\ as music.wav and it plays, looping.
 *
 *  816-tcc notes worth knowing from the start: globals are much faster
 *  than locals, a 32-bit multiply or a shift by more than 4 is a slow
 *  library call or loop, and array[i] costs ~20 us -- plain variables in
 *  the frame loop, arrays at load time.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "hx_audio.h"
#include "build_id.h"

/* vblank.asm: the game's own vblank work, and the shadows it applies */
void game_vblank(void);
extern u8 vb_inidisp;
extern u16 vb_bg1_hofs, vb_bg1_vofs;

#define K_B      0x8000
#define K_Y      0x4000
#define K_SELECT 0x2000
#define K_START  0x1000
#define K_UP     0x0800
#define K_DOWN   0x0400
#define K_LEFT   0x0200
#define K_RIGHT  0x0100
#define K_A      0x0080
#define K_X      0x0040
#define K_L      0x0020
#define K_R      0x0010

/* ---- the sounds: one handle each (0-15) ---- */
#define H_JINGLE 0
#define H_HUM    1              /* loops until stopped */
#define H_BLIP   2
#define H_ZAP    3

/* ---- the field, in text cells ---- */
#define FIELD_X0 1
#define FIELD_X1 30
#define FIELD_Y0 8
#define FIELD_Y1 19

enum { S_TITLE, S_PLAY, S_PAUSE };

hx_sfx snd_jingle, snd_hum, snd_blip, snd_zap;
u16 state, st, nw, held, music;
u16 px, py, opx, opy, hum_voice, shake;
s16 pan;

static void fail(const char *what, u16 code) {
    tm_print(1, 3, what);
    tm_print(1, 4, "STATUS");
    tm_hex8(8, 4, code);
    for (;;) hx_wait_vblank();
}

/* ---- boot: once ---- */

static void boot(void) {
    hx_apu_init();              /* the console's own sound off: the cart's audio is mixed in */
    st = hx_audio_init();
    if (st) fail("AUDIO INIT FAILED", st);
    st = hx_sfx_load("jingle.wav", &snd_jingle);
    if (st) fail("JINGLE.WAV FAILED", st);
    st = hx_sfx_load("hum.wav", &snd_hum);
    if (st) fail("HUM.WAV FAILED", st);
    st = hx_sfx_load("blip.wav", &snd_blip);
    if (st) fail("BLIP.WAV FAILED", st);
    st = hx_sfx_load("zap.wav", &snd_zap);
    if (st) fail("ZAP.WAV FAILED", st);
    /* handle, sound, volume (0-511, 256 as recorded), pan (-128..127) */
    hx_sfx_set(H_JINGLE, &snd_jingle, 256, 0);
    hx_sfx_set_loop(H_HUM, &snd_hum, 160, 0, 3333UL, 0UL, HX_SFX_FOREVER);   /* loops from frame 3333 to the end */
    hx_sfx_set(H_BLIP, &snd_blip, 220, 0);
    hx_sfx_set(H_ZAP, &snd_zap, 256, 0);

    /* music: optional */
    st = hx_music_load("music.wav", 0UL);     /* loops back to frame 0 */
    music = (u16)(st == HX_OK);
    if (music) hx_music_play();
}

/* ---- the states ---- */

static void title_enter(void) {
    state = S_TITLE;
    tm_print(1, 5, "PRESS START          ");
}

static void play_enter(void) {
    state = S_PLAY;
    tm_print(1, 5, "A BLIP  B ZAP  START PAUSE");
    hum_voice = HX_SFX_PLAY_V(H_HUM);   /* the play, and the voice it got: what HX_STEER steers */
    if (music) hx_music_volume(256);
    vb_inidisp = 0x0F;          /* full brightness, at the next vblank */
}

static void pause_enter(void) {
    state = S_PAUSE;
    tm_print(1, 5, "PAUSED - START RESUMES    ");
    HX_SFX_STOP(H_HUM);
    hum_voice = HX_NO_VOICE;
    if (music) hx_music_volume(96);
    vb_inidisp = 0x07;          /* dimmed */
}

static void play_frame(void) {
    if (hx_frames & 3) held = 0;              /* the d-pad moves every 4th frame */
    if ((held & K_LEFT) && px > FIELD_X0) px--;
    if ((held & K_RIGHT) && px < FIELD_X1) px++;
    if ((held & K_UP) && py > FIELD_Y0) py--;
    if ((held & K_DOWN) && py < FIELD_Y1) py++;
    pan = (s16)(((s16)px - 15) * 8);          /* -112 .. 120 */

    /* the hum follows the player: higher toward the top */
    if (hum_voice != HX_NO_VOICE)
        HX_STEER(hum_voice, H_HUM, 160, pan, HX_SEMITONE(FIELD_Y1 - py));

    if (nw & K_A) HX_SFX_PLAY(H_BLIP);
    if (nw & K_B) { HX_SFX_PAN(pan); HX_SFX_PLAY(H_ZAP); shake = 12; }   /* the pan: this play only */
    if (shake) {                /* a screen shake: vblank.asm applies it */
        shake--;
        vb_bg1_hofs = (shake & 2) ? 2 : 0xFFFE;
        if (!shake) vb_bg1_hofs = 0;
    }
}

/* ---- the frame loop ---- */

int main(void) {
    tm_setup();
    if (hx_sig_ok) tm_shadow_on();
    tm_print(1, 1, "HX-422 GAME");
    tm_print(24, 1, HX_BUILD);
    tm_screen_on();
    if (!hx_sig_ok) fail("NO HX-422 CORE", 0);
    vb_inidisp = 0x0F;          /* the shadows first, then the callback */
    vb_bg1_hofs = 0;
    vb_bg1_vofs = 0;
    hx_nmi_set(game_vblank);

    boot();
    tm_print(1, 3, music ? "MUSIC.WAV PLAYING" : "NO MUSIC.WAV");
    tm_print(1, 22, "LAG");
    px = 15; py = 14; opx = px; opy = py;
    hum_voice = HX_NO_VOICE;
    title_enter();

    for (;;) {
        hx_wait_vblank();       /* the frame starts */
        hx_frame_begin();       /* queued copies and APU ports (hx_frame.h) */
        held = hx_pad_held[0];
        nw = hx_pad_new[0];

        switch (state) {
        case S_TITLE:
            if (nw & K_START) { HX_SFX_PLAY(H_JINGLE); play_enter(); }
            break;
        case S_PLAY:
            if (nw & K_START) pause_enter();
            else play_frame();
            break;
        default:
            if (nw & K_START) play_enter();
            break;
        }

        /* drawing */
        if (px != opx || py != opy) { tm_print(opx, opy, " "); opx = px; opy = py; }
        if (state != S_TITLE) tm_print(px, py, ">");
        tm_hex16(5, 22, hx_lag_frames);
        /* with actors (hx422.h, docs/actor-engine.md): hx_frame_end() here, after the logic */
    }
    return 0;
}
