/*  hxrt/jobs.c -- the copy engine's job queue (T9a).
 *
 *  A frame's engine window is the vblank handler's, and it is short. Every
 *  job the 65816 starts by hand spends some of that window on the 65816
 *  rather than on the engine: set six registers, poke the command, spin on
 *  busy, do it again. The walker removes the 65816 from that loop. The game
 *  posts a list during the frame and the handler starts the walk once; the
 *  core runs the entries back to back out of scratch.
 *
 *  The split matters for a reason that is not obvious: posting is writing
 *  scratch, which is fabric, so it is safe from the main loop at any time
 *  with the CPU running from PSRAM. Running is not -- the engine takes the
 *  PSRAM bus the way the SD DMA does, and the 65816 executing from PSRAM
 *  while it does that dies (T6, docs/bringup.md). That is why there is no
 *  "post and run it now" call here: the walk belongs to the handler.
 *
 *  The layout below is the walker's, not a choice: a count byte at scratch
 *  offset 0, then 16-byte entries from offset 16, each entry holding exactly
 *  the bytes the 65816 would otherwise have written into the registers.
 */
#include "hx422.h"

#define JOBS_COUNT   (HX_SCRATCH_MEM[0])
#define JOB_AT(i)    (HX_SCRATCH_MEM + 16 + ((i) << 4))

void hx_jobs_clear(void) {
    JOBS_COUNT = 0;
}

u16 hx_jobs_posted(void) {
    return (u16)JOBS_COUNT;
}

static u16 post(u16 cmd, u16 spaces, u32 dst, u32 src, u16 len, u16 fill) {
    volatile u8 *e;
    u16 n = (u16)JOBS_COUNT;

    if (n >= HX_JOBS_MAX) return 0;
    e = JOB_AT(n);

    e[0]  = (u8)cmd;
    e[1]  = (u8)spaces;
    e[2]  = (u8)src;   e[3] = (u8)(src >> 8);   e[4] = (u8)(src >> 16);
    e[5]  = (u8)dst;   e[6] = (u8)(dst >> 8);   e[7] = (u8)(dst >> 16);
    e[8]  = (u8)len;   e[9] = (u8)(len >> 8);
    e[10] = (u8)fill;

    /*  The count goes up only once the entry is whole. The handler can fire
     *  between any two of these writes, and a count that already promised an
     *  entry would have the walker run half-written registers.  */
    JOBS_COUNT = (u8)(n + 1);
    return 1;
}

u16 hx_job_copy(u16 dst_space, u32 dst, u16 src_space, u32 src, u16 len) {
    return post(1, (u16)((src_space & 3) | ((dst_space & 3) << 2)),
                dst, src, len, 0);
}

u16 hx_job_fill(u16 dst_space, u32 dst, u16 value, u16 len) {
    return post(2, (u16)((dst_space & 3) << 2), dst, 0, len, value);
}

void hx_jobs_at_vblank(void) {
    hx_jobs_go = 1;
}
