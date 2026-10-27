/* ============================================================
 *  hx_sfx.h -- sound effects and the voices they play on.
 *
 *  Sound effects are WAV files, loaded as they are into the SFX bank:
 *  mono IMA ADPCM, 8-bit or 16-bit PCM, any rate up to 44.1 kHz.
 *
 *  The whole API is the fast way: the FPGA does the work, the 65816 makes
 *  a store or a few.
 *
 *    at load time  hx_sfx_load a WAV, hx_sfx_set it into a handle (0-255)
 *                  with its volume and pan; _set_loop, _set_env and
 *                  _set_send (hx_fx.h) give the handle more
 *    to play       HX_SFX_PLAY(h): ONE store, ~0.2 us on the FPGA.
 *                  HX_SFX_VOL / _PAN / _PITCH / _SEND first change that
 *                  one play. v = HX_SFX_PLAY_V(h) also keeps the voice it
 *                  got, to steer it
 *    while it plays  HX_STEER(v, h, vol, pan, ratio), ~22 us from C, or
 *                  hx_steer_list for many at once
 *    to stop       HX_SFX_STOP(h): every voice playing handle h, one store
 *
 *  Voices: 16 in the mixer. 0-1 play the music, 2 the voice line, and
 *  3-15 are the SFX pool: a play takes the lowest free one, or none when
 *  all 13 are busy (HX_NO_VOICE, counted by hx_sfx_dropped()).
 *
 *  Units: volume 0-511, 256 = as recorded. Pan -128 left .. 0 centre ..
 *  127 right; centre is full volume on both sides, and panning turns the
 *  far side down (a balance law). Pitch a ratio on the sound's own rate,
 *  2.14: HX_PITCH_ONE as recorded, HX_SEMITONE(n) n semitones (-24..24).
 *
 *  (Voices the 65816 drives itself, a word at a time, are the library's
 *  own and the bring-up ROMs': hx_internal.h. They take 0.1-1 ms a call.)
 *
 *  HANDLES (core rev 0.41+): a handle is a record in the FPGA, set again
 *  whenever the game likes. hx_sfx_voice() reads the voice the last play
 *  got, as HX_SFX_PLAY_V does.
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
 *  ENVELOPES (core rev 0.46): hx_sfx_set_env gives a handle a volume ADSR
 *  (HX_ADSR) and a pitch sweep (HX_SWEEP), each by time (HX_ENV_TIME) or
 *  over the whole effect, repeats and all (HX_ENV_WHOLE): two handles on
 *  one sound with different repeat counts get the same shapes, stretched.
 *  Times are 7-bit codes on a log scale; write them with HX_ENV_MS(ms) by
 *  time and HX_ENV_SHARE(n, d) over the whole effect, which pick the
 *  nearest code when it compiles. By time a stage takes 0.17 ms (code 0)
 *  to 5.6 s (127), about 9% a step: HX_ENV_MS(5) = 46 (4.9 ms), 30 = 67,
 *  100 = 81, 200 = 89, 500 = 100, 1000 = 108. Over the whole effect a
 *  stage takes a share of it: HX_ENV_SHARE(1, 1) = 127 (all of it), 1/2 =
 *  119, 1/4 = 111, 1/10 = 101, 1/50 = 82. A stage's time is from full to
 *  0, so a decay to sustain s takes (255 - s) / 255 of it and a release
 *  from below full is shorter too. Sustain is a level, 0-255. A sweep's
 *  ends are signed, in 1/64 octave (64 = an octave up; HX_ENV_SEMIS(n) for
 *  n semitones), from the record's pitch (and any HX_SFX_PITCH). By time the release starts at HX_SFX_STOP (a stop then
 *  fades instead of cutting off, and frees the voice at 0); over the whole
 *  effect it also lands on the effect's end. Call it after hx_sfx_set /
 *  hx_sfx_set_loop, which clear it.
 *
 *  KEPT sounds: hx_sfx_load_kept loads the file into PSRAM (the game picks
 *  where: hx_wav_info's data_off + size bytes, even; hx_psram_alloc(
 *  HX_PSRAM_BULK, ...) finds a place, hx_cmd.h), copies its audio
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

#define HX_NO_VOICE      0xFF   /* no voice: every one was busy, or nothing playing */
#define HX_V_MUSIC       0      /* 0 and 1 */
#define HX_V_LINE        2
#define HX_V_SFX_FIRST   3
#define HX_V_SFX_LAST    15

u16  hx_sfx_load(const char *path, hx_sfx *s);          /* WAV info + bank load; blocks */
u16  hx_sfx_load_kept(const char *path, u32 psram_dst, hx_sfx *s);  /* through PSRAM, kept; blocks */

/* STEERING a playing sound (core rev 0.50): its volume, pan and pitch,
 * changed while it plays, every frame if need be (a sound that moves, an
 * engine's pitch). After a handle's play, keep the voice it got
 * (hx_sfx_voice()); then
 *     HX_STEER(voice, handle, vol, pan, ratio);
 * five stores, about 15-25 us from C: the FPGA works out the gains and the
 * step (ratio, 2.14, on the sound's own recorded pitch: HX_PITCH_ONE as
 * recorded, HX_SEMITONE(n) n semitones), the way a play does. Envelopes,
 * loops and repeats go on as they were. It's SAFE once the sound has
 * ended: if the voice isn't playing that handle any more (a later play took
 * it, or the 65816 started one there itself) the steer is ignored, and
 * HX_STEER_OK() then reads 0. Arguments aren't checked: voice 0-15, vol
 * 0-511, pan -128..127. */
typedef struct {
    u8  handle;                 /* +8 the handle the voice must be playing */
    u8  pan;                    /* +9 */
    u16 vol;                    /* +A/+B */
    u16 ratio;                  /* +C/+D, 2.14 */
    u8  spare;                  /* +E */
    u8  voice;                  /* +F W steer this voice; R $00 made, $FF ignored */
} hx_st_regs;
extern volatile hx_st_regs hx_st;          /* $3CE8 (hxrt/sfxhw.asm) */
extern const u16 hx_semitone_tab[49];
#define HX_STEER(v_, h_, vol_, pan_, ratio_) \
    (hx_st.handle = (u8)(h_), hx_st.pan = (u8)(pan_), hx_st.vol = (u16)(vol_), \
     hx_st.ratio = (u16)(ratio_), hx_st.voice = (u8)(v_))
#define HX_STEER_OK()     (hx_st.voice == 0)              /* the last steer was made */

/* Many sounds at once: keep them in a list and give it to hx_steer_list
 * once a frame. It makes each entry's HX_STEER in asm, about 15-20 us an
 * entry, where a C loop over arrays costs ~105 us a sound (816-tcc's
 * indexing). An entry whose voice is HX_NO_VOICE ($FF here) is skipped, so
 * a slot can stay in the list with nothing playing. The list may be
 * anywhere in WRAM. */
typedef struct {
    u8  voice;                  /* hx_sfx_voice() after the play; $FF: skip */
    u8  handle;
    u16 vol;                    /* 0-511 */
    u16 ratio;                  /* 2.14 */
    s8  pan;                    /* -128..127 */
    u8  spare;
} hx_steer;
void hx_steer_list(const hx_steer *list, u16 n);
#define HX_SEMITONE(n)    (hx_semitone_tab[(n) + 24])      /* n -24..24: 2^(n/12), 2.14 */

u16  hx_voices_active(void);    /* bit n: voice n is playing */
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
#define HX_SFX_PLAY_V(h)  (hx_tg.play = (u8)(h), hx_tg.play)            /* and the voice it got (HX_NO_VOICE: none) */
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
/* ENVELOPES (core rev 0.46): see above */
#define HX_ENV_OFF        0
#define HX_ENV_TIME       1
#define HX_ENV_WHOLE      2
#define HX_ADSR(mode, a, d, s, r)   (((u32)(mode) << 30) | ((u32)(a) << 23) | ((u32)(d) << 16) | \
                                     ((u32)(s) << 8) | (u32)(r))
#define HX_SWEEP(mode, t, from, to) (((u32)(mode) << 30) | ((u32)(t) << 23) | \
                                     ((u32)(u8)(from) << 8) | (u32)(u8)(to))
/* UNITS for the codes: constants only (each is 127 compares, folded away
 * when it compiles; a variable would make it real code). HX_ENV_MS takes
 * 0-5600 ms; HX_ENV_SHARE n/d with n up to 65 (n * 1000 in 16 bits);
 * HX_ENV_SEMIS -23..23. */
#define HX_ENV_MS(ms)       HX__ENV_MS(ms)
#define HX_ENV_SHARE(n, d)  HX__ENV_PM((n) * 1000u / (d))
#define HX_ENV_SEMIS(n)     ((((n) + 24) * 16 + 1) / 3 - 128)   /* to 1/64 octave, rounded */
void hx_sfx_set_env(u16 handle, u32 vol_env, u32 pitch_env);     /* rev 0.46; 0 = none */
void hx_sfx_set_loop(u16 handle, const hx_sfx *s, u16 vol, s16 pan,
                     u32 loop_from, u32 loop_to, u16 repeats);   /* rev 0.44; loop_to 0 = the end */
u16  hx_sfx_voice(void);        /* the voice the last HX_SFX_PLAY got, or HX_NO_VOICE */
u16  hx_sfx_dropped(void);      /* plays with no voice free (saturating at $FF) */
void hx_sfx_dropped_clear(void);


/* the thresholds behind HX_ENV_MS and HX_ENV_SHARE: x reaches the midpoint
 * between two codes' times (geometric, rounded up to a whole ms or 1/1000)
 * once per code, so the count is the nearest code. Made from mix_ref.c's
 * rate law: a stage is ceil(2^19 / inc(c, 1)) updates of 85.33 us; a
 * share is 8 / inc(c, 1). */
#define HX__ENV_MS(x_) ( \
    28 * ((x_) >= 1) + 8 * ((x_) >= 2) + 4 * ((x_) >= 3) + 4 * ((x_) >= 4) + 2 * ((x_) >= 5) + 2 * ((x_) >= 6) + \
    2 * ((x_) >= 7) + 2 * ((x_) >= 8) + ((x_) >= 9) + ((x_) >= 10) + ((x_) >= 11) + ((x_) >= 12) + \
    ((x_) >= 13) + ((x_) >= 14) + ((x_) >= 15) + ((x_) >= 16) + ((x_) >= 17) + ((x_) >= 19) + \
    ((x_) >= 21) + ((x_) >= 23) + ((x_) >= 25) + ((x_) >= 26) + ((x_) >= 29) + ((x_) >= 31) + \
    ((x_) >= 34) + ((x_) >= 37) + ((x_) >= 42) + ((x_) >= 46) + ((x_) >= 49) + ((x_) >= 52) + \
    ((x_) >= 57) + ((x_) >= 61) + ((x_) >= 67) + ((x_) >= 74) + ((x_) >= 83) + ((x_) >= 91) + \
    ((x_) >= 97) + ((x_) >= 104) + ((x_) >= 112) + ((x_) >= 122) + ((x_) >= 134) + ((x_) >= 148) + \
    ((x_) >= 165) + ((x_) >= 181) + ((x_) >= 193) + ((x_) >= 208) + ((x_) >= 224) + ((x_) >= 244) + \
    ((x_) >= 267) + ((x_) >= 295) + ((x_) >= 330) + ((x_) >= 362) + ((x_) >= 386) + ((x_) >= 415) + \
    ((x_) >= 448) + ((x_) >= 487) + ((x_) >= 534) + ((x_) >= 590) + ((x_) >= 660) + ((x_) >= 723) + \
    ((x_) >= 772) + ((x_) >= 830) + ((x_) >= 896) + ((x_) >= 974) + ((x_) >= 1067) + ((x_) >= 1180) + \
    ((x_) >= 1319) + ((x_) >= 1444) + ((x_) >= 1544) + ((x_) >= 1659) + ((x_) >= 1792) + ((x_) >= 1948) + \
    ((x_) >= 2133) + ((x_) >= 2359) + ((x_) >= 2637) + ((x_) >= 2888) + ((x_) >= 3088) + ((x_) >= 3317) + \
    ((x_) >= 3583) + ((x_) >= 3895) + ((x_) >= 4266) + ((x_) >= 4716) + ((x_) >= 5273))
#define HX__ENV_PM(x_) ( \
    47 * ((x_) >= 1) + 8 * ((x_) >= 2) + 6 * ((x_) >= 3) + 2 * ((x_) >= 4) + 3 * ((x_) >= 5) + 3 * ((x_) >= 6) + \
    ((x_) >= 7) + ((x_) >= 8) + 2 * ((x_) >= 9) + ((x_) >= 10) + 2 * ((x_) >= 11) + ((x_) >= 12) + \
    ((x_) >= 14) + ((x_) >= 15) + ((x_) >= 17) + ((x_) >= 18) + ((x_) >= 19) + ((x_) >= 21) + \
    ((x_) >= 22) + ((x_) >= 24) + ((x_) >= 27) + ((x_) >= 30) + ((x_) >= 33) + ((x_) >= 35) + \
    ((x_) >= 38) + ((x_) >= 41) + ((x_) >= 44) + ((x_) >= 48) + ((x_) >= 53) + ((x_) >= 59) + \
    ((x_) >= 65) + ((x_) >= 70) + ((x_) >= 75) + ((x_) >= 81) + ((x_) >= 88) + ((x_) >= 96) + \
    ((x_) >= 106) + ((x_) >= 118) + ((x_) >= 130) + ((x_) >= 139) + ((x_) >= 149) + ((x_) >= 161) + \
    ((x_) >= 175) + ((x_) >= 191) + ((x_) >= 211) + ((x_) >= 236) + ((x_) >= 259) + ((x_) >= 277) + \
    ((x_) >= 297) + ((x_) >= 321) + ((x_) >= 349) + ((x_) >= 382) + ((x_) >= 422) + ((x_) >= 472) + \
    ((x_) >= 517) + ((x_) >= 553) + ((x_) >= 593) + ((x_) >= 641) + ((x_) >= 697) + ((x_) >= 763) + \
    ((x_) >= 844) + ((x_) >= 943))

#endif
