/* ============================================================
 *  hx422_lanes.h -- the two-stage path from the card to a stream lane.
 *
 *  SD  --->  ARM SRAM ring  --DMA/SPI-->  stream lane  --->  filler
 *            (12 KB, 139 ms)              (1024 samples, 23.2 ms)
 *
 *  Two stages because they absorb different things, and that separation is
 *  the whole point of the rework (docs/t9-rework.md):
 *
 *    the SRAM ring absorbs SD LATENCY -- a read that stalls 100 ms
 *    the lane absorbs the ARM's SERVICE JITTER -- the gap between ticks
 *
 *  They must also run independently. Both stages in one game-loop pass is
 *  what the first draft did, and a stall in stage 1 then paused stage 2:
 *  the ring can hold 139 ms and it does not help, because during the stall
 *  nothing is draining it. So stage 1 runs in the game loop and stage 2 in
 *  SysTick, and this module holds only the bookkeeping that keeps them
 *  honest about each other.
 *
 *  THERE IS NO GUARD. The lane's write pointer is a by-product of writing
 *  it, counted in the FPGA, so nothing has to be published and nothing can
 *  tear, lag or come up uninitialised -- which the old $2BA0 relay did,
 *  three separate times on the cart.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef HX422_LANES_H
#define HX422_LANES_H

#include <stdint.h>

#define HX422_LANES        2
#define HX422_LANE_SAMPLES 1024u          /* per lane, in the FPGA */

/*  12 KB a lane: 139 ms at 44.1 kHz mono, and with the lane's 23.2 ms that
 *  is 162 ms against a 100 ms worst-case SD read. Two of them take 24 KB of
 *  the 40.2 KB of ARM SRAM free, leaving ~16 KB for stack and heap.
 *
 *  NOT a power of two, deliberately. The power-of-two rule belongs to the
 *  LANE, because the core wraps a ring by mask -- this ring is wrapped in
 *  software, by comparison, so it can be whatever size the budget wants.
 *  Rounding it down to 8 KB to get a mask would cost 46 ms for nothing.  */
/*  18,000 bytes = 9,000 samples = 204 ms at 44.1 kHz, per lane.
 *
 *  Sized from the SRAM actually available, not chosen: .bss ended at
 *  0x2000BF94 with 16,492 bytes to the top of RAM, and dropping
 *  HX422_STREAM_MAX from 4 to 2 returns another 1,104 from hx_sfil. Taking
 *  11,424 of that leaves about 6.1 KB for stack, which the STKFREE readout
 *  now measures rather than assumes -- the heap stays unused at runtime
 *  because every printf in the tree is in bootldr, a separate binary.
 *
 *  Why 200 ms matters: the ring has to cover an SD stall, and a card that
 *  pauses to do internal housekeeping can take over 100 ms. 139 ms left no
 *  margin for that; this does. Not a power of two, which the arbiter
 *  accepts -- that constraint belonged to the core masking a PSRAM ring.  */
#define HX422_RING_BYTES   18000u

typedef struct {
    uint8_t  *ring;          /* HX422_RING_BYTES of ARM SRAM */

    /*  All three counters are ABSOLUTE and only ever increase. Differences
     *  between them are the fill levels, and a difference stays right
     *  across a 32-bit wrap where a comparison would read backwards -- the
     *  same reason the core's guard was a distance and not a "<".  */
    uint32_t  wr;            /* bytes the card has put in            */
    uint32_t  rd;            /* bytes the DMA has taken out          */
    uint32_t  lane_wr;       /* SAMPLES written into the lane        */

    uint8_t   lane;          /* which FPGA lane, 0 or 1              */
    uint8_t   active;
} Hx422Lane;

/*  ---- stage 1, from the game loop: how much the card may put in ----  */

/*  Free space in the ring, in bytes.  */
uint32_t hx422_lane_space(const Hx422Lane *l);

/*  Of that, how much is CONTIGUOUS from the write cursor -- a read lands in
 *  one memcpy or two, and the caller wants to know which.  */
uint32_t hx422_lane_run_in(const Hx422Lane *l);

/*  Where stage 1 should write next.  */
uint8_t *hx422_lane_wptr(Hx422Lane *l);

void hx422_lane_wrote(Hx422Lane *l, uint32_t bytes);

/*  ---- stage 2, from SysTick: how much the DMA may take out ----  */

/*  Bytes waiting in the ring.  */
uint32_t hx422_lane_fill(const Hx422Lane *l);

/*  How many bytes the LANE can accept, given where the filler has got to.
 *  lane_rd comes from STREAM_RDPOS over SPI -- the filler's own count, in
 *  the FPGA's clock domain, with nothing in between.  */
uint32_t hx422_lane_room(const Hx422Lane *l, uint32_t lane_rd);

/*  What one DMA burst should move: the smallest of what is waiting, what
 *  the lane can take, and what is contiguous in both the ring and the lane.
 *  Always a whole number of samples, because a lane holds samples and a
 *  half-written one must never be visible to the filler.  */
uint32_t hx422_lane_burst(const Hx422Lane *l, uint32_t lane_rd);

/*  Where that burst reads from, and the lane byte address it writes to.  */
uint8_t *hx422_lane_rptr(Hx422Lane *l);
uint16_t hx422_lane_addr(const Hx422Lane *l);

void hx422_lane_drained(Hx422Lane *l, uint32_t bytes);

/*  ---- lifecycle ----  */
void hx422_lane_open(Hx422Lane *l, uint8_t lane, uint8_t *ring);
void hx422_lane_close(Hx422Lane *l);

#endif /* HX422_LANES_H */
