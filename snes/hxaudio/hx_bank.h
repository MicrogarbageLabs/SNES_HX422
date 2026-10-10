/* ============================================================
 *  hx_bank.h -- the second bus (512 KB SRAM) and its SFX bank.
 *
 *  The 65816 never sees this memory. The game decides what goes where,
 *  and the bank is the part it fills: a stack from $2D000 up. Loads go
 *  on top; a mark taken before a scene's sounds lets the scene drop them
 *  all at once, and what was loaded before the mark (the sounds every
 *  scene uses) stays put.
 *
 *    $00000  music head   80 KB   the song's first 464 ms (hx_music_load)
 *    $14000  music ring   80 KB   lane 0
 *    $28000  voice ring   20 KB   lane 1: 464 ms of 22 kHz mono
 *    $2D000  SFX bank    332 KB   hx_sfx_load / hx_bank_load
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
#define HX_BANK_BASE    0x2D000UL
#define HX_BANK_END     0x80000UL

void hx_bank_reset(void);                   /* empty: everything goes */
u32  hx_bank_mark(void);                    /* the top, to release back to */
void hx_bank_release(u32 mark);             /* drop everything loaded since mark */
u32  hx_bank_free(void);                    /* bytes left */

/* a span of a file onto the top (4-byte aligned); *at gets where it went */
u16  hx_bank_load(const char *path, u32 file_off, u32 len, u32 *at);   /* blocks */

#endif
