/* ============================================================
 *  hx_frame.h -- the frame calls, the data region and collision
 *  (docs/sram-collision-sfx.md, step 2).
 *
 *  A frame, with the actors moved to their new places at the end of the
 *  last one and everything the logic reads describing those places:
 *
 *    hx_wait_vblank();          the NMI put up last frame's OAM
 *    r = hx_frame_begin();      the short release (only if there is PSRAM
 *                               work): queued copies into the data region,
 *                               then the APU ports; latches last frame's
 *                               collision results if they are complete
 *    ... logic: reads the results (HX_AE_RES), moves the actors ...
 *    hx_frame_end();            GO: the engine sorts and draws OAM, then
 *                               collides (if on), alongside the vblank wait
 *
 *  The data region ($2D000-$7DFFF of the cart SRAM; core rev 0.59 keeps the
 *  sound records in $7E000-$7FFFF) is the game's: every
 *  load says where it goes, and nothing here allocates on its own. The
 *  stack (hx_data_alloc / mark / release) is an optional helper, the same
 *  one the SFX bank uses.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef HX_FRAME_H
#define HX_FRAME_H

#include "hx_bank.h"

/* ---- the frame ---- */
u16  hx_frame_begin(void);      /* HX_FB_* */
/* waits for the engine to be idle, then GO: a macro, no call */
#define hx_frame_end()  do { while (HX_AE_STATUS & HX_AE_BUSY) ; HX_AE_CMD = HX_AE_GO; } while (0)
void hx_ae_start(void);         /* first GO, waits for it, and OAM comes from the engine from then on */
void hx_frame_budget(u16 bytes);    /* copy bytes per hx_frame_begin; 0 = the default */

#define HX_FB_RESULTS  0x01     /* last frame's collision results are complete, and latched */
#define HX_FB_PENDING  0x02     /* copies still queued after this one */
#define HX_FB_STUCK    0x04     /* a copy never finished: the data region may be short of it */
#define HX_FRAME_BUDGET_DEFAULT 4096    /* ~310 us at the measured 13.2 MB/s */

/* the APU ports, $2140-$2143: the latest value for each port, written by
 * the next hx_frame_begin (only the ports that changed) */
void hx_apu_cmd(u16 port, u16 val);

/* ---- the data region: the 65816 places everything ---- */
#define HX_DATA_BASE   HX_BANK_BASE
#define HX_DATA_END    HX_BANK_END     /* exclusive */

u16  hx_data_load(const char *path, u32 file_off, u32 len, u32 sram_dst);   /* SD -> SRAM now (LOAD2, no release) */
u16  hx_data_copy(u32 psram_src, u32 sram_dst, u16 len);   /* queued for hx_frame_begin; 0 = the queue is full */
u16  hx_data_pending(void);     /* copies not done yet */
void hx_data_flush(void);       /* every queued copy now, in one longer release (a level load) */
void hx_data_reset(void);       /* the queue dropped, the stack back to the kept copies' end (the FMV players call it) */
u32  hx_data_alloc(u32 len);    /* the stack: 4-byte aligned; 0 when it doesn't fit */
#define hx_data_mark()       hx_bank_mark()
#define hx_data_release(m)   hx_bank_release(m)
#define hx_data_free()       hx_bank_free()

#define HX_DATA_QUEUE  8        /* copies queued at once */

/* ---- collision ---- */
void hx_collide(u16 on);        /* 0: GO only draws (core rev 0.39, $3C21 bit 2) */

/* an actor's frame descriptor in the data region; a macro, so a constant
 * slot is two long stores */
#define hx_actor_mask(a, at)  (hx_act[a].frame = (u16)(at), hx_act[a].frame_hi = (u8)((at) >> 16))

#endif
