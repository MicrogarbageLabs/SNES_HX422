/* ============================================================
 *  collide_ref.h -- golden model of the HX-422 actor collider engine
 *
 *  Straight-line C of exactly what hx_collider.v does, built on the HX-421
 *  per-pair test (hx421_mask.c, copied unchanged). The co-sim runs both on
 *  the same PSRAM image and requires the result bytes to match.
 *
 *  Actor table entry (16 B, little-endian, 65816-owned):
 *     0-1  x            world pixels, signed
 *     2-3  y            world pixels, signed
 *     4-6  frame ptr    PSRAM address of the frame descriptor
 *     7    flags        bit 7 = active; other bits ignored
 *     8    layer        bits 2-0 = layer index; other bits ignored
 *     9    mask         bit L set = collides with layer L
 *    10-15 spare        ignored
 *
 *  Frame descriptor (hx421_mask.h layout):
 *     0 w (1-64)  1 h (1-64)  2 stride (0 = box only, else (w+7)/8)
 *     3 ox, 4 oy  signed offset of the box from the actor position
 *     5...        h * stride mask bytes, MSB-first
 *
 *  Result (byte array, what the engine writes to SNES-readable BRAM):
 *     0 count (0-64)   1 flags (bit 0 = overflow)
 *     2 + 6k: a, b, cx lo, cx hi, cy lo, cy hi    (a < b: table indices)
 *
 *  A pair is tested when both are active and each one's mask accepts the
 *  other's layer. Contact = HX421_SCAN_TOPLEFT point. The 65th hit sets
 *  overflow and ends the walk.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef HX422_COLLIDE_REF_H
#define HX422_COLLIDE_REF_H

#include <stdint.h>

#define HX422_COLL_MAX_ACTORS    64u
#define HX422_COLL_MAX_CONTACTS  64u
#define HX422_COLL_RES_BYTES     (2u + 6u * HX422_COLL_MAX_CONTACTS)

/* Walks `n` table entries at `table` in the memory image `mem` (addresses
 * wrap at 24 bits; out-of-range bytes read as 0). Fills `res` and returns the
 * number of meaningful bytes, 2 + 6 * count. */
unsigned hx422_collide_ref(const uint8_t *mem, uint32_t mem_size, uint32_t table,
                           unsigned n, uint8_t res[HX422_COLL_RES_BYTES]);

#endif /* HX422_COLLIDE_REF_H */
