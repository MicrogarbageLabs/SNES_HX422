/* ============================================================
 *  hx_sfx.h -- sound effects and the voices they play on.
 *
 *  Sound effects are WAV files, loaded as they are into the SFX bank:
 *  mono IMA ADPCM, 8-bit or 16-bit PCM, any rate up to 44.1 kHz.
 *
 *  Voices: 16 in the mixer. 0-1 play the music, 2 the voice line, and
 *  3-15 are the SFX pool. hx_sfx_play takes a free pool voice and returns
 *  its number, or HX_NO_VOICE when all 13 are busy -- the game then
 *  decides what to stop (hx_voice_stop) and plays again.
 *
 *  Volume: 0-511, 256 = as recorded. Pan: -128 left .. 0 centre .. 127
 *  right; centre is full volume on both sides, and panning turns the far
 *  side down (a balance law; constant-power can replace it later).
 *  Pitch: a step, 16-bit fraction; hx_rate_step(rate) plays at the rate
 *  the file says, and twice that is an octave up.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef HX_SFX_H
#define HX_SFX_H

#include "hx_bank.h"

typedef struct {
    u32 at;                     /* where in the bank */
    u32 frames;                 /* samples */
    u32 step;                   /* its own rate */
    u32 flags;                  /* voice word 0: the format */
    u32 block_align;            /* IMA */
} hx_sfx;

#define HX_NO_VOICE      0xFFFF
#define HX_V_MUSIC       0      /* 0 and 1 */
#define HX_V_LINE        2
#define HX_V_SFX_FIRST   3
#define HX_V_SFX_LAST    15

u16  hx_sfx_load(const char *path, hx_sfx *s);          /* WAV info + bank load; blocks */

u16  hx_sfx_play(const hx_sfx *s, u16 vol, s16 pan);    /* a pool voice, or HX_NO_VOICE */
u16  hx_sfx_loop(const hx_sfx *s, u32 loop_from, u16 vol, s16 pan);  /* until stopped */

void hx_voice_stop(u16 voice);
void hx_voice_mix(u16 voice, u16 vol, s16 pan);
void hx_voice_pitch(u16 voice, u32 step);
u16  hx_voices_active(void);    /* bit n: voice n is playing */

u32  hx_rate_step(u32 rate);    /* Hz -> step at the mixer's 46,875 Hz */
void hx_master(u16 vol);        /* 0-256; the mixer ramps to it, so it's also the fade */
u16  hx_mixer_overruns(void);   /* passes that didn't finish in time: must stay 0 */

#endif
