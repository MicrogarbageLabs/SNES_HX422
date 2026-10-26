/* ============================================================
 *  hx422_int.h -- the runtime's own calls and the bring-up ROMs': the slow
 *  or raw ways to do what a game does with the fast ones (hx422.h,
 *  hx_audio.h).
 *
 *    hx_load      a raw release LOAD; hx_asset_load / _at wait for a
 *                 running command first (hx_cmd.h)
 *    hx_read      three releases with hx_open/hx_close where
 *                 hx_asset_load_at is one
 *    hx_move      the mover now, the 65816 parked; hx_data_copy queues it
 *                 for hx_frame_begin's budget (hx_frame.h)
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef HX422_INT_H
#define HX422_INT_H

#include "hx422.h"

/* hx_load parks the 65816 in WRAM while the ARM copies a file into PSRAM
 * with the bus-seizing SD DMA, from file offset hx_load_off (then set back
 * to 0), and returns once DONE is posted. */
u16 hx_load(const char *path, u32 dst, u32 len);   /* 0 = OK */

/* file -> PSRAM through an open slot (a game uses hx_asset_load_at: one release, not three) */
u16 hx_read(u16 slot, u32 offset, u32 dst, u32 len);    /* file -> PSRAM, SD DMA */

/* ---- the mover (core rev 0.38; docs/sram-collision-sfx.md) ----
 *  Copies PSRAM into the cart SRAM (the second bus), parked in a WRAM
 *  routine for the few hundred microseconds it takes: a short release with
 *  no ARM round trip. A PSRAM byte address is the SNES's ($40:0000 is
 *  0x400000, $C0:0000 is 0x000000); the length rounds down to even and the
 *  source's bit 0 is ignored. The game's own IRQ handler must not run from
 *  PSRAM during a move (the vblank handler is kept off it).
 */
void hx_move(u32 psram_src, u32 sram_dst, u16 len);
extern u8 hx_move_stuck;       /* 1 = the last move never reported finished */
#define HX_MV_BUSY     (*(volatile u8 *)0x003C18)   /* bit 0 */
#define HX_MV_RETRIES  (*(volatile u8 *)0x003C19)   /* PSRAM reads the SD DMA interrupted, wraps */
#define HX_MV_MOVED    (*(volatile u16 *)0x003C1A)  /* bytes the last move wrote */
#define HX_MV_CLOCKS   ((volatile u8 *)0x003C1C)    /* 4 bytes: 96 MHz clocks the last move took */

extern u32 hx_load_off;        /* hx_load's file offset, used once then 0 */

#endif
