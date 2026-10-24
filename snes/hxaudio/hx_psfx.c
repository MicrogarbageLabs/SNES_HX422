/* ============================================================
 *  hx_psfx.c -- sound effects from PSRAM (hx_psfx.h).
 *
 *  816-tcc: 32-bit constants are never the arms of a ?: (it truncates them).
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx_audio.h"
#include "hx_audio_hw.h"

u16 hx_psfx_head_bytes(u16 fmt, u16 rate, u16 align) {
    u32 fr, b;
    (void)fmt;
    fr = ((u32)rate * 2UL + 59UL) / 60UL;        /* two frames of the sound */
    b = fr * (u32)align;                         /* PCM mono: align = bytes a sample */
    return (u16)((b + 1UL) & 0xFFFEUL);
}

static u16 pcm_ok(const hx_wav *w) {
    if (w->channels != 1 || w->fmt != HX_WAV_PCM) return 0;
    if (w->bits != 8 && w->bits != 16) return 0;
    return 1;
}

u16 hx_psfx_info(const char *path, hx_psfx_info_t *i) {
    hx_wav w;
    u16 st, hb;
    st = hx_wav_info(path, &w);
    if (st) return st;
    if (!pcm_ok(&w)) return HX_ST_FORMAT;
    hb = hx_psfx_head_bytes(w.fmt, (u16)w.rate, w.block_align);
    i->rate = (u16)w.rate;
    i->fmt = w.fmt;
    i->align = w.block_align;
    if (w.size <= (u32)hb) {
        i->resident = 1;
        i->len = 0;
        i->head_len = (u16)((w.size + 1UL) & 0xFFFEUL);
    } else {
        i->resident = 0;
        i->len = w.data_off + w.size;
        i->head_len = hb;
    }
    return HX_OK;
}

u16 hx_psfx_load(const char *path, u32 psram_dst, u32 head_dst, hx_psfx *s) {
    hx_wav w;
    u16 st, hb;
    st = hx_wav_info(path, &w);
    if (st) return st;
    if (!pcm_ok(&w)) return HX_ST_FORMAT;
    if ((w.data_off & 1UL) || (psram_dst & 1UL)) return HX_ST_FORMAT;   /* the mover moves words */
    hb = hx_psfx_head_bytes(w.fmt, (u16)w.rate, w.block_align);
    s->fsh = 0;
    s->flags = 0;                                /* 8-bit */
    if (w.bits == 16) { s->fsh = 1; s->flags = HX_W0_16; }
    s->frames = w.frames;
    s->rate = (u16)w.rate;
    s->step = hx_rate_step(w.rate);
    s->head = head_dst;
    s->bytes = w.size;
    if (w.size <= (u32)hb) {
        s->resident = 1;
        s->at = 0;
        hb = (u16)((w.size + 1UL) & 0xFFFEUL);
    } else {
        s->resident = 0;
        st = hx_asset_load(path, psram_dst, w.data_off + w.size);
        if (st) return st;
        s->at = psram_dst + w.data_off;
    }
    s->head_bytes = hb;
    return hx_data_load(path, w.data_off, (u32)hb, head_dst);
}

/* the most a feed pass brings a voice: 1.5 frames of the sound (rate x
   frame bytes / 40), even, and at least a word; the record's H6 */
static u16 feed_cap(const hx_psfx *s) {
    u32 c;
    c = (u32)s->rate;                           /* bytes a second (no variable 32-bit */
    if (s->fsh) c += c;                         /*   shift: 816-tcc has no tcc__ashldi3) */
    c = ((c + 39UL) / 40UL + 1UL) & 0xFFFEUL;
    if (c < 2UL) c = 2UL;
    if (c > 4096UL) c = 4096UL;
    return (u16)c;
}

/* one record word through the handle page; the byte-3 write stores it and
   steps to the next */
static void hword(u32 w) {
    HX_TG_D0 = (u8)w;
    HX_TG_D1 = (u8)(w >> 8);
    HX_TG_D2 = (u8)(w >> 16);
    HX_TG_D3 = (u8)(w >> 24);
}

void hx_psfx_set(u16 handle, const hx_psfx *s, u16 vol, s16 pan) {
    u32 h0, h1, h2, h3, h4, h5, h6;
    if (vol > 511) vol = 511;
    if (pan < -128) pan = -128;
    if (pan > 127) pan = 127;
    h0 = s->head | s->flags;                    /* 16-bit (bit 24) */
    h3 = s->step | ((u32)((u8)pan) << 20);
    h4 = 0;
    h5 = 0;
    h6 = 0;
    if (s->resident) {
        h1 = s->frames;
        h2 = (u32)vol << 20;
    } else {
        h0 |= 0x80000000UL;                     /* fed */
        h1 = (u32)(s->head_bytes >> s->fsh);    /* the head, in frames */
        h2 = s->frames | ((u32)vol << 20);
        h4 = s->at + (u32)s->head_bytes;        /* the core feeds from here ... */
        h5 = s->bytes - (u32)s->head_bytes;     /* ... this much ... */
        h6 = (u32)feed_cap(s);                  /* ... at most this a pass */
    }
    HX_TG_HANDLE = (u8)handle;
    HX_TG_WORD = 0;
    hword(h0);
    hword(h1);
    hword(h2);
    hword(h3);
    hword(h4);
    hword(h5);
    hword(h6);
    hword(0UL);
}

u16 hx_feed_bytes(void) {
    return (u16)HX_TG_FED_LO | ((u16)HX_TG_FED_HI << 8);
}

u16 hx_feeding(void) {
    return (HX_TG_FEED & 2) ? 1 : 0;
}

u16 hx_psfx_voice(void) {
    u16 v = HX_TG_PLAY;
    return (v == 0xFF) ? HX_NO_VOICE : v;
}

u16 hx_psfx_dropped(void) {
    return HX_TG_DROP;
}

void hx_psfx_dropped_clear(void) {
    HX_TG_DROP = 0;
}

u16 hx_psfx_underruns(void) {
    return HX_MX_OWN_UND;
}

void hx_psfx_underruns_clear(void) {
    HX_MX_OWN_UND = 0;
}
