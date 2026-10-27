/* ============================================================
 *  hx_fx.c -- the echo and the reverb (core rev 0.49+): parameter writes.
 *  The parameters are mix_ref.c's P0-P9; P2 and P6 carry flags, so their
 *  last values are kept here to change one part.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx_audio.h"
#include "hx_audio_hw.h"
#include "hx_internal.h"

static u32 hx_fx_p2;            /* echo feedback and flags */
static u32 hx_fx_p6;            /* reverb base and flags */
static u32 hx_fx_echo_at;       /* the echo's line, while it's on */
static u16 hx_fx_echo_n;        /* its frames; 0 = off */
static u16 hx_fx_held;          /* 1 = suspended for an FMV */

void hx_fx_param(u16 n, u32 v) {
    hx_fxr.num = (u8)n;
    hx_fxr.d0 = (u8)v;
    hx_fxr.d1 = (u8)(v >> 8);
    hx_fxr.d2 = (u8)(v >> 16);
    hx_fxr.d3 = (u8)(v >> 24);
}

void hx_fx_reset(void) {
    hx_echo_off();
    hx_reverb_off();
    hx_echo_fir(HX_FIR4(127, 0, 0, 0), 0UL);
    hx_echo_mix(0, 0, 0, 0);
    hx_reverb_mix(0, 0, 0, 0, 0);
}

void hx_echo_on(u32 at, u16 frames, u16 flags) {
    hx_fx_p2 &= 0xFFFBFFFFUL;          /* not ~(1UL << 18): 816-tcc flips only the low word */
    if (flags & HX_FX_CLEAR) hx_fx_p2 |= 1UL << 18;
    hx_fx_param(2, hx_fx_p2);
    hx_fx_echo_at = at & 0x7FFFCUL;
    hx_fx_echo_n = frames;
    hx_fx_param(0, hx_fx_echo_at);
    hx_fx_param(1, (u32)frames);        /* the restart */
}

void hx_echo_mix(s16 feedback, s16 vol_l, s16 vol_r, u16 flags) {
    hx_fx_p2 = (hx_fx_p2 & (1UL << 18)) | (u32)(u16)feedback;
    if (!(flags & HX_FX_FREEZE)) hx_fx_p2 |= 1UL << 16;
    if (flags & HX_FX_PINGPONG) hx_fx_p2 |= 1UL << 17;
    hx_fx_param(2, hx_fx_p2);
    hx_fx_param(3, (u32)(u16)vol_l | ((u32)(u16)vol_r << 16));
}

void hx_echo_fir(u32 taps0_3, u32 taps4_7) {
    hx_fx_param(4, taps0_3);
    hx_fx_param(5, taps4_7);
}

void hx_echo_off(void) {
    hx_fx_echo_n = 0;
    hx_fx_param(1, 0UL);
}

void hx_reverb_on(u32 at, u16 flags) {
    hx_fx_p6 = (at & 0x78000UL) | (1UL << 24);
    if (flags & HX_FX_CLEAR) hx_fx_p6 |= 1UL << 25;
    hx_fx_param(6, hx_fx_p6);           /* the restart */
}

void hx_reverb_mix(u16 room, u16 damp, u16 gain, s16 vol_l, s16 vol_r) {
    hx_fx_param(7, (u32)room | ((u32)(damp & 0x7FFF) << 16));
    hx_fx_param(8, (u32)gain);
    hx_fx_param(9, (u32)(u16)vol_l | ((u32)(u16)vol_r << 16));
}

void hx_reverb_off(void) {
    hx_fx_p6 = 0;
    hx_fx_param(6, 0UL);
}

/* An FMV's ring covers the second bus from $28000: the lines stop writing
 * for it, and restart after without HX_FX_CLEAR (the ring was there, so
 * each line is silent until it has filled again) */
void hx_fx_suspend(void) {
    if (hx_fx_held) return;
    hx_fx_held = 1;
    hx_fx_param(1, 0UL);
    hx_fx_param(6, 0UL);
}

void hx_fx_resume(void) {
    if (!hx_fx_held) return;
    hx_fx_held = 0;
    if (hx_fx_echo_n) {
        hx_fx_p2 &= 0xFFFBFFFFUL;          /* not ~(1UL << 18): 816-tcc flips only the low word */
        hx_fx_param(2, hx_fx_p2);
        hx_fx_param(0, hx_fx_echo_at);
        hx_fx_param(1, (u32)hx_fx_echo_n);
    }
    if (hx_fx_p6) {
        hx_fx_p6 &= 0xFDFFFFFFUL;
        hx_fx_param(6, hx_fx_p6);
    }
}

void hx_voice_send(u16 voice, u16 echo, u16 reverb) {
    hx_vw(voice, 7, (u32)(((reverb & 15) << 4) | (echo & 15)));
}

void hx_music_send(u16 echo, u16 reverb) {
    hx_voice_send(HX_V_MUSIC, echo, reverb);
    hx_voice_send(HX_V_MUSIC + 1, echo, reverb);
}

void hx_line_send(u16 echo, u16 reverb) {
    hx_voice_send(HX_V_LINE, echo, reverb);
}

void hx_sfx_set_send(u16 handle, u16 vol, u16 echo, u16 reverb) {
    u32 h2;
    if (vol > 511) vol = 511;
    h2 = ((u32)vol << 20) | (u32)(((reverb & 15) << 4) | (echo & 15));
    HX_TG_HANDLE = (u8)handle;
    HX_TG_WORD = 2;
    HX_TG_D0 = (u8)h2;
    HX_TG_D1 = (u8)(h2 >> 8);
    HX_TG_D2 = (u8)(h2 >> 16);
    HX_TG_D3 = (u8)(h2 >> 24);
}
