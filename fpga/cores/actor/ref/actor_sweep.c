/* ============================================================
 *  actor_sweep.c -- the actor engine's collision as the RTL will do it:
 *  one top-down walk over world rows, every mask byte read once.
 *
 *  On each row the active set is every colliding actor whose box covers it.
 *  When two or more are active, their rows for this line are fetched, then
 *  every active pair (a < b, slot order) is tested once: already hit, the
 *  layer filter, x overlap, align, AND. The first hit for a pair is its
 *  topmost overlapping row and the leftmost bit there, the same contact as
 *  hx_ae_collide_pairwise; hits come out in (cy, a, b) order by
 *  construction. The row and bit search here are written independently of
 *  hx421_mask.c, so the two implementations check each other.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#include <string.h>
#include "actor_ref.h"

static uint64_t row_bits(const HxAeBox *b, unsigned r) {
    uint64_t v = 0;
    for (unsigned k = 0; k < b->stride; ++k)
        v |= (uint64_t)b->rows[r * b->stride + k] << (56u - 8u * k);
    if (b->w < 64u) v &= ~0ull << (64u - b->w);   /* bits past w are padding */
    return v;
}

static unsigned leftmost(uint64_t v) {          /* v != 0; pixel 0 = bit 63 */
    unsigned n = 0;
    while (!(v & 0x8000000000000000ull)) { v <<= 1; ++n; }
    return n;
}

void hx_ae_collide_sweep(const uint8_t *table, const uint8_t *mem2, uint8_t opts,
                         HxAeHits *out, HxAeSweepCost *cost) {
    const int sc = (opts & HX_AE_OPT_COARSE) ? 2 : 1;   /* rows walked in cells */
    static HxAeBox b[HX_AE_SLOTS];
    static uint8_t hit[HX_AE_SLOTS][HX_AE_SLOTS];
    uint8_t  list[HX_AE_SLOTS];
    uint8_t  act[HX_AE_SLOTS] = {0};
    uint64_t row[HX_AE_SLOTS];
    unsigned n = 0, nact = 0, next = 0;

    memset(hit, 0, sizeof hit);
    memset(cost, 0, sizeof *cost);
    out->n = 0;
    memset(out->touched, 0, sizeof out->touched);

    /* colliders in order of box top (stable: slot order within a row) */
    for (unsigned i = 0; i < HX_AE_SLOTS; ++i) {
        hx_ae_load_box(table, mem2, opts, i, &b[i]);
        if (!b[i].active || !b[i].cmask) continue;   /* mask 0 never pairs */
        unsigned p = n;
        while (p > 0 && b[list[p - 1]].y > b[i].y) { list[p] = list[p - 1]; --p; }
        list[p] = (uint8_t)i;
        ++n;
    }

    int L = n ? b[list[0]].y : 0;
    while (next < n || nact) {
        if (nact == 0 && b[list[next]].y > L) L = b[list[next]].y;   /* skip the empty span */
        while (next < n && b[list[next]].y <= L) { act[list[next++]] = 1; ++nact; }
        for (unsigned i = 0; i < HX_AE_SLOTS; ++i)
            if (act[i] && b[i].y + (int)b[i].h <= L) { act[i] = 0; --nact; }

        cost->lines++;
        uint32_t bytes = 0, pairs = 0;
        if (nact >= 2) {
            for (unsigned i = 0; i < HX_AE_SLOTS; ++i) {
                if (!act[i]) continue;
                row[i] = row_bits(&b[i], (unsigned)(L - b[i].y));
                if (!b[i].box_only) bytes += b[i].stride;
            }
            for (unsigned i = 0; i < HX_AE_SLOTS; ++i) {
                if (!act[i]) continue;
                for (unsigned j = i + 1; j < HX_AE_SLOTS; ++j) {
                    if (!act[j]) continue;
                    ++pairs;
                    if (hit[i][j]) continue;
                    if (!((b[i].cmask >> b[j].layer) & 1u)) continue;
                    if (!((b[j].cmask >> b[i].layer) & 1u)) continue;
                    if (b[i].x + (int)b[i].w <= b[j].x || b[j].x + (int)b[j].w <= b[i].x) continue;
                    const int dx = b[j].x - b[i].x;     /* align j into i's columns */
                    const uint64_t rj = dx >= 0 ? (dx >= 64 ? 0 : row[j] >> dx)
                                                : (-dx >= 64 ? 0 : row[j] << -dx);
                    const uint64_t both = row[i] & rj;
                    if (!both) continue;
                    hit[i][j] = 1;
                    HxAeHit *o = &out->hit[out->n++];
                    o->a  = (uint8_t)i;
                    o->b  = (uint8_t)j;
                    o->cx = (int16_t)((b[i].x + (int)leftmost(both)) * sc);
                    o->cy = (int16_t)(L * sc);
                    out->touched[i] |= (uint8_t)(1u << b[j].layer);
                    out->touched[j] |= (uint8_t)(1u << b[i].layer);
                }
            }
        }
        cost->mask_bytes += bytes;
        cost->pair_tests += pairs;
        cost->cycles     += (5u * bytes > pairs ? 5u * bytes : pairs) + 4u;
        ++L;
    }
}
