/* ============================================================
 *  hx_sfx.c -- voices, sound effects, and the mixer's controls.
 *
 *  A key-on takes effect at the mixer's next pass (21 us), so a voice
 *  started this frame may not show in the active mask yet; the pool keeps
 *  its own mask of voices it handed out since the last vblank, so two
 *  plays in one frame never get the same voice.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx_audio.h"
#include "hx_audio_hw.h"

u16 hx_sfx_claimed;             /* pool voices started this frame */
u16 hx_sfx_claim_frame;
u16 hx_sfx_next;                /* where the search starts: spreads the pool */

/* hx_vw, one voice word, is in hxrt/sfxhw.asm: in C it cost milliseconds */

void hx_keyon(u16 mask)  { HX_MX_ON_LO = (u8)mask;  HX_MX_ON_HI = (u8)(mask >> 8); }
void hx_keyoff(u16 mask) { HX_MX_OFF_LO = (u8)mask; HX_MX_OFF_HI = (u8)(mask >> 8); }

u16 hx_voices_active(void) {
    return (u16)HX_MX_ON_LO | ((u16)HX_MX_ON_HI << 8);
}

u32 hx_gains(u16 vol, s16 pan) {
    u32 l, r;
    if (vol > 511) vol = 511;
    if (pan < -128) pan = -128;
    l = vol;
    r = vol;
    if (pan < 0) r = ((u32)vol * (u32)(128 + pan)) >> 7;
    if (pan > 0) l = ((u32)vol * (u32)(128 - pan)) >> 7;
    return l | (r << 16);
}

u32 hx_rate_step(u32 rate) {
    return (rate * 65536UL + 23437UL) / 46875UL;
}

void hx_master(u16 vol) {
    HX_MX_MAS_LO = (u8)vol;
    HX_MX_MAS_HI = (u8)(vol >> 8);
}

u16 hx_mixer_overruns(void) {
    return HX_MX_OVR;
}

static u16 sfx_ok(const hx_wav *w) {
    if (w->channels != 1) return 0;                     /* sound effects are mono */
    if (w->fmt == HX_WAV_PCM && w->bits != 8 && w->bits != 16) return 0;
    return 1;
}

static void sfx_fill(hx_sfx *s, const hx_wav *w, u32 at) {
    s->at = at;
    s->frames = w->frames;
    s->step = hx_rate_step(w->rate);
    s->block_align = w->block_align;
    s->flags = 0;                       /* 8-bit PCM */
    if (w->fmt == HX_WAV_IMA) s->flags = HX_W0_ADPCM;
    else if (w->bits == 16) s->flags = HX_W0_16;
}

u16 hx_sfx_load_kept(const char *path, u32 psram_dst, hx_sfx *s) {
    hx_wav w;
    u16 st;
    u32 at, room;
    st = hx_wav_info(path, &w);
    if (st) return st;
    if (!sfx_ok(&w)) return HX_ST_FORMAT;
    if ((w.data_off & 1UL) || (psram_dst & 1UL)) return HX_ST_FORMAT;   /* the mover moves words */
    room = (w.size + 3UL) & ~3UL;
    if (room > hx_bank_free() || hx_kp_n == HX_KEEP_MAX) return HX_ST_NOSPACE;
    st = hx_asset_load(path, psram_dst, w.data_off + w.size);
    if (st) return st;
    at = hx_bank_top;
    hx_bank_top += room;
    hx_bank_keep(psram_dst + w.data_off, at, w.size);
    hx_bank_copy_now(psram_dst + w.data_off, at, w.size);
    sfx_fill(s, &w, at);
    return HX_OK;
}

u16 hx_sfx_load(const char *path, hx_sfx *s) {
    hx_wav w;
    u16 st;
    u32 at;
    st = hx_wav_info(path, &w);
    if (st) return st;
    if (!sfx_ok(&w)) return HX_ST_FORMAT;
    st = hx_bank_load(path, w.data_off, w.size, &at);
    if (st) return st;
    sfx_fill(s, &w, at);
    return HX_OK;
}



/* a free pool voice, first to 15, claimed until the next vblank so two
   plays in a frame never share one */
u16 hx_voice_claim(u16 first) {
    u16 busy, i, j, v;
    if (hx_frames != hx_sfx_claim_frame) { hx_sfx_claimed = 0; hx_sfx_claim_frame = hx_frames; }
    busy = hx_voices_active() | hx_sfx_claimed;
    j = hx_sfx_next;                    /* 0-12, no % (a library call in 816-tcc) */
    for (i = 0; i < 13; i++) {
        v = HX_V_SFX_FIRST + j;
        if (++j == 13) j = 0;
        if (v < first) continue;
        if (!(busy & (1u << v))) {
            hx_sfx_next = j;
            hx_sfx_claimed |= (u16)(1u << v);
            return v;
        }
    }
    return HX_NO_VOICE;
}

static u16 start(const hx_sfx *s, u32 loop, u32 loop_from, u16 vol, s16 pan) {
    u16 v = hx_voice_claim(HX_V_SFX_FIRST);
    if (v == HX_NO_VOICE) return v;
    hx_vw(v, 0, s->at | s->flags | loop);
    hx_vw(v, 1, s->frames);
    hx_vw(v, 2, loop_from);
    hx_vw(v, 3, s->step);
    hx_vw(v, 4, hx_gains(vol, pan));
    hx_vw(v, 5, s->block_align);
    hx_vw(v, 6, 0UL);                   /* loop to the end, until stopped (a handle's play may have left repeats) */
    hx_vw(v, 7, 0UL);                   /* dry (a handle's play may have left sends; hx_voice_send after) */
    hx_keyon((u16)(1u << v));
    return v;
}

u16 hx_sfx_play(const hx_sfx *s, u16 vol, s16 pan) {
    return start(s, 0UL, 0UL, vol, pan);
}

u16 hx_sfx_loop(const hx_sfx *s, u32 loop_from, u16 vol, s16 pan) {
    return start(s, HX_W0_LOOP, loop_from, vol, pan);
}

void hx_voice_stop(u16 voice) {
    if (voice > 15) return;
    hx_keyoff((u16)(1u << voice));
    hx_sfx_claimed &= (u16)~(1u << voice);
}

void hx_voice_mix(u16 voice, u16 vol, s16 pan) {
    if (voice > 15) return;
    hx_vw(voice, 4, hx_gains(vol, pan));
}

void hx_voice_pitch(u16 voice, u32 step) {
    if (voice > 15) return;
    hx_vw(voice, 3, step);
}

/* ---- handles ---- */

/* one record word through the handle page; the byte-3 write stores it and
   steps to the next */
static void hword(u32 w) {
    HX_TG_D0 = (u8)w;
    HX_TG_D1 = (u8)(w >> 8);
    HX_TG_D2 = (u8)(w >> 16);
    HX_TG_D3 = (u8)(w >> 24);
}

static void set_rec(u16 handle, const hx_sfx *s, u16 vol, s16 pan, u32 loop, u32 h4, u32 h5) {
    if (vol > 511) vol = 511;
    if (pan < -128) pan = -128;
    if (pan > 127) pan = 127;
    HX_TG_HANDLE = (u8)handle;
    HX_TG_WORD = 0;
    hword(s->at | s->flags | loop);                     /* H0 base, format, loop */
    hword(s->frames | (s->block_align << 19));          /* H1 length, block align */
    hword((u32)vol << 20);                              /* H2 volume */
    hword(s->step | ((u32)((u8)pan) << 20));            /* H3 step, pan */
    hword(h4);                                          /* H4 {repeats, loop start} */
    hword(h5);                                          /* H5 loop end */
    hword(0UL);                                         /* H6-H7 envelopes: none */
    hword(0UL);
}

void hx_sfx_set(u16 handle, const hx_sfx *s, u16 vol, s16 pan) {
    set_rec(handle, s, vol, pan, 0UL, 0UL, 0UL);
}

void hx_sfx_set_env(u16 handle, u32 vol_env, u32 pitch_env) {
    HX_TG_HANDLE = (u8)handle;
    HX_TG_WORD = 6;
    hword(vol_env);                                     /* H6 the volume ADSR */
    hword(pitch_env);                                   /* H7 the pitch sweep */
}

void hx_sfx_set_loop(u16 handle, const hx_sfx *s, u16 vol, s16 pan,
                     u32 loop_from, u32 loop_to, u16 repeats) {
    u32 h4;
    if (repeats > 255) repeats = 255;
    h4 = ((u32)repeats << 24) | (loop_from & 0x7FFFFUL);
    set_rec(handle, s, vol, pan, HX_W0_LOOP, h4, loop_to & 0x7FFFFUL);
}

u16 hx_sfx_voice(void) {
    u16 v = HX_TG_PLAY;
    return (v == 0xFF) ? HX_NO_VOICE : v;
}

u16 hx_sfx_dropped(void) {
    return HX_TG_DROP;
}

void hx_sfx_dropped_clear(void) {
    HX_TG_DROP = 0;
}

u16 hx_audio_init(void) {
    if (!hx_sig_ok || hx_core_rev < 30) return HX_ST_CORE;
    HX_SR2_LEN = 5;
    hx_bank_reset();
    hx_sfx_claimed = 0;
    hx_sfx_next = 0;
    hx_keyoff(0xFFFF);
    hx_master(256);
    hx_fx_reset();
    HX_MX_CTRL = 1;
    return HX_OK;
}
