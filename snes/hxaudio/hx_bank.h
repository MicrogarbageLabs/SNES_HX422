/* ============================================================
 *  hx_bank.h -- the second bus (512 KB SRAM), its data region and the
 *  stack that fills it.
 *
 *  The 65816 never sees this memory. The game decides what goes where:
 *  the data region holds resident sound effects, collision masks and any
 *  other engine data, loaded by pointer (hx_frame.h). The stack here is
 *  the optional helper: loads go on top; a mark taken before a scene's
 *  data lets the scene drop it all at once, and what was loaded before
 *  the mark (what every scene uses) stays put.
 *
 *    $00000  music head   80 KB   the song's first 464 ms (hx_music_load)
 *    $14000  music ring   80 KB   lane 0
 *    $28000  voice ring   20 KB   lane 1: 464 ms of 22 kHz mono
 *    $2D000  SFX rings    48 KB   12 x 4 KB, the PSRAM voices (step 3; unused yet)
 *    $39000  data region 284 KB   hx_data_* / hx_sfx_load / hx_bank_load
 *
 *  (Until 2026-10-23 the bank started at $2D000.)
 *
 *  To check a range is intact, sum it on the FPGA: hxrt/b2sum.h.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef HX_BANK_H
#define HX_BANK_H

#include "hx_cmd.h"

#define HX_HEAD_BASE    0x00000UL
#define HX_HEAD_BYTES   81920UL
#define HX_MRING_BASE   0x14000UL
#define HX_MRING_BYTES  81920UL
#define HX_VRING_BASE   0x28000UL
#define HX_VRING_BYTES  20480UL
#define HX_SFXRING_BASE 0x2D000UL
#define HX_SFXRING_BYTES 49152UL
#define HX_BANK_BASE    0x39000UL
#define HX_BANK_END     0x80000UL

void hx_bank_reset(void);                   /* empty: everything goes */
u32  hx_bank_mark(void);                    /* the top, to release back to */
void hx_bank_release(u32 mark);             /* drop everything loaded since mark */
u32  hx_bank_free(void);                    /* bytes left */
extern u32 hx_bank_top;                     /* the stack's top */

/* a span of a file onto the top (4-byte aligned); *at gets where it went */
u16  hx_bank_load(const char *path, u32 file_off, u32 len, u32 *at);   /* blocks */

#endif
