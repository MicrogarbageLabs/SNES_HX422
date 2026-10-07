/* ============================================================
 *  hx422_lanes.c -- two-stage bookkeeping for the stream lanes.
 *
 *  Pure arithmetic, no platform. Host-tested by
 *  tools/hx422_lanes_test.c, because the interesting failures here are
 *  off-by-ones at a wrap and those are far cheaper to find on a PC than on
 *  a cart -- the same reason hx422_stream.c is built this way.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#include "hx422_lanes.h"

#define SBYTES 2u                        /* one sample, 16-bit mono */

static uint32_t umin(uint32_t a, uint32_t b) { return a < b ? a : b; }

void hx422_lane_open(Hx422Lane *l, uint8_t lane, uint8_t *ring) {
    l->ring    = ring;
    l->wr      = 0;
    l->rd      = 0;
    l->lane_wr = 0;
    l->lane    = lane;
    l->active  = 1;
}

void hx422_lane_close(Hx422Lane *l) {
    l->active = 0;
}

/*  ---- stage 1 ---------------------------------------------------------- */

uint32_t hx422_lane_space(const Hx422Lane *l) {
    /*  A difference of two monotonic counters, so this is right across a
     *  32-bit wrap. Written as a subtraction and not as a comparison of
     *  cursors for exactly that reason.  */
    return HX422_RING_BYTES - (l->wr - l->rd);
}

uint32_t hx422_lane_run_in(const Hx422Lane *l) {
    const uint32_t off = l->wr % HX422_RING_BYTES;
    return umin(hx422_lane_space(l), HX422_RING_BYTES - off);
}

uint8_t *hx422_lane_wptr(Hx422Lane *l) {
    return l->ring + (l->wr % HX422_RING_BYTES);
}

void hx422_lane_wrote(Hx422Lane *l, uint32_t bytes) {
    l->wr += bytes;
}

/*  ---- stage 2 ---------------------------------------------------------- */

uint32_t hx422_lane_fill(const Hx422Lane *l) {
    return l->wr - l->rd;
}

uint32_t hx422_lane_room(const Hx422Lane *l, uint32_t lane_rd) {
    /*  Samples the filler has not yet consumed, so the lane holds this
     *  many and can take the rest. lane_rd is the FILLER's count, read
     *  back over SPI; both are absolute, so again a difference.
     *
     *  A lane completely full must read as zero room and not as a full
     *  lane's worth -- which is what an unsigned difference gives, where a
     *  cursor comparison would have to special-case it.  */
    const uint32_t in_lane = l->lane_wr - lane_rd;
    if (in_lane >= HX422_LANE_SAMPLES) return 0;
    return (HX422_LANE_SAMPLES - in_lane) * SBYTES;
}

uint32_t hx422_lane_burst(const Hx422Lane *l, uint32_t lane_rd) {
    uint32_t n = umin(hx422_lane_fill(l), hx422_lane_room(l, lane_rd));

    /*  Contiguous in the ring: the DMA reads a flat block of SRAM, so a
     *  burst cannot straddle the ring's wrap.  */
    const uint32_t roff = l->rd % HX422_RING_BYTES;
    n = umin(n, HX422_RING_BYTES - roff);

    /*  And contiguous in the LANE: the FPGA address auto-increments and
     *  wraps across the whole buffer rather than within a lane, so a burst
     *  that ran off the end of lane 0 would continue into lane 1. Clamping
     *  here is what keeps the lanes separate -- the hardware does what the
     *  flat address says, and the bench checks that it does, so the clamp
     *  belongs on this side.  */
    const uint32_t loff = l->lane_wr % HX422_LANE_SAMPLES;
    n = umin(n, (HX422_LANE_SAMPLES - loff) * SBYTES);

    /*  Whole samples only. A lane holds 16-bit samples and the low byte is
     *  held in a register until its pair arrives, so stopping a burst
     *  between the two would leave that register holding a byte that
     *  belongs to a sample the filler may read before the rest of it
     *  exists.  */
    return n - (n % SBYTES);
}

uint8_t *hx422_lane_rptr(Hx422Lane *l) {
    return l->ring + (l->rd % HX422_RING_BYTES);
}

uint16_t hx422_lane_addr(const Hx422Lane *l) {
    /*  The lane's byte address as STREAM_ADDR wants it:
     *  {lane, sample[9:0], byte}. The write pointer is where the ARM got
     *  to, so this is simply where the next burst continues -- and because
     *  the FPGA address auto-increments, a burst split across ticks does
     *  not need it re-sent at all.  */
    const uint32_t off = l->lane_wr % HX422_LANE_SAMPLES;
    return (uint16_t)(((uint32_t)l->lane << 11) | (off * SBYTES));
}

void hx422_lane_drained(Hx422Lane *l, uint32_t bytes) {
    l->rd      += bytes;
    l->lane_wr += bytes / SBYTES;
}
