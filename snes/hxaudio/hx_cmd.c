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

u16  hx_core_run(void);         /* release.asm */
void hx_init(void);            /* hxrt.asm */

u16 hx_core_swap(const char *name, u16 *ms) {
    u16 s;
    hx_cmd_wait();
    hx_cmd_path(name);
    s = hx_core_run();
    *ms = (u16)HX_BLK(6) | ((u16)HX_BLK(7) << 8);
    hx_init();                          /* even if refused: NMI went off */
    return s;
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

/* ---- a graphics file into the PPU: its size, then PSRAM's free space as
 *      the stepping stone, given straight back ---- */

static u16 hx_load_ppu(const char *path, u16 to, u16 cgram) {
    u32 len, p, mark;
    u16 st;
    st = hx_open(0, path, HX_READ);
    if (st) return st;
    len = hx_size();
    hx_close(0);
    if (len == 0 || len > 0x10000UL) return HX_ST_RANGE;
    mark = hx_psram_mark(HX_PSRAM_FAST);
    p = hx_psram_alloc(HX_PSRAM_FAST, len);
    if (!p) return HX_ST_RANGE;
    st = hx_asset_load(path, p, len);
    if (!st) {
        if (cgram) hx_cgram(to, (u32) hx_psram_ptr(p), (u16) len);
        else hx_vram(to, (u32) hx_psram_ptr(p), (u16) len);
    }
    hx_psram_release(HX_PSRAM_FAST, mark);
    return st;
}

u16 hx_load_vram(const char *path, u16 vaddr) { return hx_load_ppu(path, vaddr, 0); }
u16 hx_load_cgram(const char *path, u16 index) { return hx_load_ppu(path, index, 1); }

/* ---- PSRAM placement: two stacks, as used bytes from each base (0 =
 *      empty, so a cleared .bss needs no init) ---- */

static u32 hx_ps_used_f, hx_ps_used_b;

static u32 ps_base(u16 arena) {
    if (arena) return HX_PSRAM_BULK_BASE;
    return HX_PSRAM_FAST_BASE;
}

static u32 ps_used(u16 arena) {        /* if/else, not a 32-bit ?: (816-tcc) */
    if (arena) return hx_ps_used_b;
    return hx_ps_used_f;
}

static u32 ps_size(u16 arena) {
    if (arena) return HX_PSRAM_BULK_END - HX_PSRAM_BULK_BASE;
    return HX_PSRAM_FAST_END - HX_PSRAM_FAST_BASE;
}

u32 hx_psram_alloc(u16 arena, u32 len) {
    u32 used, at, room, skip;
    used = ps_used(arena);
    room = (len + 3UL) & 0xFFFFFFFCUL;  /* not ~3UL: 816-tcc flips only the low word */
    at = ps_base(arena);
    at += used;                         /* not base + used in one go: the bank goes */
    skip = 0;
    if (room <= 0x10000UL) {            /* nested, not &&: a 32-bit compare there inverts */
        if ((at & 0xFFFFUL) + room > 0x10000UL) skip = 0x10000UL - (at & 0xFFFFUL);
    }
    if (used + skip + room > ps_size(arena)) return 0;
    at += skip;
    used += skip + room;
    if (arena) hx_ps_used_b = used; else hx_ps_used_f = used;
    return at;
}

u32 hx_psram_free(u16 arena) {
    return ps_size(arena) - ps_used(arena);
}

u32 hx_psram_mark(u16 arena) {
    u32 at;
    at = ps_base(arena);
    at += ps_used(arena);
    return at;
}

void hx_psram_release(u16 arena, u32 mark) {
    u32 base;
    base = ps_base(arena);
    if (mark < base) return;
    mark -= base;
    if (arena) {
        if (mark <= hx_ps_used_b) hx_ps_used_b = mark;
    } else {
        if (mark <= hx_ps_used_f) hx_ps_used_f = mark;
    }
}

void hx_psram_reset(void) {
    hx_ps_used_f = 0;
    hx_ps_used_b = 0;
}

u8 *hx_psram_ptr(u32 p) {
#ifdef HX_WINDOWS
    if (p >= 0x800000UL) {                  /* only there through the window */
        p &= 0x1FFFFFUL;
        p |= 0xE00000UL;
    }
#endif
    if (p < 0x400000UL) p |= 0xC00000UL;    /* the fast range is $C0-$FF */
    return (u8 *)p;
}

u32 hx_psram_addr(const void *p) {
    u32 a;
    a = (u32) p;
#ifdef HX_WINDOWS
    if (a >= 0xE00000UL) {
        a &= 0x1FFFFFUL;
        a += HX_WIN_PSRAM(HX_WIN);
        return a;
    }
#endif
    if (a >= 0xC00000UL) a -= 0xC00000UL;
    return a;
}
