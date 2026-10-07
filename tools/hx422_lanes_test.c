/* ============================================================
 *  hx422_lanes_test.c -- host checks for the two-stage lane bookkeeping.
 *
 *  Built and run on a PC, like tools/hx422_stream_test.c, because the
 *  failures that matter here are off-by-ones at a wrap and a wrong clamp
 *  at a boundary. Those cost a cart session each to find and about a
 *  second to find here.
 *
 *    gcc -O2 -Wall -I../firmware/audio hx422_lanes_test.c \
 *        ../firmware/audio/hx422_lanes.c -o lanes_test && ./lanes_test
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#include <stdio.h>
#include <string.h>
#include "hx422_lanes.h"

static int fails = 0;

static void ck(const char *what, unsigned long got, unsigned long want) {
    if (got != want) {
        printf("FAIL %s: got %lu want %lu\n", what, got, want);
        fails++;
    } else {
        printf("  ok  %s = %lu\n", what, got);
    }
}

static uint8_t ring[HX422_RING_BYTES];

int main(void) {
    Hx422Lane l;

    /* ---- 1. an opened lane is empty and entirely writable ----------- */
    memset(ring, 0, sizeof ring);
    hx422_lane_open(&l, 1, ring);
    ck("a fresh ring is wholly free", hx422_lane_space(&l), HX422_RING_BYTES);
    ck("and holds nothing", hx422_lane_fill(&l), 0);
    ck("the lane can take a whole lane", hx422_lane_room(&l, 0),
       HX422_LANE_SAMPLES * 2);
    ck("the lane address starts at its own base", hx422_lane_addr(&l), 1u << 11);

    /* ---- 2. stage 1 and stage 2 account for each other -------------- */
    hx422_lane_wrote(&l, 4000);
    ck("space drops by what was written", hx422_lane_space(&l),
       HX422_RING_BYTES - 4000);
    ck("fill rises by it", hx422_lane_fill(&l), 4000);

    /*  A burst is bounded by the LANE, not by the ring: 4,000 bytes are
     *  waiting but a lane holds 2,048, so this must clamp. Getting that
     *  backwards would overrun the lane and wrap into the other one.  */
    ck("a burst is clamped by the lane, not the ring",
       hx422_lane_burst(&l, 0), HX422_LANE_SAMPLES * 2);

    hx422_lane_drained(&l, HX422_LANE_SAMPLES * 2);
    ck("draining frees ring space", hx422_lane_space(&l),
       HX422_RING_BYTES - 4000 + HX422_LANE_SAMPLES * 2);
    ck("and fills the lane", hx422_lane_room(&l, 0), 0);
    ck("a full lane offers no room at all", hx422_lane_burst(&l, 0), 0);

    /*  The filler consumes 100 samples and exactly that much room appears.
     *  This is the number STREAM_RDPOS carries, and the whole reason the
     *  old mailbox could be deleted.  */
    ck("room follows the filler", hx422_lane_room(&l, 100), 200);
    ck("and a burst follows the room", hx422_lane_burst(&l, 100), 200);

    /* ---- 3. a burst never straddles the lane's end ------------------- */
    /*  The FPGA address auto-increments across the WHOLE buffer, so a
     *  burst running off lane 0 would continue into lane 1. The clamp has
     *  to be on this side, and this is the case that proves it.  */
    hx422_lane_open(&l, 0, ring);
    hx422_lane_wrote(&l, HX422_RING_BYTES);          /* ring full */
    hx422_lane_drained(&l, (HX422_LANE_SAMPLES - 10) * 2);   /* lane near its end */
    {
        const uint32_t lane_rd = HX422_LANE_SAMPLES - 10;     /* filler caught up */
        ck("a burst stops at the lane's last sample",
           hx422_lane_burst(&l, lane_rd), 10 * 2);
        ck("and addresses the lane's tail", hx422_lane_addr(&l),
           (HX422_LANE_SAMPLES - 10) * 2);
    }
    hx422_lane_drained(&l, 10 * 2);
    ck("after which it wraps to the lane's base", hx422_lane_addr(&l), 0);

    /* ---- 4. a burst never straddles the ring's end ------------------- */
    /*  The DMA reads a flat block of SRAM, so this clamp is for the same
     *  reason in the other buffer.  */
    hx422_lane_open(&l, 0, ring);
    hx422_lane_wrote(&l, HX422_RING_BYTES);
    hx422_lane_drained(&l, HX422_RING_BYTES - 6);    /* 6 bytes to the ring's end */
    hx422_lane_wrote(&l, HX422_RING_BYTES - 6);      /* refill behind it */
    {
        /*  The filler is far enough back that the lane is not the limit,
         *  so what is left is the ring's own edge: 6 bytes.  */
        const uint32_t lane_rd = l.lane_wr;
        ck("a burst stops at the ring's end", hx422_lane_burst(&l, lane_rd), 6);
    }

    /* ---- 5. stage 1 writes in runs, not past the ring's end ---------- */
    hx422_lane_open(&l, 0, ring);
    hx422_lane_wrote(&l, HX422_RING_BYTES - 100);
    ck("the writable run stops at the ring's end", hx422_lane_run_in(&l), 100);
    ck("and the write pointer is where it should be",
       (unsigned long)(hx422_lane_wptr(&l) - ring), HX422_RING_BYTES - 100);
    hx422_lane_wrote(&l, 100);
    ck("after wrapping, the pointer is at the base",
       (unsigned long)(hx422_lane_wptr(&l) - ring), 0);
    ck("and the run is bounded by free space, not the edge",
       hx422_lane_run_in(&l), 0);

    /* ---- 6. bursts are whole samples ------------------------------- */
    /*  A lane holds 16-bit samples and the FPGA holds the low byte in a
     *  register until its pair arrives. A burst ending between the two
     *  would leave that register holding half a sample the filler could
     *  read before the rest of it exists.  */
    hx422_lane_open(&l, 0, ring);
    hx422_lane_wrote(&l, 7);                         /* an odd count */
    ck("an odd fill bursts only whole samples",
       hx422_lane_burst(&l, 0), 6);

    /* ---- 7. the counters survive a 32-bit wrap ---------------------- */
    /*  Every level here is a difference of monotonic counters, so it stays
     *  right where a comparison of cursors would read backwards. The core
     *  learned this the same way, one register along.  */
    hx422_lane_open(&l, 1, ring);
    l.wr = 0xFFFFFFF0u;
    l.rd = 0xFFFFFFF0u;
    l.lane_wr = 0xFFFFFFF0u;
    hx422_lane_wrote(&l, 0x40);                      /* wr wraps past zero */
    ck("fill is right across a wrap", hx422_lane_fill(&l), 0x40);
    ck("space is right across a wrap", hx422_lane_space(&l),
       HX422_RING_BYTES - 0x40);
    ck("room is right across a wrap",
       hx422_lane_room(&l, 0xFFFFFFF0u), HX422_LANE_SAMPLES * 2);

    if (fails == 0) printf("LANES TEST PASS\n");
    else            printf("LANES TEST FAIL: %d\n", fails);
    return fails != 0;
}
