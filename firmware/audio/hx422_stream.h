/* ============================================================
 *  hx422_stream.h -- SD -> PSRAM ring arbiter for the HX-422.
 *
 *  Bookkeeping only. It decides WHICH ring to top up and BY HOW MUCH, and
 *  hands the actual move to a platform seam. That keeps it host-testable
 *  against a mock card, which is where every bug in it has been found.
 *
 *  Descended from HX-421's hx421_stream.c, but two HX-422 decisions make
 *  it markedly simpler:
 *
 *  - Rings are a POWER OF TWO in samples and the core counts ABSOLUTE
 *    samples through them, so "how much is unplayed" is one subtraction of
 *    two monotonic counters. HX-421 needed modulo arithmetic everywhere
 *    and a deliberate gap to stop the writer lapping the reader.
 *  - Rings are MONO, one per mixer channel. A stereo pair is therefore not
 *    a special case but two ordinary slots reading one block-interleaved
 *    file with a stride, so there is no stereo code here at all.
 *
 *  Units are the thing to be careful about. Ring positions and the guard
 *  are in SAMPLES, because that is what the core counts. File offsets and
 *  PSRAM addresses are in BYTES. A sample is exactly two bytes; the
 *  conversions are explicit and marked.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef HX422_STREAM_H
#define HX422_STREAM_H

#include <stdint.h>

/*  Two, matching the lane count. Each slot carries a FIL (552 bytes), and
 *  a slot with no lane to feed cannot stream anyway, so the other two were
 *  1,104 bytes of SRAM held for nothing -- and that SRAM is worth more as
 *  ring. Raise this and HX422_LANES together if a third lane is ever
 *  wanted.  */
#define HX422_STREAM_MAX 2

typedef struct {
    void *ctx;

    /*  Move bytes from the file into PSRAM. Returns 0 on success, non-zero
     *  if the platform is busy, in which case the arbiter retries later and
     *  nothing is lost. On the cart this is the FPGA's SD DMA inside a bus
     *  release, or the SRAM bounce path during gameplay.  */
    int (*offload)(void *ctx, int slot, uint32_t psram_dst,
                   uint32_t file_off, uint32_t bytes);

    /*  How many samples the core has read out of this channel's ring since
     *  the stream started -- absolute, only ever increasing. This is the
     *  filler's own source offset.  */
    uint32_t (*read_samples)(void *ctx, int chan);

    /*  Publish how many samples have been written, absolute. The core will
     *  not read past it, so a stall here produces silence rather than the
     *  last few seconds of the track played again.  */
    void (*publish_guard)(void *ctx, int chan, uint32_t written_samples);
} Hx422StreamPlat;

typedef struct {
    uint32_t ring_base;     /* PSRAM byte address of the ring */
    uint32_t ring_samples;  /* MUST be a power of two */
    uint32_t data_off;      /* byte offset of this slot's first audio in the file */
    uint32_t data_bytes;    /* bytes of audio belonging to this slot */
    uint32_t loop_bytes;    /* byte within data to loop back to; 0 = the start */
    uint32_t span;          /* bytes to read before skipping (0 = contiguous) */
    uint32_t stride;        /* bytes to advance per span (interleave period) */
    uint32_t written;       /* SAMPLES written, absolute */
    uint32_t file_pos;      /* byte offset within this slot's data */
    uint8_t  chan;          /* mixer channel, for read_samples and the guard */
    uint8_t  looping;
    uint8_t  active;
    uint8_t  prio;          /* 0..3; FMV above music when the card is contended */
} Hx422Stream;

typedef struct {
    Hx422Stream     str[HX422_STREAM_MAX];
    Hx422StreamPlat plat;
    uint32_t        chunk_bytes;   /* most to move in one service call */
    int             rr;            /* round-robin cursor, breaks ties fairly */
} Hx422StreamArb;

void hx422_stream_arb_init(Hx422StreamArb *a, const Hx422StreamPlat *plat,
                           uint32_t chunk_bytes);

/*  ring_samples must be a power of two and at least twice the chunk, or this
 *  refuses: a ring that cannot hold two chunks cannot be kept ahead of the
 *  reader. span/stride describe interleave -- pass span 0 for a contiguous
 *  mono file, or span=block, stride=2*block for one side of a
 *  block-interleaved stereo pair.  */
int  hx422_stream_start(Hx422StreamArb *a, int slot, int chan,
                        uint32_t ring_base, uint32_t ring_samples,
                        uint32_t data_off, uint32_t data_bytes,
                        uint32_t loop_bytes, uint32_t span, uint32_t stride,
                        int looping, int prio);
void hx422_stream_stop(Hx422StreamArb *a, int slot);

/*  Top up at most one ring by at most one chunk. Returns 1 if it moved
 *  something, 0 if nothing needed doing or the platform was busy. Call it
 *  once per pass of the main loop.  */
int  hx422_stream_service(Hx422StreamArb *a);

/*  Samples written but not yet read. Diagnostic; the arbiter uses it
 *  internally to decide urgency.  */
uint32_t hx422_stream_fill(const Hx422StreamArb *a, int slot);

#endif
