/* ============================================================
 *  hx_frame.c -- the frame calls, the data region's copy queue, and
 *  collision on or off (hx_frame.h).
 *
 *  The copies run through the mover (hx_move, core rev 0.38): each one is
 *  its own short release, the 65816 parked in WRAM while the mover reads
 *  PSRAM. A copy bigger than the frame's budget goes in pieces over the
 *  next frames, oldest first.
 *
 *  816-tcc: the queue is indexed through a global (hx_fq), and the APU
 *  ports are written by constant address, one by one: a constant address
 *  plus a variable index lands in a garbage bank.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx_audio.h"
#include "hx_audio_hw.h"
#include "hx_internal.h"

u32 hx_q_src[HX_DATA_QUEUE], hx_q_dst[HX_DATA_QUEUE];
u16 hx_q_len[HX_DATA_QUEUE];
u16 hx_q_head, hx_q_tail, hx_q_n, hx_fq;
u16 hx_fbudget;                         /* 0 = HX_FRAME_BUDGET_DEFAULT */
u8  hx_apu_v0, hx_apu_v1, hx_apu_v2, hx_apu_v3, hx_apu_dirty;

#define APU0  (*(volatile u8 *)0x002140)
#define APU1  (*(volatile u8 *)0x002141)
#define APU2  (*(volatile u8 *)0x002142)
#define APU3  (*(volatile u8 *)0x002143)

/* the queue, oldest first: budget bytes at most, or all of it */
static void run_copies(u16 all, u16 budget) {
    u16 n;
    u32 s, d;
    budget &= 0xFFFE;
    while (hx_q_n && (all || budget)) {
        hx_fq = hx_q_head;
        n = hx_q_len[hx_fq];
        if (!all && n > budget) n = budget;
        s = hx_q_src[hx_fq];
        d = hx_q_dst[hx_fq];
        hx_move(s, d, n);
        if (hx_move_stuck) return;      /* left queued; hx_frame_begin reports it */
        if (!all) budget -= n;
        hx_q_src[hx_fq] = s + n;
        hx_q_dst[hx_fq] = d + n;
        hx_q_len[hx_fq] -= n;
        if (!hx_q_len[hx_fq]) {
            hx_q_head = (hx_q_head + 1) & (HX_DATA_QUEUE - 1);
            hx_q_n--;
        }
    }
}

u16 hx_frame_begin(void) {
    u16 r;
    r = 0;
    if (hx_q_n) run_copies(0, hx_fbudget ? hx_fbudget : HX_FRAME_BUDGET_DEFAULT);
    if (hx_apu_dirty) {
        if (hx_apu_dirty & 1) APU0 = hx_apu_v0;
        if (hx_apu_dirty & 2) APU1 = hx_apu_v1;
        if (hx_apu_dirty & 4) APU2 = hx_apu_v2;
        if (hx_apu_dirty & 8) APU3 = hx_apu_v3;
        hx_apu_dirty = 0;
    }
    if (HX_AE_STATUS & HX_AE_RES_READY) {
        HX_AE_CMD = HX_AE_LATCH_RES;
        r |= HX_FB_RESULTS;
    }
    if (hx_q_n) r |= HX_FB_PENDING;
    if (hx_move_stuck) r |= HX_FB_STUCK;
    return r;
}

void hx_frame_budget(u16 bytes) {
    hx_fbudget = bytes;
}

void hx_apu_cmd(u16 port, u16 val) {
    switch (port) {
    case 0: hx_apu_v0 = (u8)val; hx_apu_dirty |= 1; break;
    case 1: hx_apu_v1 = (u8)val; hx_apu_dirty |= 2; break;
    case 2: hx_apu_v2 = (u8)val; hx_apu_dirty |= 4; break;
    case 3: hx_apu_v3 = (u8)val; hx_apu_dirty |= 8; break;
    default: break;
    }
}

/* ---- the data region ---- */

u16 hx_data_load(const char *path, u32 file_off, u32 len, u32 sram_dst) {
    if (sram_dst < HX_DATA_BASE || sram_dst + len > HX_DATA_END) return HX_ST_RANGE;
    hx_cmd_wait();
    hx_cmd_path(path);
    HX_BLK(20) = 1;                     /* buffered: any file offset */
    hx_cmd_put32(4, file_off);
    hx_cmd_put24(8, sram_dst);
    hx_cmd_put24(11, len);
    hx_cmd_submit(HX_OP_LOAD2);
    return hx_cmd_wait();
}

u16 hx_data_copy(u32 psram_src, u32 sram_dst, u16 len) {
    len &= 0xFFFE;
    if (!len) return 1;
    if (hx_q_n == HX_DATA_QUEUE) return 0;
    hx_fq = hx_q_tail;
    hx_q_src[hx_fq] = psram_src;
    hx_q_dst[hx_fq] = sram_dst;
    hx_q_len[hx_fq] = len;
    hx_q_tail = (hx_q_tail + 1) & (HX_DATA_QUEUE - 1);
    hx_q_n++;
    return 1;
}

u16 hx_data_pending(void) {
    return hx_q_n;
}

void hx_data_flush(void) {
    run_copies(1, 0);
}

void hx_data_reset(void) {
    hx_q_head = 0;
    hx_q_tail = 0;
    hx_q_n = 0;
    hx_bank_top = hx_bank_kept_top();   /* what was kept keeps its place (hx_bank_restore) */
}

u32 hx_data_alloc(u32 len) {
    u32 at, room;
    room = (len + 3UL) & 0xFFFFFFFCUL;
    if (room > hx_bank_free()) return 0;
    at = hx_bank_top;
    hx_bank_top += room;
    return at;
}

/* ---- collision ---- */

void hx_collide(u16 on) {
    if (on) HX_AE_OPTS = HX_AE_OPTS & ~HX_AE_OPT_NO_COLLIDE;
    else    HX_AE_OPTS = HX_AE_OPTS | HX_AE_OPT_NO_COLLIDE;
}

void hx_ae_start(void) {
    u16 n;
    hx_frame_end();
    for (n = 0; n < 30 && !(HX_AE_STATUS & HX_AE_OAM_READY); n++) hx_wait_vblank();
    if (!(HX_AE_STATUS & HX_AE_OAM_READY)) hx_fail("ENGINE NEVER READY", HX_AE_STATUS);
    hx_ae_oam(1);
}
