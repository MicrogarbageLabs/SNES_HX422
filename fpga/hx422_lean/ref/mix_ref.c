/* ============================================================
 *  mix_ref.c -- golden model of hx_mix.v, the lean-audio serial mixer (G2).
 *
 *    mix_ref rom  <file>          write the Catmull-Rom weight table (hex)
 *    mix_ref scene <n> <dir>      write <dir>/sram.hex, cmds.txt, expected.txt
 *
 *  The RTL is co-simulated bit-exact against this. Everything below is the
 *  specification; hx_mix.v's header says the same thing in fewer words.
 *
 *  Per voice (16), config words written by the 65816:
 *    W0  base[18:0] byte address; bit 24 16-bit; bit 25 stereo frame (the
 *        voice reads every other sample: the left voice at base, the right
 *        at base + sample size); bit 26 loop
 *    W1  length in frames      W2  loop start frame
 *    W3  step[19:0], 4.16 fixed, under 4.0
 *    W4  gain left [8:0], gain right [24:16]; 256 = unity
 *  State words the mixer keeps:
 *    W8  frac[15:0]   W9 next frame to fetch, nf[19:0]
 *    W10 {p1, p0}     W11 {p3, p2}       (taps, signed 16-bit)
 *
 *  One pass per output frame (46.875 kHz). For each voice in order:
 *    keyon:  active; frac = nf = taps = 0; fetch 3 (no phase step)
 *    else if active: {c, frac} = frac + step.frac; fetch step.int + c
 *    a fetch: if loop and nf >= len, nf = loop start. Sample = 0 if nf >= len,
 *      else the byte(s) at base + (nf << (w16 + stereo)): 16-bit is
 *      {byte+1, byte}, signed; 8-bit is {byte ^ $80, $00} -- UNSIGNED, as a
 *      WAV stores it (rev 0.30; signed before). Shift it in at p3; nf++.
 *
 *  IMA ADPCM voices (rev 0.30): W0 bit 29, mono only (bits 24/25 clear),
 *  stored exactly as a WAV (format $11) holds its data chunk. W5[12:0] is
 *  the block align B in bytes; a block is a 4-byte header (predictor,
 *  signed 16-bit LE; step index; a reserved byte) and B - 4 bytes of
 *  nibbles, low nibble first: 2B - 7 samples, the header's predictor being
 *  the first. State: W13 = {index[22:16], predictor[15:0]}, W14 = {position
 *  in the block[31:19], the block's address[18:0]}; keyon sets them to
 *  {0, 0} and {0, base}. A sample at position 0 loads the header (index
 *  clamped to 88) and is the predictor; any other decodes nibble
 *  (pos - 1) of byte 4 + (pos - 1) / 2 the standard way:
 *      diff = step/8 (+ step if n&4) (+ step/2 if n&2) (+ step/4 if n&1)
 *      pred -= diff if n&8, else += diff; clamp to 16 bits
 *      index += {-1,-1,-1,-1,2,4,6,8}[n&7]; clamp to 0..88
 *  then pos++, and at 2B - 7, pos = 0 and the block address steps by B.
 *  A loop can start at any sample: a looping voice saves W13/W14 to W12/W15
 *  each time it is about to decode sample `loop start` (the first time is
 *  the one that matters), and its loop jump restores them.
 *    if not loop and nf >= len + 3: the voice has ended -- inactive, no mix.
 *    t = frac >> 8; wa = ROM[t], wb = (t == 0) ? 0 : ROM[256 - t]
 *    v = (p0*wa.w0 + p1*wa.w1 + p2*wb.w1 + p3*wb.w0) >> 14
 *    mixL += (v * gl) >> 8;  mixR += (v * gr) >> 8   (24 bits; 16 voices at
 *    full scale and gain 511 reach ~1.3 M, so no saturation is needed here)
 *  Then: master steps by 1 toward its target; out = sat16((sat18(mix) *
 *  master) >> 8). Keyon/keyoff masks written during a pass apply to the next.
 *
 *  STREAM voices (G3): W0 bit 27 stream, bit 28 lane (0/1); W0 base is the
 *  resident HEAD and W1 its length in frames; W5 = ring base[18:0], W6 =
 *  ring size in frames[18:0], ANY size (lean-audio rev 0.29; it was a power
 *  of two). Frame i comes from the head while i < head_len and the head has
 *  not been left (W8 bit 16, "past head", set the first time it is), else
 *  from ring_base + (rp << sh), where rp (W12, state) is the voice's ring
 *  position: 0 at keyon, +1 after each frame read from the ring, back to 0
 *  at the ring's size. So the ring's slot 0 holds the first frame after the
 *  head (frame 0 for a stream with no head), and the ARM writes frame i at
 *  slot (i - head_len) mod size. The ring is guarded by the lane's write
 *  index wr (20-bit, published by the ARM or the 65816): d = (wr - i) mod
 *  2^20; d == 0 or d > ring size is an UNDERRUN: shift in 0, do NOT advance
 *  i or rp (the voice holds its place), count it (8-bit, saturating, per
 *  lane). Streams never end and never loop: the ARM
 *  writes the loop into the ring. Each lane's read index rd is the stored i
 *  of the last stream voice on that lane. A ring's 8-bit samples are
 *  UNSIGNED, as the head's are (the RTL always read them so; this model
 *  said signed until 2026-10-23, untested: every stream scene was 16-bit).
 *
 *  OWN-GUARD stream voices (rev 0.40, PSRAM sound effects): W0 bit 30 with
 *  bit 27. The ring is guarded by the voice's own write index, W7 (20-bit,
 *  frames written with the head counted), published by the 65816's feeder;
 *  the lane bit is ignored and the lane's rd is left alone. d = (W7 - i)
 *  mod 2^20; d == 0 or d >= 2^19 (the reader is ahead) is an underrun,
 *  counted in a third counter (a write to it clears it). W2 is the sound's total length in frames:
 *  from frame W2 on the voice reads silence (no guard, no underrun) and it
 *  ends at W2 + 3, as a one-shot does.
 *
 *  HANDLES (rev 0.41, $3C60-$3C6F): 256 sound records the 65816 writes once;
 *  a play is one write of the handle's number. Record words:
 *    H0  head base[18:0]; bit 24 16-bit; bit 29 IMA ADPCM; bit 31 fed
 *    H1  head length in frames[18:0] (a resident sound: its length);
 *        block align[31:19] (ADPCM)
 *    H2  total length in frames[19:0] (fed); default volume[28:20]
 *    H3  step[19:0]; default pan[27:20], signed
 *    H4  fed (rev 0.42): the PSRAM byte address just past the head[23:0]
 *    H5  fed: the bytes after the head[23:0]
 *    H6  fed: the most a feed pass brings it at once, bytes[12:0] (even)
 *    H7  (reserved)
 *  A play takes the lowest voice that is neither active nor keyed on yet:
 *  4-15 for a fed sound, 3-15 for a resident one; none free: the play is
 *  dropped (counted, saturating) and the result is $FF. The volume and pan
 *  are the record's, or the overrides written since the last play (each its
 *  own, used once). Gains, the balance law of hx_gains: centre both sides
 *  vol; pan > 0 left = vol * (128 - pan) >> 7; pan < 0 right =
 *  vol * (128 + pan) >> 7. Then the voice's words:
 *    fed:      W0 = head | fmt | stream | own; W1 = head length; W2 = total;
 *              W3 = step; W4 = gains; W5 = $2D000 + (v - 4) * $1000;
 *              W6 = 4096 bytes in frames; W7 = head length
 *    resident: W0 = head | fmt; W1 = length; W2 = 0; W3 = step; W4 = gains;
 *              W5 = block align; W6 = W7 = 0
 *    both:     W9 = 0 (the key-on clears it too, a pass later; a feed pass
 *              in between must not read the last sound's place)
 *  and the voice is keyed on (the next pass), its handle recorded, and a fed
 *  one's FEED STATE set up: on, past-head 0, the PSRAM source H4, bytes
 *  left H5, written frames = the head length, ring slot 0, the cap H6.
 *
 *  FEED PASS (rev 0.42; the 65816 starts one with a write to +4, from WRAM,
 *  in hx_frame_begin): for each voice 4-15, in order, with feeding on:
 *    a stop bit set (+5/+6) or the voice neither active nor keyed on:
 *      feeding off (and the stop bit clear); next voice.
 *    i = W9; past-head is set once i >= the head length; rs = past-head ? i
 *      : head length. used = ((written - rs) mod 2^20) << fsh (bytes);
 *      room = used >= 4096 ? 0 : (4096 - used) & ~1; n = min(room, cap);
 *      if bytes left < n, n = (left + 1) & ~1 (the last piece, even).
 *    n == 0: next voice. Else the mover copies PSRAM[src] to the ring at
 *      $2D000 + (v - 4) * $1000 + slot, split at the ring's end (the rest
 *      from the ring's start); src += n; slot = (slot + n) mod 4096;
 *      left = max(left - n, 0); written += n >> fsh; W7 = written (after
 *      the data is in); feeding off when left is 0.
 *  The pass counts the bytes it moved.
 *    +0  W play handle d; R the voice the last play got, $FF if dropped
 *    +1/+2  W volume override, low then bit 8 (the second write arms it)
 *    +3  W pan override (arms it)
 *    +4  W 1: a feed pass (ignored while one runs); R bit 0 a pass runs,
 *        bit 1 a voice is being fed
 *    +5/+6  W ones: those voices' feeding stops at the next pass (low,
 *        high; a play on the voice clears its bit); R the bytes the last
 *        pass moved (low, high)
 *    +7  R plays dropped; W clears
 *    +8  W handle, +9 W word (0-7), +A..+C W data bytes 0-2, +D W byte 3:
 *        writes the word, then the next (word 7 -> the next handle's 0)
 *    +E  W a voice; +F R the handle it last started with
 *  (The 65816 reads the active mask back as active | keyed-on-pending, so
 *  its own voice search never takes a voice a play has just started.)
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <math.h>

#define NV 16
#define SRAM_SIZE 0x80000
#define SCENE_SPAN 0x20000      /* the part of SRAM2 a scene uses and dumps */

static int16_t rom_w0[256], rom_w1[256];

static int16_t q14(double w) {
    double r = w * 16384.0;
    return (int16_t)(r < 0 ? -floor(-r + 0.5) : floor(r + 0.5));
}

static void make_rom(void) {
    for (int i = 0; i < 256; i++) {
        double t = i / 256.0, t2 = t * t, t3 = t2 * t;
        rom_w0[i] = q14((-t3 + 2 * t2 - t) / 2);
        rom_w1[i] = q14((3 * t3 - 5 * t2 + 2) / 2);
    }
}

/* ---- the model ---------------------------------------------------------- */
static uint8_t sram[SRAM_SIZE];
static uint32_t cfg[NV][16];
static uint16_t active, pend_on, pend_off;
static uint32_t lane_wr[2], lane_rd[2], lane_wlat[2];
static int lane_under[2], own_under;
static uint32_t htab[256][8];
#define PS_BASE   0x400000u               /* PSRAM: the records' sources are from here */
#define PS_SPAN   0x10000u                /* the part a scene uses and dumps */
static uint8_t psram[PS_SPAN];
struct fv { int on, ph, fsh; uint32_t src, left, wr, slot, head, cap; };
static struct fv fv[16];
static uint16_t fstop, fed_last, fed_sum;   /* fed_sum: the bench's hash of every pass */
static uint8_t vhand[16], tg_last = 0xFF;
static int dropped, tg_volo_on, tg_pano_on, tg_h, tg_w;
static uint32_t tg_volo, tg_lat[3];
static int8_t tg_pano;
static int32_t master = 0, master_tgt = 256;

static int64_t sat(int64_t v, int bits) {
    int64_t hi = (1LL << (bits - 1)) - 1, lo = -(1LL << (bits - 1));
    return v > hi ? hi : v < lo ? lo : v;
}

static int16_t fetch(uint32_t *c, uint32_t nf) {
    uint32_t base = c[0] & 0x7FFFF, len = c[1] & 0x7FFFF;
    int w16 = (c[0] >> 24) & 1, st2 = (c[0] >> 25) & 1;
    if (nf >= len) return 0;
    uint32_t a = (base + (nf << (w16 + st2))) & 0x7FFFF;
    if (w16) return (int16_t)(sram[a] | (sram[(a + 1) & 0x7FFFF] << 8));
    return (int16_t)((sram[a] ^ 0x80) << 8);
}

/* ---- IMA ADPCM --------------------------------------------------------- */
static const int16_t ima_step[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45,
    50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230,
    253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963,
    1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327,
    3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442,
    11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794,
    32767 };
static const int ima_idx[8] = { -1, -1, -1, -1, 2, 4, 6, 8 };

static void ima_nib(int32_t *pred, int *idx, int n) {
    int32_t step = ima_step[*idx], diff = step >> 3;
    if (n & 4) diff += step;
    if (n & 2) diff += step >> 1;
    if (n & 1) diff += step >> 2;
    *pred += (n & 8) ? -diff : diff;
    if (*pred > 32767) *pred = 32767;
    if (*pred < -32768) *pred = -32768;
    *idx += ima_idx[n & 7];
    if (*idx < 0) *idx = 0;
    if (*idx > 88) *idx = 88;
}

/* one sample of an ADPCM voice; state in c[13] / c[14] */
static int16_t fetch_adpcm(uint32_t *c) {
    uint32_t B = c[5] & 0x1FFF, spb = 2 * B - 7;
    int32_t pred = (int16_t)c[13];
    int idx = (c[13] >> 16) & 0x7F;
    uint32_t pos = c[14] >> 19, blk = c[14] & 0x7FFFF;
    if (pos == 0) {
        pred = (int16_t)(sram[blk] | (sram[(blk + 1) & 0x7FFFF] << 8));
        idx = sram[(blk + 2) & 0x7FFFF];
        if (idx > 88) idx = 88;
    } else {
        uint32_t j = pos - 1;
        uint8_t b = sram[(blk + 4 + (j >> 1)) & 0x7FFFF];
        ima_nib(&pred, &idx, (j & 1) ? (b >> 4) : (b & 15));
    }
    pos++;
    if (pos == spb) { pos = 0; blk = (blk + B) & 0x7FFFF; }
    c[13] = (uint16_t)pred | ((uint32_t)idx << 16);
    c[14] = blk | (pos << 19);
    return (int16_t)pred;
}

/* a stream fetch: the head, else the guarded ring. Returns 0 on underrun. */
static int fetch_stream(uint32_t *c, uint32_t *nf, int *ph, uint32_t *rp, int16_t *smp) {
    uint32_t head_len = c[1] & 0x7FFFF;
    int w16 = (c[0] >> 24) & 1, st2 = (c[0] >> 25) & 1, lane = (c[0] >> 28) & 1;
    int own = (c[0] >> 30) & 1;
    if (!*ph && *nf < head_len) { *smp = fetch(c, *nf); return 1; }
    *ph = 1;
    if (own && *nf >= (c[2] & 0x7FFFF)) { *smp = 0; return 1; }     /* past the end: silence */
    uint32_t ring = c[6] & 0x7FFFF;
    uint32_t d = ((own ? c[7] : lane_wr[lane]) - *nf) & 0xFFFFF;
    if (own ? (d == 0 || d >= 0x80000) : (d == 0 || d > ring)) {
        if (own) { if (own_under < 255) own_under++; }
        else if (lane_under[lane] < 255) lane_under[lane]++;
        *smp = 0;
        return 0;
    }
    uint32_t a = ((c[5] & 0x7FFFF) + (*rp << (w16 + st2))) & 0x7FFFF;
    *smp = w16 ? (int16_t)(sram[a] | (sram[(a + 1) & 0x7FFFF] << 8)) : (int16_t)((sram[a] ^ 0x80) << 8);
    *rp = (*rp + 1 == ring) ? 0 : ((*rp + 1) & 0x7FFFF);
    return 1;
}

static void pass(int16_t *outl, int16_t *outr) {
    int64_t mixl = 0, mixr = 0;
    uint16_t on = pend_on, off = pend_off;
    pend_on = pend_off = 0;
    active &= ~off;
    for (int v = 0; v < NV; v++) {
        uint32_t *c = cfg[v];
        int n, keyon = (on >> v) & 1;
        if (!keyon && !((active >> v) & 1)) continue;
        uint32_t len = c[1] & 0x7FFFF, ls = c[2] & 0x7FFFF, step = c[3] & 0xFFFFF;
        int loop = (c[0] >> 26) & 1, stream = (c[0] >> 27) & 1, adpcm = (c[0] >> 29) & 1;
        int own = stream && ((c[0] >> 30) & 1);
        uint32_t frac = c[8] & 0xFFFF, nf = c[9] & 0xFFFFF;
        int ph = (c[8] >> 16) & 1;
        uint32_t rp = c[12] & 0x7FFFF;
        int16_t p[4] = { (int16_t)c[10], (int16_t)(c[10] >> 16), (int16_t)c[11], (int16_t)(c[11] >> 16) };
        if (keyon) {
            active |= 1u << v;
            frac = 0; nf = 0; ph = 0; rp = 0; memset(p, 0, sizeof p);
            c[13] = 0; c[14] = c[0] & 0x7FFFF;
            n = 3;
        } else {
            frac += step & 0xFFFF;
            n = (int)(step >> 16) + (int)(frac >> 16);
            frac &= 0xFFFF;
        }
        for (int k = 0; k < n; k++) {
            int16_t smp;
            p[0] = p[1]; p[1] = p[2]; p[2] = p[3];
            if (stream) {
                if (fetch_stream(c, &nf, &ph, &rp, &smp)) nf = (nf + 1) & 0xFFFFF;
                p[3] = smp;
                continue;
            }
            if (loop && nf >= len) {
                nf = ls;
                if (adpcm) { c[13] = c[12]; c[14] = c[15]; }   /* the loop start's decoder state */
            }
            if (adpcm) {
                if (loop && nf == ls) { c[12] = c[13]; c[15] = c[14]; }
                p[3] = (nf >= len) ? 0 : fetch_adpcm(c);
            } else
                p[3] = fetch(c, nf);
            nf = (nf + 1) & 0xFFFFF;
        }
        if (!stream && !loop && nf >= len + 3) { active &= ~(1u << v); continue; }
        if (own && nf >= ls + 3) { active &= ~(1u << v); continue; }      /* W2: the total length */
        int t = frac >> 8;
        int64_t w0a = rom_w0[t], w1a = rom_w1[t];
        int64_t w0b = t ? rom_w0[256 - t] : 0, w1b = t ? rom_w1[256 - t] : 0;
        int64_t acc = p[0] * w0a + p[1] * w1a + p[2] * w1b + p[3] * w0b;
        int64_t vv = acc >> 14;
        int64_t gl = c[4] & 0x1FF, gr = (c[4] >> 16) & 0x1FF;
        mixl += (vv * gl) >> 8;
        mixr += (vv * gr) >> 8;
        c[8] = frac | ((uint32_t)ph << 16);
        c[9] = nf;
        if (stream) c[12] = rp;
        if (stream && !own) lane_rd[(c[0] >> 28) & 1] = nf;
        c[10] = (uint16_t)p[0] | ((uint32_t)(uint16_t)p[1] << 16);
        c[11] = (uint16_t)p[2] | ((uint32_t)(uint16_t)p[3] << 16);
    }
    if (master < master_tgt) master++;
    else if (master > master_tgt) master--;
    *outl = (int16_t)sat((sat(mixl, 18) * master) >> 8, 16);
    *outr = (int16_t)sat((sat(mixr, 18) * master) >> 8, 16);
}

/* ---- the handle trigger ------------------------------------------------- */
static void trigger(int h) {
    uint32_t *H = htab[h & 0xFF];
    int fed = (H[0] >> 31) & 1, lo = fed ? 4 : 3, v;
    uint16_t busy = active | pend_on;
    for (v = lo; v < NV; v++) if (!((busy >> v) & 1)) break;
    int vo = tg_volo_on, po = tg_pano_on;
    tg_volo_on = tg_pano_on = 0;
    if (v == NV) { if (dropped < 255) dropped++; tg_last = 0xFF; return; }
    uint32_t vol = vo ? (tg_volo & 0x1FF) : ((H[2] >> 20) & 0x1FF);
    int pan = po ? tg_pano : (int8_t)((H[3] >> 20) & 0xFF);
    uint32_t gl = vol, gr = vol;
    if (pan > 0) gl = (vol * (uint32_t)(128 - pan)) >> 7;
    if (pan < 0) gr = (vol * (uint32_t)(128 + pan)) >> 7;
    uint32_t *c = cfg[v];
    uint32_t fmt = H[0] & ((1u << 24) | (1u << 29));
    if (fed) {
        c[0] = (H[0] & 0x7FFFF) | fmt | (1u << 27) | (1u << 30);
        c[1] = H[1] & 0x7FFFF;
        c[2] = H[2] & 0xFFFFF;
        c[5] = 0x2D000 + (uint32_t)(v - 4) * 0x1000;
        c[6] = ((H[0] >> 24) & 1) ? 2048 : 4096;
        c[7] = H[1] & 0x7FFFF;
        fv[v] = (struct fv){ 1, 0, (int)((H[0] >> 24) & 1), H[4] & 0xFFFFFF, H[5] & 0xFFFFFF,
                             H[1] & 0x7FFFF, 0, H[1] & 0x7FFFF, H[6] & 0x1FFF };
    } else {
        c[0] = (H[0] & 0x7FFFF) | fmt;
        c[1] = H[1] & 0x7FFFF;
        c[2] = 0;
        c[5] = H[1] >> 19;
        c[6] = 0;
        c[7] = 0;
    }
    c[3] = H[3] & 0xFFFFF;
    c[4] = (gl & 0x1FF) | ((gr & 0x1FF) << 16);
    c[9] = 0;            /* i, so a feed pass before the key-on lands doesn't see the last sound's */
    pend_on |= (uint16_t)(1u << v);
    fstop &= (uint16_t)~(1u << v);
    vhand[v] = (uint8_t)h;
    tg_last = (uint8_t)v;
}

/* ---- the feed pass ------------------------------------------------------ */
static void psram_copy(uint32_t src, uint32_t dst, uint32_t len) {     /* the mover */
    for (uint32_t k = 0; k < len; k++) sram[(dst + k) & 0x7FFFF] = psram[(src - PS_BASE + k) % PS_SPAN];
}
static void feed_pass(void) {
    uint32_t total = 0;
    for (int v = 4; v < NV; v++) {
        struct fv *e = &fv[v];
        if (!e->on) continue;
        if (((fstop >> v) & 1) || !(((active | pend_on) >> v) & 1)) {
            e->on = 0;
            fstop &= (uint16_t)~(1u << v);
            continue;
        }
        uint32_t nf = cfg[v][9] & 0xFFFFF;
        if (!e->ph && nf >= e->head) e->ph = 1;
        uint32_t rs = e->ph ? nf : e->head;
        uint32_t used = ((e->wr - rs) & 0xFFFFF) << e->fsh;
        uint32_t room = used >= 4096 ? 0 : (4096 - used) & ~1u;
        uint32_t n = room < e->cap ? room : e->cap;
        if (e->left < n) n = (e->left + 1) & ~1u;
        if (!n) continue;
        uint32_t base = 0x2D000 + (uint32_t)(v - 4) * 0x1000;
        uint32_t p1 = n < 4096 - e->slot ? n : 4096 - e->slot;
        psram_copy(e->src, base + e->slot, p1);
        if (n > p1) psram_copy(e->src + p1, base, n - p1);
        e->src = (e->src + n) & 0xFFFFFF;
        e->slot = (e->slot + n) & 4095;
        e->left = e->left >= n ? e->left - n : 0;
        e->wr = (e->wr + (n >> e->fsh)) & 0xFFFFF;
        cfg[v][7] = e->wr;
        if (!e->left) e->on = 0;
        total += n;
    }
    fed_last = (uint16_t)total;
}
static uint16_t feeding(void) {
    uint16_t m = 0;
    for (int v = 4; v < NV; v++) if (fv[v].on) m |= (uint16_t)(1u << v);
    return m;
}

/* ---- scenes: register writes at frame boundaries --------------------------
 * Every write here goes through the same register file the 65816 uses, and
 * cmds.txt replays them into the RTL at the same frame. */
static FILE *cmds;
static int cur_frame;

static void reg(int a, int d) {
    fprintf(cmds, "%d W %02X %02X\n", cur_frame, a, d & 0xFF);
    switch (a) {                      /* the model's side of the same write */
    case 0x10: case 0x18: lane_wlat[(a >> 3) & 1] = (lane_wlat[(a >> 3) & 1] & 0xFF00) | (d & 0xFF); break;
    case 0x11: case 0x19: lane_wlat[(a >> 3) & 1] = (lane_wlat[(a >> 3) & 1] & 0x00FF) | ((d & 0xFF) << 8); break;
    case 0x12: case 0x1A: lane_wr[(a >> 3) & 1] = (lane_wlat[(a >> 3) & 1] & 0xFFFF) | ((uint32_t)(d & 0xF) << 16); break;
    case 0x17: own_under = 0; break;             /* $3CA7: a write clears the own-guard count */
    case 0xA: master_tgt = (master_tgt & 0x100) | (d & 0xFF); break;
    case 0xB: master_tgt = (master_tgt & 0xFF) | ((d & 1) << 8); break;
    default: break;
    }
}
static int lat_on, lat_off;
/* a write to the handle page, $3C60 + a */
static void treg(int a, int d) {
    fprintf(cmds, "%d A %04X %02X\n", cur_frame, 0x3C60 + a, d & 0xFF);
    d &= 0xFF;
    switch (a) {
    case 0x0: trigger(d); break;
    case 0x1: tg_volo = (tg_volo & 0x100) | (uint32_t)d; break;
    case 0x2: tg_volo = (tg_volo & 0xFF) | ((uint32_t)(d & 1) << 8); tg_volo_on = 1; break;
    case 0x3: tg_pano = (int8_t)d; tg_pano_on = 1; break;
    case 0x4:                         /* a pass; the hash takes its bytes and who is still fed */
        if (d & 1) {
            feed_pass();
            fed_sum = (uint16_t)(((fed_sum << 1) | (fed_sum >> 15)) + fed_last + feeding());
        }
        break;
    case 0x5: fstop |= (uint16_t)d; break;
    case 0x6: fstop |= (uint16_t)(d << 8); break;
    case 0x7: dropped = 0; break;
    case 0x8: tg_h = d; break;
    case 0x9: tg_w = d & 7; break;
    case 0xA: case 0xB: case 0xC: tg_lat[a - 0xA] = (uint32_t)d; break;
    case 0xD:
        htab[tg_h][tg_w] = tg_lat[0] | (tg_lat[1] << 8) | (tg_lat[2] << 16) | ((uint32_t)d << 24);
        if (++tg_w == 8) { tg_w = 0; tg_h = (tg_h + 1) & 0xFF; }
        break;
    default: break;
    }
}
static void hwrite(int h, uint32_t w0, uint32_t w1, uint32_t w2, uint32_t w3,
                   uint32_t w4, uint32_t w5, uint32_t w6) {
    uint32_t w[8] = { w0, w1, w2, w3, w4, w5, w6, 0 };
    treg(0x8, h); treg(0x9, 0);
    for (int k = 0; k < 8; k++) {
        treg(0xA, w[k] & 0xFF); treg(0xB, (w[k] >> 8) & 0xFF); treg(0xC, (w[k] >> 16) & 0xFF);
        treg(0xD, (w[k] >> 24) & 0xFF);
    }
}
static void keyon(uint16_t m) {
    reg(0x5, m & 0xFF); lat_on = m & 0xFF;
    fprintf(cmds, "%d W %02X %02X\n", cur_frame, 0x6, (m >> 8) & 0xFF);
    pend_on |= m;
}
static void keyoff(uint16_t m) {
    reg(0x7, m & 0xFF); lat_off = m & 0xFF;
    fprintf(cmds, "%d W %02X %02X\n", cur_frame, 0x8, (m >> 8) & 0xFF);
    pend_off |= m;
}
static void cfgw(int v, int w, uint32_t val) {
    fprintf(cmds, "%d W %02X %02X\n", cur_frame, 0x0, (v << 4) | w);
    fprintf(cmds, "%d W %02X %02X\n", cur_frame, 0x1, val & 0xFF);
    fprintf(cmds, "%d W %02X %02X\n", cur_frame, 0x2, (val >> 8) & 0xFF);
    fprintf(cmds, "%d W %02X %02X\n", cur_frame, 0x3, (val >> 16) & 0xFF);
    fprintf(cmds, "%d W %02X %02X\n", cur_frame, 0x4, (val >> 24) & 0xFF);
    cfg[v][w] = val;
}
static void voice(int v, uint32_t base, int w16, int st2, int loop, uint32_t len,
                  uint32_t ls, uint32_t step, int gl, int gr) {
    cfgw(v, 0, base | (w16 << 24) | (st2 << 25) | (loop << 26));
    cfgw(v, 1, len);
    cfgw(v, 2, ls);
    cfgw(v, 3, step);
    cfgw(v, 4, (uint32_t)gl | ((uint32_t)gr << 16));
}

static uint32_t rng = 12345;
static uint32_t rnd(void) { rng = rng * 1103515245u + 12345u; return rng >> 8; }

static double test_wave(int kind, int i) {
    if (kind == 0) return sin(i * 0.087) * 30000 * exp(-i / 2500.0) + sin(i * 0.31) * 2000;
    if (kind == 2) return sin(i * 0.4) * 3;          /* near silence: the index sits at 0 */
    if (i < 1200) return sin(i * 0.05) * 9000;
    return ((i / 40) & 1) ? 32000 : -32000;          /* a square: big steps, then none */
}

static void ima_encode(uint32_t at, uint32_t B, int n, int kind) {
    int spb = 2 * B - 7, idx = 0;
    int32_t pred = 0;
    for (int s0 = 0; s0 < n; s0 += spb) {
        uint32_t blk = at + (uint32_t)(s0 / spb) * B;
        pred = (int32_t)round(test_wave(kind, s0));
        sram[blk] = (uint8_t)pred; sram[blk + 1] = (uint8_t)(pred >> 8);
        sram[blk + 2] = (uint8_t)idx; sram[blk + 3] = 0;
        for (int j = 0; j < spb - 1; j++) {
            int32_t want = (int32_t)round(test_wave(kind, s0 + 1 + j)), d = want - pred;
            int32_t step = ima_step[idx];
            int nib = 0;
            if (d < 0) { nib = 8; d = -d; }
            if (d >= step) { nib |= 4; d -= step; }
            if (d >= step / 2) { nib |= 2; d -= step / 2; }
            if (d >= step / 4) { nib |= 1; }
            ima_nib(&pred, &idx, nib);
            uint8_t *b = &sram[blk + 4 + (j >> 1)];
            *b = (j & 1) ? (uint8_t)((*b & 0x0F) | (nib << 4)) : (uint8_t)((*b & 0xF0) | nib);
        }
    }
}

static void fill_audio(void) {
    /* $00000: 16-bit sine-ish ramp table; $08000: 8-bit noise-ish;
     * $10000: 16-bit stereo interleaved; the rest pseudo-random */
    for (int i = 0; i < SCENE_SPAN; i++) sram[i] = (uint8_t)rnd();
    for (uint32_t i = 0; i < PS_SPAN; i++) psram[i] = (uint8_t)(i * 13 + (i >> 9));   /* PSRAM: a pattern ... */
    for (int i = 0; i < 4096; i++) {
        int16_t s = (int16_t)(sin(i * 2 * M_PI / 97.0) * 30000);
        sram[2 * i] = (uint8_t)s; sram[2 * i + 1] = (uint8_t)(s >> 8);
    }
    for (int i = 0; i < 2048; i++) {
        int16_t l = (int16_t)(sin(i * 2 * M_PI / 50.0) * 20000);
        int16_t r = (int16_t)(((i * 523) % 65536) - 32768) / 2;
        sram[0x10000 + 4 * i] = (uint8_t)l; sram[0x10000 + 4 * i + 1] = (uint8_t)(l >> 8);
        sram[0x10000 + 4 * i + 2] = (uint8_t)r; sram[0x10000 + 4 * i + 3] = (uint8_t)(r >> 8);
    }
    /* scene 3: lane 0's file at $16000, 800 stereo frames: a 220 Hz sine left,
     * a sawtooth right. Its first 300 frames are also the resident head at
     * $15000. Lane 1's file is the sine table at $00000. Rings: lane 0 at
     * $14000 (500 frames), lane 1 at $1C000 (300 frames) -- not powers of
     * two, so the wrap at the ring's size is exercised. */
    for (int i = 0; i < 800; i++) {
        int16_t l = (int16_t)(sin(i * 2 * M_PI / 213.0) * 22000);
        int16_t r = (int16_t)((i % 61) * 900 - 27000);
        sram[0x16000 + 4 * i] = (uint8_t)l; sram[0x16000 + 4 * i + 1] = (uint8_t)(l >> 8);
        sram[0x16000 + 4 * i + 2] = (uint8_t)r; sram[0x16000 + 4 * i + 3] = (uint8_t)(r >> 8);
    }
    memcpy(&sram[0x15000], &sram[0x16000], 300 * 4);
    memset(&sram[0x14000], 0xA5, 512 * 4);           /* stale ring: must never be heard */
    memset(&sram[0x1C000], 0x5A, 1024 * 2);
    /* scene 4: IMA ADPCM, encoded here the standard way. A: block align 256
     * (505 samples), 3000 samples of a decaying 600-ish Hz tone at $1D000.
     * B: block align 512 (1017 samples), 2100 samples that end in a square
     * wave, to drive the step index to both of its clamps, at $1E000; its
     * second block's header carries index 100, which must clamp to 88. */
    memcpy(&psram[0x0000], &sram[0x00000], 8192);         /* ... with the sine table at $400000 */
    memcpy(&psram[0x8000], &sram[0x08000], 4096);         /* ... and the 8-bit sound at $408000 */
    ima_encode(0x1D000, 256, 3000, 0);
    ima_encode(0x1E000, 512, 2100, 1);
    sram[0x1E000 + 512 + 2] = 100;
    sram[0x1E000 + 512 + 4] = 0x00;    /* its first four nibbles lower the index (87, 86, ... */
    sram[0x1E000 + 512 + 5] = 0x00;    /* ... not 88, 87, ...) with small steps up, off the rails */
    ima_encode(0x1F000, 256, 1000, 2);  /* C: near silence, to hold the index at its 0 clamp */
    for (int i = 0; i < 300; i++) sram[0x1F800 + i] = (uint8_t)(128 + 100 * sin(i * 0.21));   /* 8-bit unsigned */
    /* the extremes, so saturation and the interpolator's overshoot get exercised */
    for (int i = 0; i < 64; i++) {
        int16_t s = (i & 1) ? 32767 : -32768;
        sram[0x18000 + 2 * i] = (uint8_t)s; sram[0x18000 + 2 * i + 1] = (uint8_t)(s >> 8);
    }
}

/* ---- scene 3's ARM: what the firmware's stream service does, frame by frame.
 * It reads the lane's rd, and while a chunk fits it copies file frames into
 * the ring at slot (wr - start) mod size, wrapping at the file's end to its
 * loop point,
 * then publishes the new wr: lane 0 through the 65816's registers, lane 1
 * through the MCU port, so both paths are covered. */
struct lane_arm { int open, stalled; uint32_t file, frames, loop, fb, ring_base, ring, wr, fpos, chunk, start; };
static struct lane_arm arm[2];

static void blkcopy(uint32_t src, uint32_t dst, uint32_t len) {
    fprintf(cmds, "%d C %05X %05X %X\n", cur_frame, src, dst, len);
    memmove(&sram[dst], &sram[src], len);
}

static void publish(int lane, uint32_t wr) {
    if (lane == 0) {
        reg(0x10, wr & 0xFF); reg(0x11, (wr >> 8) & 0xFF); reg(0x12, (wr >> 16) & 0xF);
    } else {
        fprintf(cmds, "%d M %X %05X\n", cur_frame, lane, wr & 0xFFFFF);
        lane_wr[lane] = wr & 0xFFFFF;
    }
}

static void arm_service(void) {
    for (int ln = 0; ln < 2; ln++) {
        struct lane_arm *a = &arm[ln];
        if (!a->open || a->stalled) continue;
        uint32_t ring = a->ring;
        for (;;) {
            uint32_t used = (a->wr - lane_rd[ln]) & 0xFFFFF;
            if (ring - used < a->chunk) break;
            uint32_t left = a->chunk;
            while (left) {
                uint32_t slot = ((a->wr - a->start) & 0xFFFFF) % ring;
                uint32_t n = left;
                if (n > ring - slot) n = ring - slot;          /* split at the ring's end */
                if (n > a->frames - a->fpos) n = a->frames - a->fpos;   /* and at the file's */
                blkcopy(a->file + a->fpos * a->fb, a->ring_base + slot * a->fb, n * a->fb);
                a->wr = (a->wr + n) & 0xFFFFF;
                a->fpos += n;
                if (a->fpos == a->frames) a->fpos = a->loop;   /* the seam */
                left -= n;
            }
            publish(ln, a->wr);
        }
    }
}

/* ---- scene 5's feeder: what the 65816 does in hx_frame_begin, per voice.
 * It reads the voice's i (W9, as the 65816 reads it back), copies from the
 * sound's source into the ring at its own write slot while the ring has room,
 * split at the ring's end, then publishes the new write index in W7. */
struct feed { int on, stalled, v, v2; uint32_t src, left, fb, ring_base, ring, head, wr, slot; };
static struct feed fd[4];

static void feed_service(void) {
    for (int k = 0; k < 4; k++) {
        struct feed *e = &fd[k];
        if (!e->on || e->stalled || !e->left) continue;
        uint32_t nf = cfg[e->v][9] & 0xFFFFF;
        uint32_t rs = nf > e->head ? nf : e->head;
        uint32_t used = (e->wr - rs) & 0xFFFFF;
        uint32_t room = e->ring - used, n = room < e->left ? room : e->left;
        if (!n) continue;
        while (n) {
            uint32_t m = n < e->ring - e->slot ? n : e->ring - e->slot;
            blkcopy(e->src, e->ring_base + e->slot * e->fb, m * e->fb);
            e->src += m * e->fb; e->slot = (e->slot + m) % e->ring;
            e->wr = (e->wr + m) & 0xFFFFF; e->left -= m; n -= m;
        }
        cfgw(e->v, 7, e->wr);
        if (e->v2 >= 0) cfgw(e->v2, 7, e->wr);      /* a stereo pair shares the ring */
    }
}

static void own_voice(int v, uint32_t head, uint32_t head_len, uint32_t total, int w16, int st2,
                      uint32_t ring_base, uint32_t ring, uint32_t step, int gl, int gr) {
    cfgw(v, 0, head | ((uint32_t)w16 << 24) | ((uint32_t)st2 << 25) | (1u << 27) | (1u << 30));
    cfgw(v, 1, head_len);
    cfgw(v, 2, total);
    cfgw(v, 3, step);
    cfgw(v, 4, (uint32_t)gl | ((uint32_t)gr << 16));
    cfgw(v, 5, ring_base);
    cfgw(v, 6, ring);
    cfgw(v, 7, head_len);
}

static void scene_writes(int scene, int f) {
    cur_frame = f;
    if (scene == 6) {                 /* handles, and the feed pass in the core */
        if (f == 0) {
            reg(0xA, 0x00); reg(0xB, 0x01);
            /* (the volumes are low so the storm doesn't clip: a clipped
             *  sample hides what the voices under it play) */
            /* h0: fed 16-bit, head 300 frames at $00000 (the sine table), the
             *     whole sound in PSRAM at $400000, 3000 frames (the
             *     2048-frame ring wraps), vol 30, pan +40, step 3.0, cap 12 */
            hwrite(0, 0x00000 | (1u << 24) | (1u << 31), 300, 3000 | (30u << 20), 0x30000 | (40u << 20),
                   PS_BASE + 600, (3000 - 300) * 2, 12);
            /* h1: fed 8-bit, head 50 at $08000, PSRAM $408000, 3501 frames (a
             *     4096-frame ring; odd, so the last piece rounds up), vol 40,
             *     centre, 3.9, cap 8 */
            hwrite(1, 0x08000 | (1u << 31), 50, 3501 | (40u << 20), 0x3E666,
                   PS_BASE + 0x8000 + 50, 3501 - 50, 8);
            /* h2: resident 16-bit, the extremes at $18000, 64 frames, vol 90, pan -100 */
            hwrite(2, 0x18000 | (1u << 24), 64, 90u << 20, 0x1C000 | ((uint32_t)(uint8_t)-100 << 20), 0, 0, 0);
            /* h3: resident 8-bit unsigned at $1F800, 300 frames, vol 60, pan 127 */
            hwrite(3, 0x1F800, 300, 60u << 20, 0x0C000 | (127u << 20), 0, 0, 0);
            /* h200: a record far up the table, fed 16-bit, no head (the first
             *     pass must feed it before its first frame), 2500 frames, 2.0, cap 10 */
            hwrite(200, 0x00000 | (1u << 24) | (1u << 31), 0, 2500 | (30u << 20), 0x20000,
                   PS_BASE, 2500 * 2, 10);
            /* h4: fed 8-bit, a long head (3000 of the 4096-frame ring) at
             *     $08000, 9000 frames, step 3.5, cap 4096: the room, not the
             *     cap, sets the first passes, so the head's end is the place */
            hwrite(4, 0x08000 | (1u << 31), 3000, 9000 | (40u << 20), 0x38000,
                   PS_BASE + 0x8000 + 3000, 9000 - 3000, 4096);
            treg(0x0, 0);                                    /* voice 4 */
            treg(0x3, (uint8_t)-60); treg(0x0, 1);           /* voice 5, panned -60 */
            treg(0x0, 2);                                    /* voice 3: resident */
            treg(0x1, 0x50); treg(0x2, 0x00); treg(0x0, 3);  /* voice 6, volume 80 */
            treg(0x0, 1);                                    /* voice 7, the defaults again */
        }
        if (f == 5) for (int k = 0; k < 10; k++) treg(0x0, k & 1 ? 200 : 0);   /* 8 more fit; 2 dropped */
        if (f == 6) treg(0x0, 2);                            /* resident: none free either */
        if (f == 7) treg(0x7, 0);                            /* dropped back to 0 ... */
        if (f == 8) treg(0x0, 3);                            /* ... and one more: 1 */
        if (f == 450) { treg(0x1, 0x60); treg(0x2, 0x00); treg(0x3, 20); treg(0x0, 1); }   /* 96, +20 */
        if (f == 200) treg(0x5, 0x20);                       /* voice 5: feeding stopped, still playing */
        if (f == 260) keyoff(0x0020);                        /* ... then off (hx_voice_stop does both) */
        if (f == 250) keyoff(0x0080);                        /* voice 7: off mid-feed, its feeding not told */
        if (f == 1000) treg(0x0, 4);                         /* the long head */
        if (f == 1399) treg(0x0, 0);                         /* the last frame: still being fed */
        treg(0x4, 1);                                        /* the frame's feed pass (hx_frame_begin) */
        return;
    }
    if (scene == 5) {                 /* own-guard voices: PSRAM sound effects */
        if (f == 0) {
            reg(0xA, 0x00); reg(0xB, 0x01);
            /* A: 16-bit mono, 700 frames of the sine table at $00000, its
             * first 300 the head (in place), the rest through a 120-frame
             * ring at $14000, 1.25x; its feeder stalls from 260 to 420, so
             * the ring runs dry and the voice holds its place */
            own_voice(0, 0x00000, 300, 700, 1, 0, 0x14000, 120, 0x14000, 200, 120);
            fd[0] = (struct feed){ 1, 0, 0, -1, 0x00000 + 300 * 2, 700 - 300, 2, 0x14000, 120, 300, 300, 0 };
            /* B: 8-bit mono (unsigned), no head, 500 frames of $08000 through
             * a 133-frame ring at $1C000, 1.3x; again from the start at 300 */
            own_voice(1, 0x08000, 0, 500, 0, 0, 0x1C000, 133, 0x14CCC, 160, 160);
            fd[1] = (struct feed){ 1, 0, 1, -1, 0x08000, 500, 1, 0x1C000, 133, 0, 0, 0 };
            /* C: 16-bit stereo pair from $10000, head 100 frames, 600 frames
             * through a 90-frame ring at $1D000, 0.9x */
            own_voice(2, 0x10000, 100, 600, 1, 1, 0x1D000, 90, 0x0E666, 180, 0);
            own_voice(3, 0x10002, 100, 600, 1, 1, 0x1D002, 90, 0x0E666, 0, 180);
            fd[2] = (struct feed){ 1, 0, 2, 3, 0x10000 + 100 * 4, 600 - 100, 4, 0x1D000, 90, 100, 100, 0 };
            /* D: W7 far ahead of a 100-frame ring (a feeder that overran):
             * the own guard only refuses a reader that is ahead, so this
             * plays whatever the ring holds, where a lane guard would refuse */
            own_voice(4, 0x18000, 0, 280, 1, 0, 0x1E000, 100, 0x10000, 90, 90);
            cfgw(4, 7, 300);
            /* E: W7 behind the reader (-16) for 20 frames: every ring fetch
             * refused; then 200 written, and it plays out */
            own_voice(5, 0x18000, 0, 200, 1, 0, 0x1E800, 100, 0x10000, 90, 90);
            cfgw(5, 7, 0xFFFF0);
            /* F: a lane-guarded stream on lane 0 beside them, 150 frames
             * written: its rd must be the only one published */
            voice(6, 0x00000, 1, 0, 0, 0, 0, 0x10000, 50, 50);
            cfgw(6, 0, 0x00000 | (1u << 24) | (1u << 27));
            cfgw(6, 5, 0x1F000); cfgw(6, 6, 200);
            reg(0x10, 150); reg(0x11, 0); reg(0x12, 0);
            keyon(0x007F);
        }
        if (f == 20) cfgw(5, 7, 200);
        if (f == 40) reg(0x17, 0);                           /* the own-guard count cleared */
        if (f == 190) keyoff(0x0040);                        /* F off: its underruns stop */
        if (f == 260) fd[0].stalled = 1;
        if (f == 420) fd[0].stalled = 0;
        if (f == 300) {                                      /* B again from the start */
            own_voice(1, 0x08000, 0, 500, 0, 0, 0x1C000, 133, 0x14CCC, 160, 160);
            fd[1] = (struct feed){ 1, 0, 1, -1, 0x08000, 500, 1, 0x1C000, 133, 0, 0, 0 };
            keyon(0x0002);
        }
        feed_service();
        if (f == 719)
            for (int v = 0; v < 7; v++) fprintf(stderr, "v%d nf %u active %d\n", v, cfg[v][9] & 0xFFFFF, (active >> v) & 1);
        return;
    }
    if (scene == 3) {
        if (f == 0) {
            reg(0xA, 0x00); reg(0xB, 0x01);
            /* lane 0: stereo pair, head 300 frames at $15000, ring $14000 (500) */
            arm[0] = (struct lane_arm){ 1, 0, 0x16000, 800, 500, 4, 0x14000, 500, 300, 300, 128, 300 };
            arm[1] = (struct lane_arm){ 1, 0, 0x00000, 200, 50, 2, 0x1C000, 300, 0, 0, 100, 0 };
            publish(0, 300);                                /* the head is "written" */
            publish(1, 0);
            voice(0, 0x15000, 1, 1, 0, 300, 0, 0x30000, 150, 0);
            cfgw(0, 0, 0x15000 | (1u << 24) | (1u << 25) | (1u << 27));
            cfgw(0, 5, 0x14000); cfgw(0, 6, 500);
            voice(1, 0x15002, 1, 1, 0, 300, 0, 0x30000, 0, 150);
            cfgw(1, 0, 0x15002 | (1u << 24) | (1u << 25) | (1u << 27));
            cfgw(1, 5, 0x14002); cfgw(1, 6, 500);
            /* lane 1: mono, no head (a prepared stream), 0.75x */
            voice(2, 0x00000, 1, 0, 0, 0, 0, 0x0C000, 110, 110);
            cfgw(2, 0, 0x00000 | (1u << 24) | (1u << 27) | (1u << 28));
            cfgw(2, 5, 0x1C000); cfgw(2, 6, 300);
            cfgw(2, 12, 123);                               /* stale ring position: keyon must clear it */
            keyon(0x0003);
        }
        if (f == 6) keyon(0x0004);
        if (f == 150) arm[0].stalled = 1;                  /* the card stalls ... */
        if (f == 330) arm[0].stalled = 0;                  /* ... and comes back */
        arm_service();
        return;
    }
    if (scene == 4) {                 /* IMA ADPCM and unsigned 8-bit */
        if (f == 0) {
            reg(0xA, 0x00); reg(0xB, 0x01);
            /* A: 3.0x, 900 samples looping from 700 (mid-block 1): loops at
             * about frame 300, then every ~67 frames, restoring the snapshot */
            voice(0, 0x1D000, 0, 0, 1, 900, 700, 0x30000, 200, 200);
            cfgw(0, 0, 0x1D000 | (1u << 26) | (1u << 29)); cfgw(0, 5, 256);
            /* A again at 3.6x, 1400 samples looping from 1: blocks crossed
             * mid-pass, and a loop near frame 389 */
            voice(1, 0x1D000, 0, 0, 1, 1400, 1, 0x39999, 120, 40);
            cfgw(1, 0, 0x1D000 | (1u << 26) | (1u << 29)); cfgw(1, 5, 256);
            /* B: 4.0x, 1500 samples, plays once and ends near frame 376: the
             * corrupt header at 1017 (index 100 -> 88) and the square's clamps */
            voice(2, 0x1E000, 0, 0, 0, 1500, 0, 0x40000, 60, 180);
            cfgw(2, 0, 0x1E000 | (1u << 29)); cfgw(2, 5, 512);
            /* 8-bit unsigned, looping */
            voice(3, 0x1F800, 0, 0, 1, 300, 30, 0x0C000, 150, 150);
            /* C: near silence at 2.5x, looping whole */
            voice(4, 0x1F000, 0, 0, 1, 1000, 0, 0x28000, 511, 511);
            cfgw(4, 0, 0x1F000 | (1u << 26) | (1u << 29)); cfgw(4, 5, 256);
            /* stale decoder state that keyon must clear */
            cfgw(0, 13, 0x0050ABCD); cfgw(0, 14, 0x12345678);
            keyon(0x001F);
        }
        if (f == 250) keyon(0x0002);                       /* retrigger mid-decode */
        if (f == 300) cfgw(1, 3, 0x14000);                 /* bend */
        return;
    }
    if (scene == 1) {                 /* one voice, step 1.0: output is the samples */
        if (f == 0) {
            reg(0xA, 0x00); reg(0xB, 0x01);                /* master target 256 */
            voice(0, 0x00000, 1, 0, 1, 4096, 0, 0x10000, 256, 256);
            keyon(0x0001);
        }
        return;
    }
    /* scene 2: everything at once */
    if (f == 0) {
        reg(0xA, 0xC0); reg(0xB, 0x00);                    /* master target 192 */
        voice(0, 0x00000, 1, 0, 1, 200, 100, 0x0B3A2, 200, 60);    /* 0.70x, loops at 100 */
        voice(1, 0x10000, 1, 1, 1, 2048, 0, 0x0F0E1, 256, 0);      /* stereo L */
        voice(2, 0x10002, 1, 1, 1, 2048, 0, 0x0F0E1, 0, 256);      /* stereo R */
        voice(3, 0x08000, 0, 0, 0, 900, 0, 0x08000, 300, 300);     /* 8-bit, 0.5x, ends */
        voice(4, 0x18000, 1, 0, 1, 64, 10, 0x1C000, 511, 511);     /* extremes, 1.75x, loops at 10 */
        voice(5, 0x0A000, 0, 0, 0, 50, 0, 0x3E000, 128, 400);      /* 3.875x, short */
        keyon(0x003F);
    }
    if (f == 40) {
        for (int v = 6; v < 16; v++)
            voice(v, (rnd() & 0xFFFF), rnd() & 1, 0, rnd() & 1, 200 + (rnd() & 1023),
                  rnd() & 63, 0x02000 + (rnd() % 0x30000), rnd() & 0x1FF, rnd() & 0x1FF);
        keyon(0xFFC0);
    }
    if (f == 120) keyoff(0x0300);                          /* two voices off */
    if (f == 150) { cfgw(0, 3, 0x2A000); cfgw(0, 4, 50 | (300u << 16)); }  /* bend + pan */
    if (f == 200) keyon(0x0011);                           /* retrigger two */
    if (f == 260) { reg(0xA, 0x40); reg(0xB, 0x00); }      /* master down to 64 */
    if (f == 330) { keyon(0x0100); keyoff(0x0100); }       /* on + off same frame: on wins */
}

static void write_psram_hex(const char *dir) {
    char p[512]; snprintf(p, sizeof p, "%s/psram.hex", dir);
    FILE *f = fopen(p, "w");
    for (uint32_t i = 0; i < PS_SPAN; i++) fprintf(f, "%02X\n", psram[i]);
    fclose(f);
}

static void write_sram_hex(const char *dir) {
    char p[512]; snprintf(p, sizeof p, "%s/sram.hex", dir);
    FILE *f = fopen(p, "w");
    for (int i = 0; i < SCENE_SPAN; i++) fprintf(f, "%02X\n", sram[i]);
    fclose(f);
}

int main(int argc, char **argv) {
    make_rom();
    if (argc >= 3 && !strcmp(argv[1], "rom")) {
        FILE *f = fopen(argv[2], "w");
        for (int i = 0; i < 256; i++)
            fprintf(f, "%04X%04X\n", (uint16_t)rom_w1[i], (uint16_t)rom_w0[i]);
        fclose(f);
        return 0;
    }
    if (argc < 4 || strcmp(argv[1], "scene")) {
        fprintf(stderr, "usage: mix_ref rom <file> | mix_ref scene <n> <dir>\n");
        return 2;
    }
    int scene = atoi(argv[2]);
    const char *dir = argv[3];
    int frames = (scene == 1) ? 200 : (scene == 5) ? 720 : (scene == 6) ? 1400 : 420;
    char p[512];
    fill_audio();
    write_sram_hex(dir);
    write_psram_hex(dir);
    snprintf(p, sizeof p, "%s/cmds.txt", dir);  cmds = fopen(p, "w");
    snprintf(p, sizeof p, "%s/expected.txt", dir);
    FILE *exp = fopen(p, "w");
    for (int f = 0; f < frames; f++) {
        int16_t l, r;
        scene_writes(scene, f);
        pass(&l, &r);
        fprintf(exp, "%d %04X %04X\n", f, (uint16_t)l, (uint16_t)r);
    }
    fprintf(exp, "X %02X %02X %05X %05X %X %02X %04X %02X %04X %02X %04X %04X\n", lane_under[0], lane_under[1], lane_rd[0], lane_rd[1],
            (unsigned)((cfg[0][8] >> 16) & 1), own_under, active, dropped, feeding(), tg_last, fed_last, fed_sum);
    fclose(cmds); fclose(exp);
    (void)lat_on; (void)lat_off;
    return 0;
}
