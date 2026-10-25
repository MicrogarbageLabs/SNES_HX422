/* ============================================================
 *  actor_ref.h -- golden model of the HX-422 actor engine (T14)
 *
 *  Straight-line C of what the engine must do; the RTL is co-simulated
 *  against it byte for byte. Design: docs/actor-engine.md.
 *
 *  Actor table (block RAM, 128 slots x 16 B, little-endian, 65816-owned):
 *     0-1   x           world pixels, signed
 *     2-3   y           world pixels, signed: where the actor STANDS (its
 *                       feet). The sort key.
 *     4-6   frame       second-bus address of the frame descriptor (low 19
 *                       bits used: the bus is 512 KB and wraps)
 *     7     flags       bit 7 active, 6 hidden (collides, not drawn),
 *                       5 pinned (never left out), 4 screen-fixed (x, y are
 *                       screen pixels: no camera), 2 locked (OAM entry =
 *                       its slot), 1-0 draw group
 *     8     layer       bits 2-0; other bits ignored
 *     9     mask        bit L set = collides with layer L
 *    10-11  z           height above the ground: drawn at y - z
 *    12-13  OAM bytes 2-3, copied as they are (tile, vhoopppN)
 *    14     bit 0 large size; bits 6-1 flicker group (0 = none)
 *    15     spare
 *
 *  Frame descriptor (second bus):
 *     0 w, 1 h          mask size, 1-64 each
 *     2 stride          low 4 bits: 0 = box only, else (w+7)/8
 *     3, 4              mask box offset from (x, y), signed
 *     5, 6              sprite top-left offset from (x, y), signed
 *     7                 reserved
 *     8...              h * stride mask bytes, MSB-first
 *
 *  Draw rules (the model is the definition):
 *   - Drawn = active, not hidden, and the sprite overlaps the screen
 *     (x in (-w, 256), y in (-h, 224)).
 *   - Order, front first: draw group 3..0, then the key larger first, then
 *     slot index. The key is the sort mode's (options bits 4-3):
 *       depth (0): ground screen y (lower on the screen = in front);
 *       shuffle (1): a pseudorandom 16 bits, new every frame (2D games: who
 *         overlaps whom changes from frame to frame);
 *       direct (2, 3): none: every slot is locked and nothing is left out.
 *   - The random numbers: a 16-bit xorshift (x ^= x << 7, x ^= x >> 9,
 *     x ^= x << 8), stepped once per slot in slot order on every GO, in
 *     every mode; the slot's number is the new value. Reset and CLEAR seed
 *     it with HX_AE_RNG_SEED.
 *   - A line is screen row 0-223. A sprite covers rows (y + r) & 255,
 *     r < h, so a tall sprite near the bottom wraps to the top as on the
 *     PPU. OAM y is written as y - 1 (the PPU shows a sprite one line below
 *     its OAM y). VERIFY ON HARDWARE.
 *   - Limits: 32 sprites and 34 slivers per row. A sprite's slivers are
 *     w / 8, or only its on-screen columns with HX_AE_OPT_ONSCREEN_SLIVERS.
 *     Counting all of them is the safe default until the cart says
 *     otherwise. VERIFY ON HARDWARE.
 *   - Leave-out: rows top-down; while a row is over, leave out the
 *     candidate on it that was LEFT OUT LEAST RECENTLY (in shuffle mode: the
 *     one with the largest random key), ties to the one further back. Candidates: not pinned, and not in a flicker group that
 *     has a pinned drawn member. Leaving one out leaves out its whole
 *     flicker group. No candidate left = PINNED OVERLOAD.
 *   - "Least recently" is exact: a 16-bit counter advances on every single
 *     leave-out, and the slot left out takes its value as its stamp. The
 *     candidate with the largest (counter - stamp) goes. A frame count is
 *     NOT enough: everything left out in one frame would tie, and the tie
 *     rule would then pick the same actors again and again (7 actors for 4
 *     places split 2/3 and 1/2 instead of 4/7 each).
 *   - After the leave-out, every slot: inactive -> stamp = counter (a new
 *     actor counts as just left out, so it shows first); otherwise the
 *     stamp is clamped to at most 32768 behind, so it can never wrap.
 *   - OAM: a kept LOCKED actor takes the entry numbered by its slot; the
 *     other kept actors fill the remaining entries in order, front first
 *     (lower entries are in front on the PPU). Locked changes nothing else:
 *     a locked actor still sorts, counts and can be left out (pinned is
 *     what keeps it in).
 *   - Unused OAM entries: x 0, OAM y 223 (rows 224+), small, tile 0.
 *
 *  Collision rules: a pair i < j is tested when both are active and each
 *  one's mask accepts the other's layer. With HX_AE_OPT_COARSE, collision
 *  runs on a grid of 2x2-pixel cells: a box's cell is floor((x + offset) / 2)
 *  (same for y), the descriptor's w, h and mask rows count cells, and a
 *  contact is reported as its cell's top-left pixel (cell * 2). The contact is the topmost
 *  overlapping row and its leftmost pixel (HX-421's HX421_SCAN_TOPLEFT,
 *  the built collider's rule). z is ignored. Boxes must not cross the
 *  16-bit world wrap. Contacts are listed by (cy, a, b) ascending, at most
 *  256; touched[] covers every hit, listed or not.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef HX422_ACTOR_REF_H
#define HX422_ACTOR_REF_H

#include <stdint.h>

#define HX_AE_SLOTS          128u
#define HX_AE_SLOT_BYTES     16u
#define HX_AE_TABLE_BYTES    (HX_AE_SLOTS * HX_AE_SLOT_BYTES)
#define HX_AE_MEM2_SIZE      0x80000u
#define HX_AE_LINES          224u
#define HX_AE_LINE_SPRITES   32u
#define HX_AE_LINE_SLIVERS   34u
#define HX_AE_OAM_BYTES      544u
#define HX_AE_HIDE_Y         223u
#define HX_AE_MAX_CONTACTS   256u
#define HX_AE_MAX_HITS       (HX_AE_SLOTS * (HX_AE_SLOTS - 1u) / 2u)

/* table byte 7 */
#define HX_AE_F_ACTIVE       0x80u
#define HX_AE_F_HIDDEN       0x40u
#define HX_AE_F_PINNED       0x20u
#define HX_AE_F_FIXED        0x10u
#define HX_AE_F_LOCKED       0x04u
#define HX_AE_F_DGROUP       0x03u
/* table byte 14 */
#define HX_AE_B14_LARGE      0x01u
#define HX_AE_FGROUP(b14)    (((b14) >> 1) & 63u)

/* HxAeRegs.opts */
#define HX_AE_OPT_ONSCREEN_SLIVERS 0x01u
#define HX_AE_OPT_COARSE           0x02u   /* collide on 2x2-pixel cells */
#define HX_AE_OPT_NO_COLLIDE       0x04u   /* every collide byte read as 0: GO only draws */
#define HX_AE_OPT_MODE             0x18u   /* the sort mode, bits 4-3: */
#define HX_AE_OPT_DEPTH            0x00u   /*   bottom edge in front, stamps choose leave-outs */
#define HX_AE_OPT_SHUFFLE          0x08u   /*   a random order and random leave-outs each frame */
#define HX_AE_OPT_DIRECT           0x10u   /*   slot n = OAM entry n, nothing left out */

#define HX_AE_RNG_SEED             0xACE1u

/* Results (block RAM, SNES-readable):
 *    0-1   frame number (counts runs, from 1)
 *    2-3   contact count (0-256)
 *    4     status: bit 0 contacts overflowed, bit 1 pinned overload
 *    5     sprites drawn
 *    6-7   reserved (0)
 *    8...  touched[128]: OR of the layers each slot touched
 *    136.. contacts, 6 B each: a, b, cx lo, cx hi, cy lo, cy hi */
#define HX_AE_RES_FRAME      0u
#define HX_AE_RES_COUNT      2u
#define HX_AE_RES_STATUS     4u
#define HX_AE_RES_DRAWN      5u
#define HX_AE_RES_TOUCHED    8u
#define HX_AE_RES_CONTACTS   (HX_AE_RES_TOUCHED + HX_AE_SLOTS)
#define HX_AE_RES_BYTES      (HX_AE_RES_CONTACTS + 6u * HX_AE_MAX_CONTACTS)
#define HX_AE_ST_OVERFLOW    0x01u
#define HX_AE_ST_PINNED_OVER 0x02u

typedef struct {
    int16_t cam_x, cam_y;
    uint8_t obsel;           /* the value the game wrote to $2101 */
    uint8_t opts;
} HxAeRegs;

typedef struct {
    uint16_t stamp[HX_AE_SLOTS];        /* counter value when last left out */
    uint16_t drops;                     /* the leave-out counter */
    uint16_t frame;
    uint16_t rng;                       /* the shuffle's xorshift */
} HxAeState;

typedef struct {
    uint8_t a, b;
    int16_t cx, cy;
} HxAeHit;

typedef struct {
    unsigned n;                         /* every hit, not capped */
    HxAeHit  hit[HX_AE_MAX_HITS];       /* sorted by (cy, a, b) */
    uint8_t  touched[HX_AE_SLOTS];
} HxAeHits;

/* What the draw half decided, for tests. */
typedef struct {
    uint8_t  eligible[HX_AE_SLOTS];     /* would be drawn if nothing were left out */
    uint8_t  drawn[HX_AE_SLOTS];
    uint8_t  order[HX_AE_SLOTS];        /* eligible slots, front first */
    unsigned n_order;
    uint16_t spr0[HX_AE_LINES], sliv0[HX_AE_LINES];  /* before leave-out */
    uint16_t spr[HX_AE_LINES],  sliv[HX_AE_LINES];   /* after */
} HxAeDebug;

/* An actor's collision box with its mask rows copied out (wrapped reads). */
typedef struct {
    int      active, box_only;
    int      coarse;                    /* x, y, w, h, rows in 2x2 cells */
    int      x, y;                      /* box top-left, 16-bit wrapped (cells if coarse) */
    unsigned w, h, stride;              /* stride = (w + 7) / 8 */
    uint8_t  layer, cmask;
    uint8_t  rows[64u * 8u];
} HxAeBox;

void     hx_ae_reset(HxAeState *st);
void     hx_ae_sprite_size(uint8_t obsel, int large, unsigned *w, unsigned *h);

/* One GO. `table` is 2 KB, `mem2` the whole 512 KB second bus. `dbg` may be
 * NULL. */
void     hx_ae_run(const uint8_t *table, const uint8_t *mem2, const HxAeRegs *regs,
                   HxAeState *st, uint8_t oam[HX_AE_OAM_BYTES],
                   uint8_t res[HX_AE_RES_BYTES], HxAeDebug *dbg);

/* Collision by definition: every pair through hx421_mask_overlap. */
void     hx_ae_collide_pairwise(const uint8_t *table, const uint8_t *mem2, uint8_t opts,
                                HxAeHits *out);

/* Collision as the RTL will do it: the scanline sweep (actor_sweep.c), with
 * its cost. Must equal the pairwise result exactly. */
typedef struct {
    uint32_t lines;          /* rows walked */
    uint32_t mask_bytes;     /* second-bus reads */
    uint32_t pair_tests;     /* one per clock */
    uint32_t cycles;         /* per row: max(5 x bytes, pairs) + 4 */
} HxAeSweepCost;
void     hx_ae_collide_sweep(const uint8_t *table, const uint8_t *mem2, uint8_t opts,
                             HxAeHits *out, HxAeSweepCost *cost);

void     hx_ae_load_box(const uint8_t *table, const uint8_t *mem2, uint8_t opts, unsigned i,
                        HxAeBox *b);

#endif /* HX422_ACTOR_REF_H */
