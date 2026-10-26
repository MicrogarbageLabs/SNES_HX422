/* ============================================================
 *  hx_fx.h -- the mixer's echo and reverb (core rev 0.49+).
 *
 *  One echo and one reverb for the whole mix, after the voices; each sound
 *  sends to them, 0-15 (15 = all of it): a handle's sends with
 *  hx_sfx_set_send, the next play's with HX_SFX_SEND (used once, like
 *  HX_SFX_VOL), the music's with hx_music_send and the voice line's with
 *  hx_line_send. The effects' outputs add to the dry mix.
 *
 *  ECHO: the SNES DSP's, on the mixer's rate: a stereo delay line of
 *  `frames` (46,875 a second, up to 65,535: 1.4 s) at `at` on the second
 *  bus, 4 bytes a frame, at a multiple of 4. An 8-tap FIR on what comes
 *  back (s8 taps, 128 = 1.0: HX_FIR4(127, 0, 0, 0), 0 is a plain echo,
 *  spread taps darken it), feedback (Q15, negative inverts each repeat),
 *  left and right levels (Q15), ping-pong (each repeat crosses sides) and freeze
 *  (the line stops taking new sound and repeats what it has).
 *
 *  REVERB: Freeverb (8 damped combs and 4 allpasses a side) in 32 KB at a
 *  multiple of 32 KB on the second bus. room is the tail's feedback (Q15:
 *  $7000 a small room, $7B00 a hall), damp how fast the highs die (0 -
 *  $7FFF), gain the input level (Q15: start near $0800), vol_l / vol_r the
 *  wet level (Q12: $1000 = 1.0, up to 8).
 *
 *  Both start silent: a line is read as silence until the engine has
 *  written all of it once (the echo's length; 0.35 s for the reverb), so
 *  whatever the SRAM held is never heard. HX_FX_CLEAR skips that wait when
 *  the game has zeroed the region itself. An FMV overwrites the second bus
 *  from $28000: turn the effects off for one, and on again after.
 *
 *  Cost: about 7 us of every 21 us mixer pass, and 56 bytes of second-bus
 *  traffic a pass (2.6 MB/s) with both on.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef HX_FX_H
#define HX_FX_H

#include "hx_sfx.h"

#define HX_FX_PINGPONG    0x01      /* hx_echo_mix: repeats cross sides */
#define HX_FX_FREEZE      0x02      /* hx_echo_mix: the line stops writing */
#define HX_FX_CLEAR       0x04      /* hx_echo_on / hx_reverb_on: the region is zeroed already */
#define HX_FX_REVERB_BYTES 32768UL

void hx_fx_reset(void);             /* both off, a plain FIR (hx_audio_init calls it) */
void hx_fx_param(u16 n, u32 v);     /* one of the core's P0-P9 (mix_ref.c) */

void hx_echo_on(u32 at, u16 frames, u16 flags);   /* (re)starts it: silent until the line fills */
void hx_echo_mix(s16 feedback, s16 vol_l, s16 vol_r, u16 flags);
void hx_echo_fir(u32 taps0_3, u32 taps4_7);   /* HX_FIR4 each */
#define HX_FIR4(a, b, c, d) ((u32)(u8)(a) | ((u32)(u8)(b) << 8) | ((u32)(u8)(c) << 16) | ((u32)(u8)(d) << 24))
void hx_echo_off(void);

void hx_reverb_on(u32 at, u16 flags);             /* (re)starts it, likewise */
void hx_reverb_mix(u16 room, u16 damp, u16 gain, s16 vol_l, s16 vol_r);
void hx_reverb_off(void);

void hx_sfx_set_send(u16 handle, u16 vol, u16 echo, u16 reverb); /* after hx_sfx_set: H2 holds both */
void hx_music_send(u16 echo, u16 reverb);   /* both music voices, now: after hx_music_play */
void hx_line_send(u16 echo, u16 reverb);    /* the voice line's, now: after hx_line_play */

/* the effects page, $3CE0, as a symbol (hxrt/sfxhw.asm), like hx_tg */
typedef struct {
    u8 num;                         /* +0 the parameter number */
    u8 d0, d1, d2;                  /* +1..+3 its bytes 0-2 */
    u8 d3;                          /* +4 byte 3: writes it, steps the number */
    u8 send;                        /* +5 the send override: {reverb, echo} */
} hx_fx_regs;
extern volatile hx_fx_regs hx_fxr;
#define HX_SFX_SEND(e, r)  (hx_fxr.send = (u8)(((r) << 4) | ((e) & 15)))   /* next play only */

#endif
