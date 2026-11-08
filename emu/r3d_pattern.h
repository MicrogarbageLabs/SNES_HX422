/* ============================================================
 *  r3d_pattern.h -- the 3D core's test pattern, step 2 (docs/3d-core.md):
 *  frame n's record, byte by byte, in the 192hq player's layout, as
 *  hx_3d_gen.v writes it. The specification for the RTL (its bench checks
 *  the second bus against this) and the PC emulator's pattern.
 *
 *  A record, 34,816 B of a 38,400 B slot (the rest is never written):
 *    [0, 4096)       S0: BG3, the parity's first part, tiles 0-255     16 B a tile
 *    [4096, 12288)   V1: BG1, the same tiles                           32 B a tile
 *    [12288, 16384)  S1: BG3, tiles 256-511
 *    [16384, 24576)  V2: BG1, tiles 256-511
 *    [24576, 31232)  V0: BG1, the shared tiles 0-207
 *    [31232, 34560)  V0: BG3, the shared tiles 0-207
 *    [34560, 34816)  V0: CGRAM, colours 0-127
 *  A part's tile k is screen tile k on even frames, k + 208 on odd; a shared
 *  tile s is screen tile 512 + s on even frames, s on odd (tools/r3d_hxv.c).
 *
 *  The picture: screen tile p, column x = p mod 30, row y = p / 30. BG1 a
 *  solid colour, 1 + (x + y + n) mod 14 (diagonal bands, moving a tile a
 *  frame), except row 0's first 16 tiles: frame n in binary, bit x, colour
 *  15 for a 1, 1 for a 0. BG3 light level 2 everywhere. The palette: BG1's
 *  palette 2 (colours 32-47) PAL below, BG3's palette 2 (colours 8-11) ADD
 *  below, every other colour 0.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef R3D_PATTERN_H
#define R3D_PATTERN_H
#include <stdint.h>

#define R3P_REC  34816u                 /* the bytes of a record the core writes */
#define R3P_SLOT 38400u                 /* a ring slot */

static const uint16_t R3P_PAL[16] = {   /* BGR555: 0 unused, 1-14 round the colour wheel, 15 white */
    0x0000, 0x001F, 0x015F, 0x02BF, 0x03FF, 0x03F5, 0x03EA, 0x03E0,
    0x2BE0, 0x57E0, 0x7FE0, 0x7EA0, 0x7D40, 0x7C1F, 0x500F, 0x7FFF };
static const uint16_t R3P_ADD[4] = { 0x0000, 0x0842, 0x1084, 0x18C6 };   /* the light: +2, +4, +6 a channel */

/* y = p / 30 for p < 720 without a divider: (p x 2185) >> 16 (exact over the range; checked) */
static inline uint32_t r3p_row(uint32_t p) { return (p * 2185u) >> 16; }

static inline uint8_t r3p_colour(uint32_t p, uint32_t n) {
    uint32_t y = r3p_row(p), x = p - 30u * y;
    if (y == 0 && x < 16) return ((n >> x) & 1) ? 15 : 1;
    return (uint8_t)(1 + (x + y + n % 14u) % 14u);
}

/* byte b (0 .. R3P_REC - 1) of frame n's record */
static inline uint8_t r3p_byte(uint32_t b, uint32_t n) {
    uint32_t par = n & 1, k, j, p, plane, c;
    int bg1;
    if (b >= 34560) {                                    /* the palette */
        uint32_t ci = (b - 34560) >> 1, v = 0;
        if (ci >= 32 && ci < 48) v = R3P_PAL[ci - 32];
        else if (ci >= 8 && ci < 12) v = R3P_ADD[ci - 8];
        return (uint8_t)((b & 1) ? v >> 8 : v);
    }
    if (b < 4096)       { bg1 = 0; k = b >> 4;                  j = b & 15; p = par ? k + 208 : k; }
    else if (b < 12288) { bg1 = 1; k = (b - 4096) >> 5;          j = b & 31; p = par ? k + 208 : k; }
    else if (b < 16384) { bg1 = 0; k = 256 + ((b - 12288) >> 4); j = b & 15; p = par ? k + 208 : k; }
    else if (b < 24576) { bg1 = 1; k = 256 + ((b - 16384) >> 5); j = b & 31; p = par ? k + 208 : k; }
    else if (b < 31232) { bg1 = 1; k = (b - 24576) >> 5;         j = b & 31; p = par ? k : 512 + k; }
    else                { bg1 = 0; k = (b - 31232) >> 4;         j = b & 15; p = par ? k : 512 + k; }
    if (!bg1) return (j & 1) ? 0xFF : 0x00;              /* light 2: plane 0 clear, plane 1 set */
    c = r3p_colour(p, n);
    plane = (j & 1) | ((j >> 4) << 1);                   /* bytes 0-15 planes 0/1, 16-31 planes 2/3 */
    return ((c >> plane) & 1) ? 0xFF : 0x00;
}

#endif
