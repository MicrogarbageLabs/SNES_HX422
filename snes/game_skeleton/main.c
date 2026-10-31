/* ============================================================
 *  game_skeleton -- the shape of a game on the HX-422 with hxaudio.
 *  Copy this directory (and its hdr.asm) to start one.
 *
 *    boot         the APU and the mixer; the sounds every scene uses
 *    scene_enter  drops the last scene's sounds (a bank mark), loads this
 *                 one's, and its graphics into PSRAM -- with the music
 *                 playing on through the loads
 *    dialogue     each line is a span of a voice file: prepared while the
 *                 text box opens, played on the cue, stopped at its end
 *    frame loop   input, game, then the audio's once-a-frame update
 *
 *  Here: two scenes (SELECT), a dialogue of four lines (A), a sound
 *  effect (B). The music is g3song.wav; the lines are spans of
 *  g4voice.wav, four syllables each; the "graphics" are g4asset.bin.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "hx_audio.h"
#include "hx_internal.h"
#include "build_id.h"

#define K_A      0x0080
#define K_B      0x8000
#define K_SELECT 0x2000

/* ---- the game's data ---- */

typedef struct {
    const char *path;
    u32 from;                   /* the line's first frame in the file */
    u32 to;                     /* and the frame after its last */
} line_def;

#define LINES 4

hx_sfx sfx_confirm;             /* every scene */
hx_sfx sfx_scene;               /* this scene's */
u32 scene_mark;
u16 scene, line_n, line_out;
line_def lines[LINES];          /* filled at boot: a static pointer loses its bank */

/* ---- boot: once ---- */

static u16 boot(void) {
    u16 st, i;
    hx_apu_init();
    st = hx_audio_init();
    if (st) return st;
    st = hx_sfx_load("g2bpcm8.wav", &sfx_confirm);  /* below every scene's mark */
    if (st) return st;
    for (i = 0; i < LINES; i++) {
        u32 from = 0;
        u16 j;
        for (j = 0; j < i * 4; j++) from += 5513UL;
        lines[i].path = "g4voice.wav";
        lines[i].from = from;
        lines[i].to = from + 4UL * 5513UL - 2205UL;   /* the last syllable's end */
    }
    scene_mark = hx_bank_mark();
    st = hx_music_load_at("g3song.wav", 88200UL, 0UL);
    if (!st) st = hx_music_play();
    return st;
}

/* ---- a scene: its sounds and graphics, music playing on ---- */

static u16 scene_enter(u16 n) {
    u16 st;
    hx_bank_release(scene_mark);                    /* the last scene's sounds */
    st = hx_sfx_load(n ? "g2b8k.wav" : "g2bone.wav", &sfx_scene);
    if (st) return st;
    return hx_asset_load("g4asset.bin", 0x100000UL, 262144UL);   /* its "graphics" */
}

/* ---- dialogue ---- */

static void line_next(void) {
    const line_def *l;
    if (line_out) hx_line_stop();
    l = &lines[line_n];
    hx_line_prepare(l->path, l->from);              /* the box opens meanwhile */
    line_out = 1;
    line_n = (line_n + 1) % LINES;
}

static void line_frame(void) {
    u16 state;
    const line_def *l;
    if (!line_out) return;
    if (hx_line_ready()) hx_line_play();            /* the cue: here, at once */
    state = hx_line_update();
    l = &lines[(line_n + LINES - 1) % LINES];
    if (state == HX_LINE_PLAYING && hx_line_pos() >= l->to) {
        hx_line_stop();                             /* the span's end */
        line_out = 0;
    }
    if (state == HX_LINE_DONE || state == HX_LINE_FAILED) line_out = 0;
}

/* ---- the frame loop ---- */

int main(void) {
    u16 st, nw;

    hx_text_init();
    if (hx_sig_ok) hx_text_shadow_on();
    hx_text_print(1, 1, "GAME SKELETON");
    hx_text_print(16, 1, HX_BUILD);
    hx_text_screen_on();

    st = boot();
    if (!st) st = scene_enter(0);
    hx_text_print(1, 3, st ? "START FAILED  ST" : "RUNNING       ST");
    hx_text_hex8(18, 3, st);

    hx_text_print(1, 5, "SCENE");
    hx_text_print(1, 6, "LINE");
    hx_text_print(1, 7, "MUSIC UND      VOICE UND");
    hx_text_print(1, 14, "A NEXT LINE  B SOUND");
    hx_text_print(1, 15, "SELECT NEXT SCENE");

    for (;;) {
        hx_wait_vblank();
        nw = hx_pad_new[0];

        /* input and the game */
        if (nw & K_A) line_next();
        if (nw & K_B) hx_sfx_play(&sfx_scene, 256, 0);
        if (nw & K_SELECT) {
            hx_sfx_play(&sfx_confirm, 200, 0);
            scene ^= 1;
            st = scene_enter(scene);
            hx_text_hex8(18, 3, st);
        }

        /* the audio's once-a-frame work */
        line_frame();

        /* drawing */
        hx_text_dec2(12, 5, scene);
        if (line_out) hx_text_dec2(12, 6, (line_n + LINES - 1) % LINES);
        else hx_text_print(12, 6, "  ");
        hx_text_hex8(11, 7, hx_music_underruns());
        hx_text_hex8(26, 7, hx_line_underruns());
    }
    return 0;
}
