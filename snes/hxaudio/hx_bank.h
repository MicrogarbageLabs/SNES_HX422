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
 *  An FMV overwrites the second bus from $28000. To get the bank back
 *  afterwards without the card, keep a copy in PSRAM: hx_sfx_load_kept
 *  (hx_sfx.h) loads a sound through PSRAM and remembers where, and
 *  hx_bank_keep remembers any other copy the game made with hx_data_copy.
 *  At the FMV's end the player calls hx_bank_restore, which copies them
 *  all back (the mover, about 13 MB/s: 300 KB in ~23 ms, one release). The FMV players leave the stack
 *  at the end of the highest kept copy, so what was kept keeps its place.
 *
 *    $00000  music head   80 KB   the song's first 464 ms (hx_music_load)
 *    $14000  music ring   80 KB   lane 0
 *    $28000  voice ring   20 KB   lane 1: 464 ms of 22 kHz mono
 *    $2D000  data region 332 KB   hx_data_* / hx_sfx_load
 *
 *  (Core revs 0.39-0.42 kept $2D000-$38FFF for the PSRAM sound effects'
 *  rings and started the region at $39000.)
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
#define HX_BANK_END     0x7E000UL       /* core rev 0.59: the sound records are above */
#define HX_RECS_BASE    0x7E000UL       /* 256 handles x 32 bytes, the mixer's; the 65816
                                          writes them through $3C68-$3C6D, never here */

void hx_bank_reset(void);                   /* empty: everything goes */
u32  hx_bank_mark(void);                    /* the top, to release back to */
void hx_bank_release(u32 mark);             /* drop everything loaded since mark */
u32  hx_bank_free(void);                    /* bytes left */


/* copies to restore after an FMV: len bytes from PSRAM to the second bus
   (even addresses; the mover moves words) */
#define HX_KEEP_MAX     32
u16  hx_bank_keep(u32 psram_src, u32 sram_dst, u32 len);   /* 0 if the list is full */
void hx_bank_restore(void);                 /* every kept copy, now (blocks: one release) */
u32  hx_bank_kept_top(void);                /* the end of the highest kept copy (HX_BANK_BASE if none) */

#endif
