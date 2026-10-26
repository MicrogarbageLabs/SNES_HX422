/* ============================================================
 *  hx_cmd.c -- the command block, shared with the runtime.
 *
 *  The sequence number is the runtime's own (hx_seq): releases and PING
 *  bump it too, so every command the ARM sees has a number one past the
 *  last, whoever sent it. Commands here go by the sequence (the ARM runs
 *  one when the number changes); releases go by the BUSY sentinel.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx_audio.h"
#include "hx_audio_hw.h"
#include "hx_internal.h"

extern u8 hx_seq;               /* hxrt.asm */

u16 hx_cmd_pending;             /* a command is out */
u16 hx_cmd_pend_op;
u16 hx_cmd_pend_seq;
u16 hx_cmd_last;                /* the status of the last one to finish */
u8  hx_cmd_op_status[16];       /* ... and of the last of each op */
u32 hx_cmd_t0;

static void finish(u16 status) {
    hx_cmd_pending = 0;
    hx_cmd_last = status;
    hx_cmd_op_status[hx_cmd_pend_op & 15] = (u8)status;
}

u16 hx_cmd_busy(void) {
    if (!hx_cmd_pending) return 0;
    if (HX_BLK(2) == (u8)hx_cmd_pend_seq) { finish(HX_BLK(3)); return 0; }
    if (hx_ticks() - hx_cmd_t0 > 10000000UL) { finish(HX_ST_TIMEOUT); return 0; }
    return 1;
}

u16 hx_cmd_wait(void) {
    while (hx_cmd_busy()) ;
    return hx_cmd_last;
}

u16 hx_cmd_submit(u16 op) {
    u8 seq;
    HX_BLK(3) = 0;
    HX_BLK(1) = (u8)op;
    seq = (u8)(hx_seq + 1);
    hx_seq = seq;
    hx_cmd_pend_op = op;
    hx_cmd_pend_seq = seq;
    hx_cmd_pending = 1;
    hx_cmd_t0 = hx_ticks();
    HX_BLK(0) = seq;                     /* last: this submits it */
    return seq;
}

u16 hx_cmd_done(u16 seq) {
    hx_cmd_busy();
    return (u16)!(hx_cmd_pending && hx_cmd_pend_seq == seq);
}

u16 hx_cmd_status_of(u16 op) {
    return hx_cmd_op_status[op & 15];
}

void hx_cmd_path(const char *path) {
    u16 i;
    for (i = 0; i < 31 && path[i]; i++) HX_BLK(32 + i) = (u8)path[i];
    for (; i < 32; i++) HX_BLK(32 + i) = 0;
}

void hx_cmd_put24(u16 at, u32 v) {
    HX_BLK(at) = (u8)v; HX_BLK(at + 1) = (u8)(v >> 8); HX_BLK(at + 2) = (u8)(v >> 16);
}

void hx_cmd_put32(u16 at, u32 v) {
    hx_cmd_put24(at, v);
    HX_BLK(at + 3) = (u8)(v >> 24);
}

u32 hx_cmd_get32(u16 at) {
    return (u32)HX_BLK(at) | ((u32)HX_BLK(at + 1) << 8)
         | ((u32)HX_BLK(at + 2) << 16) | ((u32)HX_BLK(at + 3) << 24);
}

u16 hx_wav_info(const char *path, hx_wav *w) {
    u16 st;
    hx_cmd_wait();
    hx_cmd_path(path);
    hx_cmd_submit(HX_OP_WAVINFO);
    st = hx_cmd_wait();
    if (st) return st;
    w->data_off    = hx_cmd_get32(4);
    w->size        = hx_cmd_get32(24);
    w->rate        = (u32)HX_BLK(8) | ((u32)HX_BLK(9) << 8) | ((u32)HX_BLK(10) << 16);
    w->channels    = HX_BLK(21);
    w->bits        = HX_BLK(22);
    w->fmt         = HX_BLK(23);
    w->block_align = (u16)HX_BLK(11) | ((u16)HX_BLK(12) << 8);
    w->frames      = hx_cmd_get32(28);
    return HX_OK;
}

u16 hx_asset_load(const char *path, u32 psram, u32 len) {
    hx_cmd_wait();
    return hx_load(path, psram, len);
}

u16 hx_asset_load_at(const char *path, u32 file_off, u32 psram, u32 len) {
    hx_cmd_wait();
    hx_load_off = file_off;             /* hx_load uses it once */
    return hx_load(path, psram, len);
}
