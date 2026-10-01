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

    post(HX_STRM_START);
}

void hx_music_stop(u16 slot) {
    HX_STRM_SLOT = (u8)slot;
    post(HX_STRM_STOP);
}

void hx_music_stop_all(void) {
    post(HX_STRM_ALLOFF);
}

u16 hx_music_done(void) {
    if (HX_STRM_ACK != HX_STRM_SEQ) return 0;
    hx_music_status = HX_STRM_STATUS;
    return 1;
}
