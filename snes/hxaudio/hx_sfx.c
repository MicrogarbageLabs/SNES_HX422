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
/* a voice that a fed PSRAM sound had: the core's feeding of it stops at
   the next pass (hx_psfx.h) */
static void feed_off(u16 v) {
    if (v < HX_V_PSFX_FIRST || v > 15) return;
    if (v < 8) HX_TG_STOP_LO = (u8)(1u << v);
    else       HX_TG_STOP_HI = (u8)(1u << (v - 8));
}

/* hx_vw, one voice word, is in hxrt/feeder.asm: in C it cost milliseconds */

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

u16 hx_sfx_load(const char *path, hx_sfx *s) {
    hx_wav w;
    u16 st;
    u32 at;
    st = hx_wav_info(path, &w);
    if (st) return st;
    if (w.channels != 1) return HX_ST_FORMAT;           /* sound effects are mono */
    if (w.fmt == HX_WAV_PCM && w.bits != 8 && w.bits != 16) return HX_ST_FORMAT;
    st = hx_bank_load(path, w.data_off, w.size, &at);
    if (st) return st;
    s->at = at;
    s->frames = w.frames;
    s->step = hx_rate_step(w.rate);
    s->block_align = w.block_align;
    s->flags = 0;                       /* 8-bit PCM */
    if (w.fmt == HX_WAV_IMA) s->flags = HX_W0_ADPCM;
    else if (w.bits == 16) s->flags = HX_W0_16;
    return HX_OK;
}

/* a free pool voice, first to 15 (first 4: one with a ring), claimed until
   the next vblank so two plays in a frame never share one; its feeder off */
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
            feed_off(v);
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
    feed_off(voice);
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

u16 hx_audio_init(void) {
    if (!hx_sig_ok || hx_core_rev < 30) return HX_ST_CORE;
    HX_SR2_LEN = 5;
    hx_bank_reset();
    hx_sfx_claimed = 0;
    hx_sfx_next = 0;
    hx_keyoff(0xFFFF);
    hx_master(256);
    HX_MX_CTRL = 1;
    return HX_OK;
}
