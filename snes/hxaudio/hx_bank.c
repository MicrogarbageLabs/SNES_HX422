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

u32 hx_bank_top;

void hx_bank_reset(void) {
    hx_bank_top = HX_BANK_BASE;
}

u32 hx_bank_mark(void) {
    return hx_bank_top;
}

void hx_bank_release(u32 mark) {
    if (mark >= HX_BANK_BASE && mark <= hx_bank_top) hx_bank_top = mark;
}

u32 hx_bank_free(void) {
    return HX_BANK_END - hx_bank_top;
}

u16 hx_bank_load(const char *path, u32 file_off, u32 len, u32 *at) {
    u16 st;
    u32 room;
    room = (len + 3UL) & ~3UL;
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
