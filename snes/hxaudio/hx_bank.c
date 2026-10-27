/* ============================================================
 *  hx_bank.c -- the SFX bank: a stack on the second bus.
 *
 *  Only sizes are kept. The 65816 can't read the memory, and doesn't
 *  need to: WAVINFO says how big each file's audio is, and that's all
 *  the bookkeeping there is.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx_audio.h"
#include "hx_audio_hw.h"
#include "hx_internal.h"

u32 hx_bank_top;
u32 hx_kp_src[HX_KEEP_MAX], hx_kp_dst[HX_KEEP_MAX], hx_kp_len[HX_KEEP_MAX];
u16 hx_kp_n, hx_kx, hx_ky;              /* (816-tcc: index through globals) */

void hx_bank_reset(void) {
    hx_bank_top = HX_BANK_BASE;
    hx_kp_n = 0;
}

u32 hx_bank_mark(void) {
    return hx_bank_top;
}

void hx_bank_release(u32 mark) {
    u16 i;
    if (mark < HX_BANK_BASE || mark > hx_bank_top) return;
    hx_bank_top = mark;
    hx_ky = 0;                          /* the kept copies above the mark go too */
    for (i = 0; i < hx_kp_n; i++) {
        hx_kx = i;
        if (hx_kp_dst[hx_kx] < mark) {
            hx_kp_src[hx_ky] = hx_kp_src[hx_kx];
            hx_kp_dst[hx_ky] = hx_kp_dst[hx_kx];
            hx_kp_len[hx_ky] = hx_kp_len[hx_kx];
            hx_ky++;
        }
    }
    hx_kp_n = hx_ky;
}

u16 hx_bank_keep(u32 psram_src, u32 sram_dst, u32 len) {
    if (hx_kp_n == HX_KEEP_MAX) return 0;
    hx_kx = hx_kp_n;
    hx_kp_src[hx_kx] = psram_src;
    hx_kp_dst[hx_kx] = sram_dst;
    hx_kp_len[hx_kx] = (len + 1UL) & 0xFFFFFFFEUL;
    hx_kp_n++;
    return 1;
}

u32 hx_bank_kept_top(void) {
    u16 i;
    u32 top, e;
    top = HX_BANK_BASE;
    for (i = 0; i < hx_kp_n; i++) {
        hx_kx = i;
        e = (hx_kp_dst[hx_kx] + hx_kp_len[hx_kx] + 3UL) & 0xFFFFFFFCUL;
        if (e > top) top = e;
    }
    return top;
}

/* one kept copy, through the queue in pieces it takes, then all at once */
static void copy_now(u32 s, u32 d, u32 len) {
    u16 n;
    while (len) {
        n = (len > 0x8000UL) ? 0x8000 : (u16)len;
        if (!hx_data_copy(s, d, n)) { hx_data_flush(); continue; }   /* the queue was full */
        s += n;
        d += n;
        len -= n;
    }
    hx_data_flush();
}

void hx_bank_restore(void) {
    u16 i;
    for (i = 0; i < hx_kp_n; i++) {
        hx_kx = i;
        copy_now(hx_kp_src[hx_kx], hx_kp_dst[hx_kx], hx_kp_len[hx_kx]);
    }
}

/* the library's: a kept sound's first copy (hx_sfx.c) */
void hx_bank_copy_now(u32 s, u32 d, u32 len) {
    copy_now(s, d, len);
}

u32 hx_bank_free(void) {
    return HX_BANK_END - hx_bank_top;
}

u16 hx_bank_load(const char *path, u32 file_off, u32 len, u32 *at) {
    u16 st;
    u32 room;
    room = (len + 3UL) & 0xFFFFFFFCUL;
    if (room > hx_bank_free()) return HX_ST_NOSPACE;
    hx_cmd_wait();
    hx_cmd_path(path);
    HX_BLK(20) = 1;                     /* buffered: any file offset */
    hx_cmd_put32(4, file_off);
    hx_cmd_put24(8, hx_bank_top);
    hx_cmd_put24(11, len);
    hx_cmd_submit(HX_OP_LOAD2);
    st = hx_cmd_wait();
    if (st) return st;
    *at = hx_bank_top;
    hx_bank_top += room;
    return HX_OK;
}
