/* ============================================================
 *  hx422_stream.c -- SD -> PSRAM ring arbiter (see the header)
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422_stream.h"

#define SBYTES 2u          /* a sample is two bytes, always */

static uint32_t umin(uint32_t a, uint32_t b) { return a < b ? a : b; }

/*  Samples written but not yet read. Both counters are absolute and only go
 *  up, so this is one subtraction -- and it stays correct when they wrap at
 *  32 bits, which they will on a long session, because the difference wraps
 *  with them. That is the whole benefit of the core counting absolutely.  */
static uint32_t fill_of(const Hx422StreamArb *a, int s) {
    const Hx422Stream *st = &a->str[s];
    uint32_t rd = a->plat.read_samples ? a->plat.read_samples(a->plat.ctx, st->chan) : 0;
    return st->written - rd;
}

uint32_t hx422_stream_fill(const Hx422StreamArb *a, int s) {
    if (s < 0 || s >= HX422_STREAM_MAX || !a->str[s].active) return 0;
    return fill_of(a, s);
}

/*  Keep a chunk of slack. The core must never be able to read a sample the
 *  writer is in the middle of replacing, and the guard already stops it
 *  reading past what is written -- this is about not overwriting what it has
 *  yet to read.  */
static uint32_t target_of(const Hx422StreamArb *a, int s) {
    uint32_t rs = a->str[s].ring_samples;
    uint32_t ch = a->chunk_bytes / SBYTES;
    return (rs > ch) ? rs - ch : 0;
}

void hx422_stream_arb_init(Hx422StreamArb *a, const Hx422StreamPlat *plat,
                           uint32_t chunk_bytes) {
    int i;
    for (i = 0; i < HX422_STREAM_MAX; i++) a->str[i].active = 0;
    a->plat = *plat;
    a->chunk_bytes = chunk_bytes ? (chunk_bytes & ~(SBYTES - 1)) : 4096u;
    if (a->chunk_bytes < SBYTES) a->chunk_bytes = SBYTES;
    a->rr = 0;
}

int hx422_stream_start(Hx422StreamArb *a, int slot, int chan,
                       uint32_t ring_base, uint32_t ring_samples,
                       uint32_t data_off, uint32_t data_bytes,
                       uint32_t loop_bytes, uint32_t span, uint32_t stride,
                       int looping, int prio) {
    Hx422Stream *st;

    if (slot < 0 || slot >= HX422_STREAM_MAX) return -1;
    /*  NO LONGER a power of two, and the reason it was one is worth keeping.
     *  The requirement belonged to the CORE, which wrapped a PSRAM ring by
     *  mask so it could count absolute samples through it. After the T9
     *  rework the ring is in ARM SRAM and wraps in software, so the
     *  constraint went away with the hardware that imposed it -- and
     *  keeping it would have cost real latency cover: 12 KB a lane is
     *  139 ms, and rounding down to the nearest power of two is 8 KB and
     *  93 ms, for nothing.
     *
     *  The mask became a modulo below. What remains is the one constraint
     *  that was always about the arbiter rather than the core: a ring has
     *  to hold at least two chunks, or a refill can never get ahead of
     *  playback.
     *
     *  (kept, for the record:) a power of two was not a style preference:
     *  the core wrapped the ring with
     *  a MASK, so any other size reads back at the wrong offsets, silently.  */
    if (ring_samples == 0)                            return -2;
    if (ring_samples < 2 * (a->chunk_bytes / SBYTES)) return -3;
    if (data_bytes < SBYTES)                                      return -4;
    if (loop_bytes >= data_bytes)                                 return -5;
    /*  An interleave that does not advance would read the same span for ever. */
    if (span != 0 && stride < span)                               return -6;

    st = &a->str[slot];
    st->ring_base    = ring_base;
    st->ring_samples = ring_samples;
    st->data_off     = data_off;
    st->data_bytes   = data_bytes & ~(SBYTES - 1);
    st->loop_bytes   = loop_bytes & ~(SBYTES - 1);
    st->span         = span   & ~(SBYTES - 1);
    st->stride       = stride & ~(SBYTES - 1);
    st->written      = 0;
    st->file_pos     = 0;
    st->chan         = (uint8_t)chan;
    st->looping      = looping ? 1 : 0;
    st->prio         = (prio < 0) ? 0 : (prio > 3 ? 3 : (uint8_t)prio);
    st->active       = 1;

    if (a->plat.publish_guard) a->plat.publish_guard(a->plat.ctx, chan, 0);
    return 0;
}

void hx422_stream_stop(Hx422StreamArb *a, int slot) {
    if (slot >= 0 && slot < HX422_STREAM_MAX) a->str[slot].active = 0;
}

/*  Where in the file this slot's next byte lives. For a contiguous mono file
 *  that is just data_off + file_pos. For one side of a block-interleaved
 *  pair, the data advances a span at a time and then skips the other side's
 *  span, so the file offset grows by stride for every span consumed.  */
static uint32_t src_of(const Hx422Stream *st) {
    uint32_t whole, within;
    if (st->span == 0) return st->data_off + st->file_pos;
    whole  = st->file_pos / st->span;
    within = st->file_pos - whole * st->span;
    return st->data_off + whole * st->stride + within;
}

/*  Bytes readable in one contiguous run from the current position: a span
 *  boundary is as far as a single read can go, because after it the file
 *  offset jumps.  */
static uint32_t run_in_span(const Hx422Stream *st) {
    uint32_t within;
    if (st->span == 0) return st->data_bytes - st->file_pos;
    within = st->file_pos % st->span;
    return st->span - within;
}

int hx422_stream_service(Hx422StreamArb *a) {
    int i, best = -1;
    uint32_t best_score = 0;
    Hx422Stream *st;
    uint32_t fill, target, run, room, wpos_samples;

    /*  The hungriest active ring, weighted by priority so an FMV stream is
     *  refilled ahead of music when the card is contended. The round-robin
     *  cursor only breaks ties, so a starving ring is never passed over for
     *  fairness.  */
    for (i = 0; i < HX422_STREAM_MAX; i++) {
        int s = (a->rr + i) % HX422_STREAM_MAX;
        uint32_t score;
        if (!a->str[s].active) continue;
        if (!a->str[s].looping && a->str[s].file_pos >= a->str[s].data_bytes) continue;
        fill   = fill_of(a, s);
        target = target_of(a, s);
        if (fill >= target) continue;
        score = (target - fill) * (uint32_t)(a->str[s].prio + 1);
        if (best < 0 || score > best_score) { best_score = score; best = s; }
    }
    if (best < 0) return 0;

    st     = &a->str[best];
    fill   = fill_of(a, best);
    target = target_of(a, best);
    room   = (target - fill) * SBYTES;

    /*  The loop point. Looping back to loop_bytes rather than to zero is what
     *  lets a track have an intro: the ARM simply carries on writing into the
     *  same ring, so the core never sees a seam at all.  */
    if (st->file_pos >= st->data_bytes) st->file_pos = st->loop_bytes;

    /*  Modulo, not a mask: the ring no longer has to be a power of two.
     *  This keeps the clamp below honest about where the ring's end is, so
     *  a run never straddles it and offload always lands the whole of what
     *  it was given -- which the accounting after it assumes.  */
    wpos_samples = st->written % st->ring_samples;

    run = umin(a->chunk_bytes, room);
    run = umin(run, (st->ring_samples - wpos_samples) * SBYTES);  /* to the ring's end */
    run = umin(run, st->data_bytes - st->file_pos);               /* to the source's end */
    run = umin(run, run_in_span(st));                             /* to the span's end */
    run &= ~(SBYTES - 1);
    if (run == 0) return 0;

    if (a->plat.offload(a->plat.ctx, best,
                        st->ring_base + wpos_samples * SBYTES,
                        src_of(st), run) != 0)
        return 0;                       /* busy; nothing lost, retry next pass */

    st->written  += run / SBYTES;
    st->file_pos += run;
    if (st->file_pos >= st->data_bytes && st->looping) st->file_pos = st->loop_bytes;

    /*  Publish AFTER the data has landed, never before. The core reads up to
     *  the guard and no further, so advancing it first would hand it samples
     *  that are still on their way from the card.  */
    if (a->plat.publish_guard)
        a->plat.publish_guard(a->plat.ctx, st->chan, st->written);

    a->rr = (best + 1) % HX422_STREAM_MAX;
    return 1;
}
