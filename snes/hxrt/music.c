/* ============================================================
 *  music.c -- posting stream requests to the ARM (T9).
 *
 *  These do not block and do not take a bus release. Starting a stream is a
 *  posted request: the head is already in PSRAM and playing, so the ARM has
 *  the whole of the head's duration -- a quarter of a second by default --
 *  to open the file and deliver its first chunk. Nothing has to move before
 *  the game can carry on.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"

u8 hx_music_status = 0;

/*  Which channels have a stream running. The pump must not touch any other:
 *  writing the guard arms it, and an armed guard with nobody publishing to
 *  it holds that channel's ring at zero for ever.  */
static u16 strm_live = 0;

static void put24(volatile u8 *p, u32 v) {
    p[0] = (u8)v;
    p[1] = (u8)(v >> 8);
    p[2] = (u8)(v >> 16);
}

static void post(u16 op) {
    HX_STRM_OP  = (u8)op;
    HX_STRM_ACK = 0;
    /*  The sequence goes LAST, always. The ARM takes a changed sequence as
     *  "the rest of this block is ready", so bumping it before the fields
     *  were written would hand it a half-filled request -- and a stream
     *  started on a half-filled request reads from wherever the stale bytes
     *  point.  */
    HX_STRM_SEQ = (u8)(HX_STRM_SEQ + 1);
}

void hx_music(u16 slot, u16 chan, const char *path,
              u32 data_off, u32 data_bytes, u32 loop_bytes,
              u32 ring_base, u16 ring_log2,
              u16 span, u16 stride, u16 looping, u16 prio) {
    u16 i;

    HX_STRM_SLOT   = (u8)slot;
    HX_STRM_CHAN   = (u8)chan;
    HX_STRM_FLAGS  = (u8)(looping ? 1 : 0);
    HX_STRM_PRIO   = (u8)prio;
    HX_STRM_RLOG2  = (u8)ring_log2;
    put24(HX_STRM_RBASE, ring_base);
    put24(HX_STRM_DOFF,  data_off);
    put24(HX_STRM_DLEN,  data_bytes);
    put24(HX_STRM_LOOP,  loop_bytes);
    HX_STRM_SPAN   = span;
    HX_STRM_STRIDE = stride;

    for (i = 0; i < 47 && path[i]; i++) HX_STRM_PATH[i] = path[i];
    HX_STRM_PATH[i] = 0;

    strm_live |= (u16)(1 << (chan & 15));
    post(HX_STRM_START);
}

void hx_music_stop(u16 slot) {
    HX_STRM_SLOT = (u8)slot;
    post(HX_STRM_STOP);
}

void hx_music_stop_all(void) {
    strm_live = 0;
    post(HX_STRM_ALLOFF);
}

void hx_stream_pump(void) {
    u16 ch;
    volatile u8 *r;
    u8 s0, s1;
    u32 pos;

    for (ch = 0; ch < 4; ch++) {
        if (!(strm_live & (1 << ch))) continue;
        r = HX_RELAY(ch);

        /*  Read, VALIDATE, then commit -- in that order, which the first
         *  version got wrong. The ARM writes the three guard bytes one at a
         *  time, so a read landing mid-write sees a mixture; the old code
         *  spotted that afterwards, having already handed the value to the
         *  core. A torn value that reads HIGH lets the core read ring
         *  samples the ARM has not written yet, which is audible noise --
         *  and it is noise on a single mono lane too, which is how it was
         *  finally caught.
         *
         *  An odd sequence means a write is in flight; a changed sequence
         *  means one happened while we read. Either way, skip this frame.
         *  The guard only ever rises, so a frame of staleness costs nothing
         *  -- the core is simply held slightly further back.  */
        s0 = r[3];
        if (s0 & 1) continue;
        pos = (u32)r[0] | ((u32)r[1] << 8) | ((u32)r[2] << 16);
        s1 = r[3];
        if (s1 != s0) continue;

        HX_MIX_CHSEL   = (u8)ch;
        HX_MIX_GUARD_L = (u8)pos;
        HX_MIX_GUARD_M = (u8)(pos >> 8);
        HX_MIX_GUARD_H = (u8)(pos >> 16);   /* commits */

        /*  And hand the filler's position back. Selecting the channel
         *  invalidates the readout, so wait for the filler to pass; it
         *  takes microseconds.  */
        while (!(HX_MIX_RDVALID & 1)) { }
        pos = (u32)HX_MIX_RDPOS_L
            | ((u32)HX_MIX_RDPOS_M << 8)
            | ((u32)HX_MIX_RDPOS_H << 16);
        r[4] = (u8)pos;
        r[5] = (u8)(pos >> 8);
        r[6] = (u8)(pos >> 16);
    }
}

u16 hx_music_done(void) {
    if (HX_STRM_ACK != HX_STRM_SEQ) return 0;
    hx_music_status = HX_STRM_STATUS;
    return 1;
}
