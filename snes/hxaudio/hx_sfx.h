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
 *  HANDLES (core rev 0.41+): a loaded sound goes into one of 256 handles
 *  with hx_sfx_set (a record in the FPGA), with a default volume and pan.
 *  A play is then ONE store, HX_SFX_PLAY(h): the FPGA takes the lowest
 *  free pool voice, works out the gains, writes the voice and keys it on
 *  (about 0.2 us). HX_SFX_VOL / HX_SFX_PAN first play the next one at
 *  another volume or pan (that play only). hx_sfx_voice() is the voice the
 *  last play got, or HX_NO_VOICE when every one was busy (counted:
 *  hx_sfx_dropped()). A handle can be set again at any time. hx_sfx_play
 *  is the slow way (C on the 65816, ~1 ms in 816-tcc) for one-offs.
 *
 *  LOOPS (core rev 0.44): hx_sfx_set_loop gives a handle a loop, from frame
 *  loop_from to loop_to (0 = the end), and a repeat count: HX_SFX_FOREVER
 *  loops until stopped; n plays the loop n more times, then goes on past
 *  loop_to to the end of the sound (an intro, a loop, a tail) and ends by
 *  itself. HX_SFX_STOP(h) stops every voice a play of handle h started, in
 *  one store (a voice the 65816 started itself since is left alone).
 *
 *  PITCH (core rev 0.45): HX_SFX_PITCH(r) plays the next play at r times
 *  the record's rate (2.14: HX_PITCH_ONE as recorded), like HX_SFX_VOL.
 *
 *  KEPT sounds: hx_sfx_load_kept loads the file into PSRAM (the game picks
 *  where: hx_wav_info's data_off + size bytes, even), copies its audio
 *  into the bank and remembers both, so hx_bank_restore puts it back after
 *  an FMV (hx_bank.h) without the card.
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
u16  hx_sfx_load_kept(const char *path, u32 psram_dst, hx_sfx *s);  /* through PSRAM, kept; blocks */

u16  hx_sfx_play(const hx_sfx *s, u16 vol, s16 pan);    /* a pool voice, or HX_NO_VOICE */
u16  hx_sfx_loop(const hx_sfx *s, u32 loop_from, u16 vol, s16 pan);  /* until stopped */

void hx_voice_stop(u16 voice);
void hx_voice_mix(u16 voice, u16 vol, s16 pan);
void hx_voice_pitch(u16 voice, u32 step);
u16  hx_voices_active(void);    /* bit n: voice n is playing */

u32  hx_rate_step(u32 rate);    /* Hz -> step at the mixer's 46,875 Hz */
void hx_master(u16 vol);        /* 0-256; the mixer ramps to it, so it's also the fade */
u16  hx_mixer_overruns(void);   /* passes that didn't finish in time: must stay 0 */

/* ---- handles (core rev 0.41+) ---- */
void hx_sfx_set(u16 handle, const hx_sfx *s, u16 vol, s16 pan);   /* into a handle, with its defaults */
/* The handle page, $3C60, as a symbol (hxrt/sfxhw.asm): 816-tcc compiles a
 * store to one of its fields as one sta.l, where a store through a cast
 * address takes about a dozen instructions. So these are as cheap as C gets. */
typedef struct {
    u8 play;                    /* +0 W play this handle; R the voice it got, $FF none */
    u8 vol_lo, vol_hi;          /* +1/+2 the volume override (the high write arms it) */
    u8 pan;                     /* +3 the pan override (arms it) */
    u8 stop;                    /* +4 W stop this handle's voices (rev 0.44) */
    u8 pit_lo, pit_hi;          /* +5/+6 the pitch override (the high write arms it; rev 0.45) */
} hx_tg_regs;
extern volatile hx_tg_regs hx_tg;

#define HX_SFX_PLAY(h)    (hx_tg.play = (u8)(h))                        /* one store */
#define HX_SFX_VOL(v)     (hx_tg.vol_lo = (u8)(v), hx_tg.vol_hi = (u8)((v) >> 8))   /* next play only, 0-511 */
#define HX_SFX_PAN(p)     (hx_tg.pan = (u8)(p))                         /* next play only, -128..127 */
#define hx_sfx_play_at(h, v, p)  (HX_SFX_VOL(v), HX_SFX_PAN(p), HX_SFX_PLAY(h))   /* four stores */
#define HX_SFX_STOP(h)    (hx_tg.stop = (u8)(h))                        /* one store (rev 0.44) */
#define HX_SFX_FOREVER    0     /* hx_sfx_set_loop's repeats: until stopped */
/* PITCH (core rev 0.45): HX_SFX_PITCH(r) plays the next play at r times the
 * record's rate, r in 2.14 (HX_PITCH_ONE = as recorded, $2000 an octave down,
 * $8000 one up), clamped where the step would reach 4.0. Used once, like
 * HX_SFX_VOL; two stores. */
#define HX_PITCH_ONE      0x4000u
#define HX_SFX_PITCH(r)   (hx_tg.pit_lo = (u8)(r), hx_tg.pit_hi = (u8)((r) >> 8))   /* next play only */
void hx_sfx_set_loop(u16 handle, const hx_sfx *s, u16 vol, s16 pan,
                     u32 loop_from, u32 loop_to, u16 repeats);   /* rev 0.44; loop_to 0 = the end */
u16  hx_sfx_voice(void);        /* the voice the last HX_SFX_PLAY got, or HX_NO_VOICE */
u16  hx_sfx_dropped(void);      /* plays with no voice free (saturating at $FF) */
void hx_sfx_dropped_clear(void);

#endif
