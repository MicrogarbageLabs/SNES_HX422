/* ============================================================
 *  r3d_hxv.c -- pack the 3D reference model's frames into a clip the
 *  192hq FMV player plays (snes/hxaudio/hx_fmv2.c, hxrt/fmv2.asm), so the
 *  3D core's VRAM layout, bandwidth and flip run on the cart before any
 *  RTL exists (docs/3d-core.md, build order step 2).
 *
 *  Input: a directory from `r3d_ref fly <dir> <n>`: f000.rec ... and
 *  cgram.bin. Output: a .hxv, header version 4, that is also a WAVE (a
 *  silent soundtrack, or -wav: 44.1 kHz stereo 16-bit PCM, looped or cut
 *  to the clip's length; the player's clock is the soundtrack).
 *
 *  The player is driven by the header's run table, so the 3D layout is
 *  nothing but data to it:
 *
 *    VRAM (bytes)   $0000-$99FF BG1 slots 0-1231, $A000-$ECFF BG3 slots,
 *                   the one tilemap at $F800 (the player writes the static
 *                   map to word $7C00; docs/3d-core.md has $F000, both free)
 *    even frames    slots 0-719:   BG12NBA $00, BG34NBA $05
 *    odd frames     slots 512-1231: BG12NBA $02, BG34NBA $06
 *
 *    record n (frame n, used while n-1 is on screen):
 *      S0 siphon   BG3, the slots n-1 isn't using, first 256 tiles  4,096
 *      V1 vblank   BG1, the same slots, first 256 tiles             8,192
 *      S1 siphon   BG3, the last 256                                4,096
 *      V2 vblank   BG1, the last 256                                8,192
 *      S2          nothing
 *      V0 flip     BG1 shared slots 512-719 (6,656), BG3 shared
 *                  (3,328), CGRAM (256); then the two base writes  10,240
 *    34,816 B, padded to the player's 38,400 (75 sectors).
 *
 *  The player's limits (hx_fmv2_runs): siphon passes exactly 4,096 B,
 *  nothing in S2, at most 4 runs a vblank. V1/V2 at 8,192 and V0 at 10,240
 *  are under what the 192hq clips already carry (9,648 and 10,880).
 *
 *  The moon (when the flight's directory has moonart.bin, from r3d_ref
 *  -bg2): BG2, 32 x 32, with its own map. The player's layout leaves
 *  $F000-$F7FF free, so BG2 gets a whole map there (word $7800), every
 *  entry the blank tile ($7F7F: tile 895, $EFE0, zero) but the moon's 16;
 *  its 12 tiles at $ED00 (tiles 872-883 from BG2's base $8000, BG12NBA's
 *  high nibble 4). BG2 is masked outside window 1 (the picture) or outside
 *  window 2 (the moon's columns), so it needs no band: each record carries
 *  6 bytes after V2's runs (WH2, WH3, BG2HOFS, BG2VOFS, read by the player
 *  at V2 and written at the flip with the picture), and the static block
 *  the entries (32 B) and tiles (384 B) after its track table. The core's
 *  own layout has no free 2 KB; there the band does it (docs/3d-core.md).
 *  Header: +218 = 6 (the bytes after V2), +219 = 1 (the moon).
 *
 *  The colour families (a flight from r3d_ref -fam: its CGRAM's byte 254 has
 *  bit 7, the brightness in the low nibble, COLDATA in word 126): +221 = 1,
 *  and 4 more bytes after V2's runs (after the moon's): COLDATA's three
 *  writes ($20|r, $40|g, $80|b) and the master brightness, from each frame's
 *  CGRAM. The player subtracts BG3 and writes them at the flip (fmv2.asm);
 *  +218 counts them with the moon's (4, or 10).
 *
 *  The sky's gradient (a flight from r3d_ref -skybg2: fNNN.bd, the backdrop's colour for each of the
 *  192 rows): +222 = 1. HDMA channel 5 leaves the siphon for it (fmv2.asm), so S0 and S1 are 3,416 B
 *  and their last 680 B go in V1 and V2 as runs of their own; each record's table, 192 rows of
 *  0, 0, the colour (768 B, mode 3's $2121, $2121, $2122, $2122), goes in V1 as a run to WRAM (target
 *  2), into the buffer of its parity (0 or 768; the player's two in $7F): V1 9,640 B, V2 8,872 B.
 *
 *  The sky on BG2 (a flight from r3d_ref -skytiles: fNNN.b2r, the 192 rows' colours as BG2 shows them,
 *  then BG2VOFS): +223 = 1 with the moon's path (+219 = 1, its 6 bytes and windows; no moonart). The
 *  player makes BG2's tiles and map itself (hx_fmv2.c): tiles 872-886 ($ED00) solid in colours 1-15,
 *  and map row R every column band clamp(R - 7, 1, 15), palette 1; each record's 6 bytes are WH2 8,
 *  WH3 247, HOFS 0 and the frame's VOFS, and the bands' colours (CGRAM 17-31) ride in its CGRAM.
 *
 *  Check: the file is replayed through a VRAM and CGRAM model by its own
 *  header (offsets, phases, VMADDs, the flip bytes, the static map), and
 *  after every flip the picture the PPU would show (tilemap -> tile ->
 *  planes, both layers) must equal the frame's record decoded directly;
 *  no siphon or V1/V2 write may touch a word the frame on screen reads.
 *  Nothing is written unless every frame checks. -break K plants a fault
 *  (1: S0's odd VMADD on the shared slots, 2: the odd BG34NBA, 3: V0's
 *  CGRAM run one colour on); each must fail. With the moon, BG2 is also
 *  read back through its map, scroll and window 2 every frame against the
 *  art, and no run may write its map or tiles; -break 4 shifts BG2VOFS.
 *
 *  -live: a clip for the PC emulator's 3D core (emu/r3d.c), which renders
 *  its records as the game plays: the header marked live (+220 = 'L') and
 *  65,000 frames long, the soundtrack two seconds of silence at least (the
 *  player's clock runs on into silence past its end), and the flight's
 *  records kept only as the check's.
 *
 *  Build: gcc -std=c11 -Wall -O2 tools/r3d_hxv.c -o build/r3d_hxv.exe
 *  -wav: a WAV with a loop in its smpl chunk (tools/music-wav.ps1) plays its intro once, then the
 *  loop over and over, to the clip's length; without one, the whole file repeats.
 *
 *  Usage: r3d_hxv [-live] [-wav in.wav] [-break K] <flydir> <frames> <out.hxv>
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#define W        240
#define H        192
#define TCOL     30
#define NTILE    720
#define OFF      512
#define NSHARE   208
#define RECIN    (NTILE * 48)              /* the model's record, 34,560 */
#define REC      38400u                    /* the player's record */
#define SECTOR   512u
#define RATE     44100u
#define SPF      (RATE / 20)
#define MAPW     0x7C00u                   /* the player's static map, words */
#define BG2W     0x7B00u                   /* and its BG2 rows (unused: no subtitles) */
#define MOONMAP  0x7800u                   /* the moon: BG2's own map (words, byte $F000) */
#define MOONTIL  0x7680u                   /* its 12 tiles (byte $ED00: tiles 872-883 from $8000) */
#define MOONBLK  0x7F7Fu                   /* every other entry: tile 895 ($EFE0, zero), transparent */
#define MOONB    6u                        /* bytes after V2's runs: WH2, WH3, HOFS, VOFS */
#define FAMB     4u                        /* and the colour families': COLDATA's three writes, the brightness */
#define NRUN_MAX 10
#define SIP_G    3416u                     /* -skybg2: a siphon pass without channel 5 (680 B) */
#define GRADB    768u                      /* the gradient's table: 192 rows of 4 B */

static void die(const char *m) { fprintf(stderr, "r3d_hxv: %s\n", m); exit(1); }
static void put16(uint8_t *b, uint32_t v) { b[0] = (uint8_t)v; b[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *b, uint32_t v) { put16(b, v & 0xFFFF); put16(b + 2, v >> 16); }
static uint32_t rd16(const uint8_t *b) { return b[0] | (uint32_t)b[1] << 8; }
static uint32_t rd32(const uint8_t *b) { return rd16(b) | rd16(b + 2) << 16; }

/* the runs, in record order: where in the model's record, bytes, phase,
 * target (0 VRAM, 1 CGRAM), VMADD even, odd */
typedef struct { uint32_t src, len, phase, target, vm[2]; } run_t;
static int NRUN = 7;
static run_t run[NRUN_MAX] = {
    { 16384, 4096, 0, 0, { 0x5000, 0x6680 } },   /* S0: BG3 slots 0-255 / 720-975 */
    {     0, 8192, 1, 0, { 0x0000, 0x2D00 } },   /* V1: BG1 the same */
    { 20480, 4096, 2, 0, { 0x5800, 0x6E80 } },   /* S1: BG3 slots 256-511 / 976-1231 */
    {  8192, 8192, 3, 0, { 0x1000, 0x3D00 } },   /* V2: BG1 the same */
    { 24576, 6656, 5, 0, { 0x2000, 0x2000 } },   /* V0: BG1 shared slots 512-719 */
    { 31232, 3328, 5, 0, { 0x6000, 0x6000 } },   /* V0: BG3 shared */
    { RECIN,  256, 5, 1, { 0, 0 } },             /* V0: CGRAM, from the model's cgram.bin */
};
/* -skybg2's: the siphon without channel 5, its tails in V1 and V2, the gradient's table in V1 */
static const run_t run_g[NRUN_MAX] = {
    { 16384, SIP_G, 0, 0, { 0x5000, 0x6680 } },                                  /* S0 */
    {     0, 8192, 1, 0, { 0x0000, 0x2D00 } },                                   /* V1: BG1 */
    { 16384 + SIP_G, 4096 - SIP_G, 1, 0, { 0x5000 + SIP_G / 2, 0x6680 + SIP_G / 2 } },   /* V1: S0's tail */
    { RECIN + 256, GRADB, 1, 2, { 0, GRADB } },                                  /* V1: the gradient, to WRAM */
    { 20480, SIP_G, 2, 0, { 0x5800, 0x6E80 } },                                  /* S1 */
    {  8192, 8192, 3, 0, { 0x1000, 0x3D00 } },                                   /* V2: BG1 */
    { 20480 + SIP_G, 4096 - SIP_G, 3, 0, { 0x5800 + SIP_G / 2, 0x6E80 + SIP_G / 2 } },   /* V2: S1's tail */
    { 24576, 6656, 5, 0, { 0x2000, 0x2000 } },
    { 31232, 3328, 5, 0, { 0x6000, 0x6000 } },
    { RECIN,  256, 5, 1, { 0, 0 } },
};
static uint8_t gbuf[2 * GRADB];            /* the check's model of the player's two tables */
static const uint8_t NBA12[2] = { 0x00, 0x02 }, NBA34[2] = { 0x05, 0x06 };

static uint8_t *readall(const char *path, long *n) {
    FILE *f = fopen(path, "rb");
    uint8_t *b;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); *n = ftell(f); fseek(f, 0, SEEK_SET);
    b = malloc((size_t)*n + 1);
    if (!b || fread(b, 1, (size_t)*n, f) != (size_t)*n) die("read failed");
    fclose(f);
    return b;
}

/* ---- the check's model of the SNES side ---- */
static uint16_t vram[32768], cgram[256];
static uint8_t onscreen[32768];            /* words the frame on screen reads */

/* the picture through the PPU: colour index per pixel (BG1 4 bits, BG3 2 bits << 4) */
static void ppu(int nba12, int nba34, int sc, uint8_t *out) {
    uint32_t b1 = (uint32_t)(nba12 & 15) << 12, b3 = (uint32_t)(nba34 & 15) << 12, map = (uint32_t)(sc >> 2) << 10;
    int x, y;
    for (y = 0; y < H; y++)
        for (x = 0; x < W; x++) {
            uint16_t e = vram[(map + (y >> 3) * 32 + (x >> 3)) & 0x7FFF];
            uint32_t t = e & 0x3FF, r = y & 7, bit = 7 - (x & 7);
            uint16_t w0 = vram[(b1 + t * 16 + r) & 0x7FFF], w1 = vram[(b1 + t * 16 + 8 + r) & 0x7FFF];
            uint16_t g = vram[(b3 + t * 8 + r) & 0x7FFF];
            int m = (w0 >> bit & 1) | (w0 >> (8 + bit) & 1) << 1 | (w1 >> bit & 1) << 2 | (w1 >> (8 + bit) & 1) << 3;
            int l = (g >> bit & 1) | (g >> (8 + bit) & 1) << 1;
            int pal = (e >> 10) & 7;
            /* the colours the PPU looks up: BG1 pal*16+m, BG3 pal*4+l (0 = transparent) */
            out[(y * W + x) * 2] = (uint8_t)(m ? pal * 16 + m : 0);
            out[(y * W + x) * 2 + 1] = (uint8_t)(l ? pal * 4 + l : 0);
        }
}

/* the same frame straight from the model's record: screen tile p's bytes */
static void direct(const uint8_t *rec, int parity, uint8_t *out) {
    int p, x, y;
    for (p = 0; p < NTILE; p++) {
        int part0 = parity ? p >= NSHARE : p < 512;
        int i = parity ? (part0 ? p - NSHARE : p) : (part0 ? p : p - 512);
        const uint8_t *c1 = part0 ? rec + i * 32 : rec + 24576 + i * 32;
        const uint8_t *c3 = part0 ? rec + 16384 + i * 16 : rec + 31232 + i * 16;
        for (y = 0; y < 8; y++)
            for (x = 0; x < 8; x++) {
                int bit = 7 - x, px = (p % TCOL) * 8 + x, py = (p / TCOL) * 8 + y;
                int m = (c1[2 * y] >> bit & 1) | (c1[2 * y + 1] >> bit & 1) << 1
                      | (c1[16 + 2 * y] >> bit & 1) << 2 | (c1[16 + 2 * y + 1] >> bit & 1) << 3;
                int l = (c3[2 * y] >> bit & 1) | (c3[2 * y + 1] >> bit & 1) << 1;
                out[(py * W + px) * 2] = (uint8_t)(m ? 2 * 16 + m : 0);
                out[(py * W + px) * 2 + 1] = (uint8_t)(l ? 2 * 4 + l : 0);
            }
    }
}

/* the words a frame reads with these bases: its 720 tiles in both layers, and the map */
static void mark(int nba12, int nba34, int sc) {
    uint32_t b1 = (uint32_t)(nba12 & 15) << 12, b3 = (uint32_t)(nba34 & 15) << 12, map = (uint32_t)(sc >> 2) << 10, t, k;
    memset(onscreen, 0, sizeof onscreen);
    for (t = 0; t < NTILE; t++) {
        for (k = 0; k < 16; k++) onscreen[(b1 + t * 16 + k) & 0x7FFF] = 1;
        for (k = 0; k < 8; k++) onscreen[(b3 + t * 8 + k) & 0x7FFF] = 1;
    }
    for (k = 0; k < 24 * 32; k++) onscreen[(map + k) & 0x7FFF] = 1;
}

int main(int argc, char **argv) {
    const char *wavp = NULL;
    int brk = 0, a = 1, live = 0;
    while (a < argc && argv[a][0] == '-') {
        if (!strcmp(argv[a], "-live")) { live = 1; a++; continue; }
        if (a + 1 >= argc) break;
        if (!strcmp(argv[a], "-wav")) wavp = argv[a + 1];
        else if (!strcmp(argv[a], "-break")) brk = atoi(argv[a + 1]);
        else die("unknown option");
        a += 2;
    }
    if (argc - a != 3) {
        fprintf(stderr, "usage: r3d_hxv [-wav in.wav] [-break K] <flydir> <frames> <out.hxv>   (K 1-3, 4 with the moon)\n");
        return 2;
    }
    const char *dir = argv[a];
    const uint32_t nframes = (uint32_t)atoi(argv[a + 1]);
    const char *outp = argv[a + 2];
    if (nframes < 2 || nframes > 65000) die("frames: 2 to 65,000");
    if (brk == 1) run[0].vm[1] = 0x6000;
    if (brk == 3) run[6].vm[0] = run[6].vm[1] = 1;
    char path[1024];
    long n;
    uint8_t art[1024];
    int moon = 0, skyt = 0;
    {
        long an;
        uint8_t *ab;
        snprintf(path, sizeof path, "%s/moonart.bin", dir);
        ab = readall(path, &an);
        if (ab) { if (an != 1024) die("moonart.bin isn't 1,024 B"); memcpy(art, ab, 1024); free(ab); moon = 1; }
    }
    {   /* the sky on BG2: f000.b2r (r3d_ref -skytiles) */
        long tn;
        uint8_t *tb;
        snprintf(path, sizeof path, "%s/f000.b2r", dir);
        tb = readall(path, &tn);
        if (tb) { free(tb); skyt = 1; }
    }
    if (skyt && moon) die("-skytiles and the moon both want BG2");
    if (skyt) moon = 1;                    /* (the moon's path: its 6 bytes, windows and BG2 base) */
    snprintf(path, sizeof path, "%s/cgram.bin", dir);
    uint8_t *cg = readall(path, &n);
    if (!cg || n != 256) die("no cgram.bin (256 B) in the flight's directory");
    /* the colour families (r3d_ref -fam): CGRAM byte 254 bit 7, the brightness in its low nibble and
     * COLDATA in word 126 (palette 7, unused); the player needs them as bytes it reads (fmv2.asm) */
    const int fam = (cg[254] & 0x80) != 0;
    /* (-live with the colour families: emu/r3d.c packs their 4 bytes after V2's runs, as here) */
    const uint32_t boxn = (moon ? MOONB : 0) + (fam ? FAMB : 0);
    int grad = 0;
    {   /* the sky's gradient: f000.bd (r3d_ref -skybg2) */
        long gn;
        uint8_t *gb;
        snprintf(path, sizeof path, "%s/f000.bd", dir);
        gb = readall(path, &gn);
        if (gb) { free(gb); grad = 1; }
    }
    if (grad && (!fam || live)) die("a gradient (.bd) needs the colour families, and no -live");
    if (grad) { memcpy(run, run_g, sizeof run); NRUN = NRUN_MAX; if (brk == 1) run[0].vm[1] = 0x6000; if (brk == 3) run[9].vm[0] = run[9].vm[1] = 1; }

    /* the soundtrack: silence, or the WAVE's PCM looped to length. -live: two
     * seconds at least, so the stream lane opens past the player's head */
    const uint32_t alen = (live && nframes * SPF < 2 * RATE) ? 2 * RATE * 4 : nframes * SPF * 4;
    uint8_t *aud = calloc(alen, 1);
    if (!aud) die("out of memory");
    if (wavp) {
        uint8_t *wv = readall(wavp, &n);
        long o = 12, pcm = -1, plen = 0;
        int fmt_ok = 0;
        uint32_t ls = 0, le = 0, nfr;          /* the smpl chunk's loop, frames (tools/music-wav.ps1 writes it) */
        int has_loop = 0;
        if (!wv || n < 44 || memcmp(wv, "RIFF", 4) || memcmp(wv + 8, "WAVE", 4)) die("-wav: not a WAVE");
        while (o + 8 <= n) {
            uint32_t cl = rd32(wv + o + 4);
            if (!memcmp(wv + o, "fmt ", 4))
                fmt_ok = rd16(wv + o + 8) == 1 && rd16(wv + o + 10) == 2 && rd32(wv + o + 12) == RATE && rd16(wv + o + 22) == 16;
            if (!memcmp(wv + o, "data", 4)) { pcm = o + 8; plen = (long)cl; if (pcm + plen > n) plen = n - pcm; }
            if (!memcmp(wv + o, "smpl", 4) && cl >= 60 && o + 8 + 60 <= n && rd32(wv + o + 8 + 28)) {
                ls = rd32(wv + o + 8 + 44); le = rd32(wv + o + 8 + 48); has_loop = 1;
            }
            o += 8 + cl + (cl & 1);
        }
        if (!fmt_ok || pcm < 0 || plen < 4) die("-wav: needs 44.1 kHz stereo 16-bit PCM");
        plen &= ~3L;
        nfr = (uint32_t)(plen / 4);
        if (has_loop && (le >= nfr || ls >= le)) die("-wav: its smpl loop doesn't fit the audio");
        /* the intro once, then the loop over and over (a smpl loop); without one, the whole track again */
        for (uint32_t f = 0; f < alen / 4; f++) {
            uint32_t s = !has_loop ? f % nfr : f <= le ? f : ls + (f - ls) % (le - ls + 1);
            memcpy(aud + 4 * f, wv + pcm + 4 * (long)s, 4);
        }
        if (has_loop) printf("r3d_hxv: the soundtrack: %s, the intro to frame %u, then frames %u-%u looped\n", wavp, ls, ls, le);
        free(wv);
    }

    /* layout, as hx422_fmv2l_pack.c: RIFF 12, "fmt " 24, "hxfv" 8, header 256, static block */
    const uint32_t hdr_off = 44, st_off = hdr_off + 256, stlen = moon ? 1824 + 32 + 384 : 1824;
    const uint32_t rec_off = (st_off + stlen + SECTOR - 1) / SECTOR * SECTOR;   /* 2,560 */
    const uint32_t hxfv_len = rec_off + nframes * REC - hdr_off;
    const uint32_t data_off = hdr_off + hxfv_len;
    const uint32_t riff_len = data_off + 8 + alen - 8;

    uint8_t hd[256], st[1824 + 32 + 384];
    memset(hd, 0, sizeof hd); memset(st, 0, sizeof st);
    memcpy(hd, "HXFV", 4);
    put16(hd + 4, 4); put16(hd + 6, 256);
    put16(hd + 8, W); put16(hd + 10, H); put16(hd + 12, 20); put16(hd + 14, 2);
    put32(hd + 16, nframes); put32(hd + 20, REC); put32(hd + 24, rec_off); put32(hd + 28, st_off);
    put32(hd + 32, RATE); put32(hd + 36, SPF); put32(hd + 40, data_off + 8); put32(hd + 44, alen);
    {   /* +48: per phase S0 V1 S1 V2 S2 V0, offset and bytes in the record */
        uint32_t at = 0, ph, k;
        for (ph = 0; ph < 6; ph++) {
            uint32_t o, len = 0;
            if (ph == 4) at += boxn;               /* the moon's bytes, between V2 and V0 */
            o = at;
            for (k = 0; k < NRUN; k++) if (run[k].phase == ph) len += run[k].len;
            put16(hd + 48 + ph * 4, o); put16(hd + 50 + ph * 4, len);
            at += len;
        }
        put16(hd + 72, NRUN);
        at = 0;
        for (k = 0; k < NRUN; k++) {
            uint8_t *e = hd + 74 + k * 12;
            if (run[k].phase > 3 && (k == 0 || run[k - 1].phase <= 3)) at += boxn;
            put16(e, at); put16(e + 2, run[k].len);
            e[4] = (uint8_t)run[k].phase; e[5] = (uint8_t)run[k].target;
            put16(e + 6, run[k].vm[0]); put16(e + 8, run[k].vm[1]);
            at += run[k].len;
        }
    }
    hd[218] = (uint8_t)boxn;               /* no subtitle box; the moon's bytes */
    hd[219] = (uint8_t)moon;
    hd[221] = (uint8_t)fam;                /* the colour families: subtract, COLDATA and the brightness a record */
    hd[222] = (uint8_t)grad;
    hd[223] = (uint8_t)skyt;               /* the sky's bands on BG2: the player makes the tiles and map */               /* the sky's gradient: channel 5, CGRAM 0 a line */
    if (live) {                            /* the 3D core makes the records (emu/r3d.c): its frames, as many as it plays */
        if (moon) die("-live: no moon (a clip under a game can't have BG2's)");
        hd[220] = 'L';
    }
    hd[224] = 1; hd[225] = 1;              /* one (empty) subtitle track, one soundtrack */
    put16(hd + 226, REC / SECTOR);
    put32(hd + 228, REC);
    hd[240] = (uint8_t)(NBA12[0] | (moon ? 0x40 : 0)); hd[241] = (uint8_t)(NBA12[1] | (moon ? 0x40 : 0));   /* BG2's base $8000 */
    hd[242] = NBA34[0]; hd[243] = (uint8_t)(brk == 2 ? 0x05 : NBA34[1]);
    hd[244] = (uint8_t)(MAPW >> 8);        /* BG1SC = BG2SC = $7C */
    hd[245] = (uint8_t)(MAPW >> 8);        /* BG3SC: the same map */
    hd[246] = 16; hd[247] = 24;
    put16(hd + 248, 0x3F8);                /* HOFS -8: the 240 centred */
    put16(hd + 250, 0x3EF);                /* VOFS: row 0 on line 17 */
    /* the static block: the map (screen tile p = tile p, palette 2), BG2's rows (zero), the track table */
    for (int p = 0; p < NTILE; p++) put16(st + 2 * ((p / TCOL) * 32 + p % TCOL), (uint32_t)p | 2u << 10);
    put32(st + 1792, data_off + 8);
    if (moon && !skyt) {                   /* +1824: the moon's 16 entries (rows 0-3, cols 0-3), then its 12 tiles */
        int r, c, k = 0, row, col;
        for (r = 0; r < 4; r++)
            for (c = 0; c < 4; c++) {
                int corner = (r == 0 || r == 3) && (c == 0 || c == 3);
                uint32_t e = corner ? MOONBLK : (uint32_t)(872 + k) | (uint32_t)(c < 2 ? 4 : 5) << 10;
                if (!corner) {
                    uint8_t *tl = st + 1824 + 32 + 32 * k;
                    for (row = 0; row < 8; row++) {
                        uint8_t pl[4] = { 0, 0, 0, 0 };
                        for (col = 0; col < 8; col++) {
                            int v = art[(r * 8 + row) * 32 + c * 8 + col], i;
                            for (i = 0; i < 4; i++) if (v >> i & 1) pl[i] |= (uint8_t)(0x80 >> col);
                        }
                        tl[2 * row] = pl[0]; tl[2 * row + 1] = pl[1]; tl[16 + 2 * row] = pl[2]; tl[16 + 2 * row + 1] = pl[3];
                    }
                    k++;
                }
                put16(st + 1824 + 2 * (r * 4 + c), e);
            }
        for (r = 0; r < 4; r++)                /* the corners must be empty: they point at the blank */
            for (c = 0; c < 4; c++)
                if ((r == 0 || r == 3) && (c == 0 || c == 3))
                    for (row = 0; row < 8; row++) for (col = 0; col < 8; col++) if (art[(r * 8 + row) * 32 + c * 8 + col]) die("moonart.bin: a corner tile isn't empty");
    }

    /* the records, and the check: replay by the header, as the player does */
    uint8_t *recs = calloc((size_t)nframes, REC);
    static uint8_t want[W * H * 2], got[W * H * 2];
    if (!recs) die("out of memory");
    memset(vram, 0, sizeof vram); memset(cgram, 0, sizeof cgram);
    for (uint32_t k = 0; k < 768; k++) vram[MAPW + k] = (uint16_t)rd16(st + 2 * k);
    if (skyt) {                            /* as hx_fmv2.c: the bands' 15 solid tiles and the map by rows */
        for (uint32_t k = 0; k < 1024; k++) vram[MOONMAP + k] = MOONBLK;
        for (uint32_t c = 1; c <= 15; c++)
            for (uint32_t r = 0; r < 8; r++) {
                vram[MOONTIL + (c - 1) * 16 + r] = (uint16_t)((c & 1 ? 0x00FF : 0) | (c & 2 ? 0xFF00 : 0));
                vram[MOONTIL + (c - 1) * 16 + 8 + r] = (uint16_t)((c & 4 ? 0x00FF : 0) | (c & 8 ? 0xFF00 : 0));
            }
        for (uint32_t r = 0; r < 32; r++) {
            uint32_t bk = r < 8 ? 1 : r > 22 ? 15 : r - 7;
            for (uint32_t c = 0; c < 32; c++) vram[MOONMAP + r * 32 + c] = (uint16_t)((871 + bk) | 1u << 10);
        }
    } else if (moon) {                     /* as hx_fmv2.c: BG2's map filled blank, the entries, the tiles */
        for (uint32_t k = 0; k < 1024; k++) vram[MOONMAP + k] = MOONBLK;
        for (uint32_t r = 0; r < 4; r++) for (uint32_t c = 0; c < 4; c++) vram[MOONMAP + r * 32 + c] = (uint16_t)rd16(st + 1824 + 2 * (r * 4 + c));
        for (uint32_t k = 0; k < 192; k++) vram[MOONTIL + k] = (uint16_t)rd16(st + 1824 + 32 + 2 * k);
    }
    long moonshown = 0;
    long bad = 0;
    int shown = -1;                        /* parity on screen, -1 none */
    for (uint32_t f = 0; f < nframes; f++) {
        uint8_t *rin, *rout = recs + (size_t)f * REC;
        int par = (int)(f & 1);
        snprintf(path, sizeof path, "%s/f%03u.rec", dir, f);
        rin = readall(path, &n);
        if (!rin || n != RECIN) { fprintf(stderr, "r3d_hxv: %s missing or not %d B\n", path, RECIN); return 1; }
        rin = realloc(rin, RECIN + 256 + GRADB);
        if (grad) {                        /* the gradient's rows: 0, 0, the colour (fNNN.bd: 192 words) */
            long gn;
            uint8_t *gb;
            snprintf(path, sizeof path, "%s/f%03u.bd", dir, f);
            gb = readall(path, &gn);
            if (!gb || gn != 2 * H) { fprintf(stderr, "r3d_hxv: %s missing or not %d B\n", path, 2 * H); return 1; }
            for (int y = 0; y < H; y++) {
                uint8_t *r = rin + RECIN + 256 + 4 * y;
                r[0] = 0; r[1] = 0; r[2] = gb[2 * y]; r[3] = gb[2 * y + 1];
            }
            free(gb);
        }
        {   /* the frame's own palette (fNNN.cg, a day/night flight), else the flight's */
            long cn;
            uint8_t *fcg;
            snprintf(path, sizeof path, "%s/f%03u.cg", dir, f);
            fcg = readall(path, &cn);
            if (fcg && cn != 256) die("a frame's .cg isn't 256 B");
            if (fcg) { memcpy(cg, fcg, 256); free(fcg); }
        }
        memcpy(rin + RECIN, cg, 256);
        uint8_t fb[FAMB] = { 0x20, 0x40, 0x80, 15 };
        if (fam) {                         /* this frame's COLDATA and brightness, from its CGRAM */
            uint32_t v = rd16(cg + 252);
            if (!(cg[254] & 0x80)) die("a frame's CGRAM isn't the colour families'");
            fb[0] = (uint8_t)(0x20 | (v & 31)); fb[1] = (uint8_t)(0x40 | ((v >> 5) & 31)); fb[2] = (uint8_t)(0x80 | ((v >> 10) & 31));
            fb[3] = (uint8_t)(cg[254] & 15);
        }
        uint8_t mb[MOONB] = { 0xFF, 0x00, 0, 0, 0, 0 };   /* WH2 > WH3: no moon */
        int mon = 0, mbx = 0, mby = 0;
        uint8_t b2r[2 * H + 2];
        if (skyt) {                        /* fNNN.b2r: the rows' colours, then VOFS */
            long tn;
            uint8_t *tb;
            snprintf(path, sizeof path, "%s/f%03u.b2r", dir, f);
            tb = readall(path, &tn);
            if (!tb || tn != 2 * H + 2) { fprintf(stderr, "r3d_hxv: %s missing or not %d B\n", path, 2 * H + 2); return 1; }
            memcpy(b2r, tb, sizeof b2r);
            free(tb);
            mb[0] = 8; mb[1] = 247;
            put16(mb + 2, 0);
            put16(mb + 4, rd16(b2r + 2 * H) + (brk == 4));
        } else if (moon) {                        /* fNNN.b2: shown, box x, box y (the model's picture) */
            long bn;
            uint8_t *bb;
            snprintf(path, sizeof path, "%s/f%03u.b2", dir, f);
            bb = readall(path, &bn);
            if (!bb || bn != 5) { fprintf(stderr, "r3d_hxv: %s missing or not 5 B\n", path); return 1; }
            mon = bb[0]; mbx = (int16_t)rd16(bb + 1); mby = (int16_t)rd16(bb + 3);
            free(bb);
            if (mon) {
                int x0 = mbx + 8, x1 = mbx + 39;   /* the screen's x: the picture at 8-247 */
                if (x0 < 0) x0 = 0;
                if (x1 > 255) x1 = 255;
                if (x0 <= x1) { mb[0] = (uint8_t)x0; mb[1] = (uint8_t)x1; }
                put16(mb + 2, (uint32_t)(-(mbx + 8)) & 0x3FF);   /* the box's left column on the screen -> map x 0 */
                put16(mb + 4, (uint32_t)(-(mby + 17) + (brk == 4)) & 0x3FF);   /* its top line (row 0 on line 17) -> map y 0 */
            }
        }
        {
            uint32_t at = 0;
            int ins = 0;
            for (int k = 0; k < NRUN; k++) {
                if ((moon || fam) && run[k].phase > 3 && !ins) {   /* between V2 and V0: the moon's, then the families' */
                    if (moon) { memcpy(rout + at, mb, MOONB); at += MOONB; }
                    if (fam) { memcpy(rout + at, fb, FAMB); at += FAMB; }
                    ins = 1;
                }
                memcpy(rout + at, rin + run[k].src, run[k].len); at += run[k].len;
            }
        }
        if (shown >= 0) mark(hd[240 + shown], hd[242 + shown], hd[244]);
        else memset(onscreen, 0, sizeof onscreen);
        /* the runs, from the file's bytes and the header's table */
        for (int k = 0; k < NRUN; k++) {
            const uint8_t *e = hd + 74 + k * 12, *src = rout + rd16(e);
            uint32_t len = rd16(e + 2), vm = rd16(e + 6 + par * 2), i;
            if (e[5] == 1) { for (i = 0; i < len / 2; i++) cgram[(vm + i) & 0xFF] = (uint16_t)rd16(src + 2 * i); continue; }
            if (e[5] == 2) {               /* the gradient's buffer: never the one on screen */
                if (vm + len > sizeof gbuf) die("internal: a gradient run past the buffers");
                if (shown >= 0 && vm == (uint32_t)shown * GRADB) { if (!bad) fprintf(stderr, "frame %u: the gradient run writes the buffer on screen\n", f); bad++; }
                memcpy(gbuf + vm, src, len);
                continue;
            }
            for (i = 0; i < len / 2; i++) {
                uint32_t w = (vm + i) & 0x7FFF;
                if (e[4] < 5 && onscreen[w]) { if (!bad) fprintf(stderr, "frame %u: run %d writes word $%04X, on screen\n", f, k, w); bad++; }
                if (moon && ((w >= MOONMAP && w < MOONMAP + 1024) || (w >= MOONTIL && w < MOONTIL + (skyt ? 240 : 192)) || (w >= 0x77F0 && w < 0x7800))) {
                    if (!bad) fprintf(stderr, "frame %u: run %d writes word $%04X, the moon's\n", f, k, w);
                    bad++;
                }
                vram[w] = (uint16_t)rd16(src + 2 * i);
            }
        }
        shown = par;                       /* the flip: the parity's bases */
        ppu(hd[240 + par], hd[242 + par], hd[245], got);
        direct(rin, par, want);
        if (memcmp(got, want, sizeof got)) { if (!bad) fprintf(stderr, "frame %u: the picture differs from its record\n", f); bad++; }
        if (memcmp(cgram, cg, 256)) { if (!bad) fprintf(stderr, "frame %u: CGRAM differs\n", f); bad++; }
        if (grad && memcmp(gbuf + par * GRADB, rin + RECIN + 256, GRADB)) { if (!bad) fprintf(stderr, "frame %u: the gradient's buffer differs\n", f); bad++; }
        if (fam && memcmp(rout + rd16(hd + 48 + 5 * 4) - FAMB, fb, FAMB)) { if (!bad) fprintf(stderr, "frame %u: the families' bytes aren't just before V0\n", f); bad++; }
        if (skyt) {                        /* the sky's BG2 by row: through the map, tiles, VOFS and CGRAM, as the model's */
            const uint8_t *m6 = rout + rd16(hd + 48 + 5 * 4) - boxn;
            int hofs = (int)rd16(m6 + 2), vofs = (int)rd16(m6 + 4), y, xs[3] = { 0, 117, 239 };
            for (y = 0; y < H; y++)
                for (int xi = 0; xi < 3; xi++) {
                    int sx = xs[xi] + 8, L = y + 17, X = (sx + hofs) & 255, Y = (L + vofs) & 255;
                    uint16_t e = vram[MOONMAP + (Y >> 3) * 32 + (X >> 3)];
                    uint32_t t = e & 0x3FF, r = Y & 7, bit = 7 - (X & 7), base = 0x4000;
                    uint16_t w0 = vram[(base + t * 16 + r) & 0x7FFF], w1 = vram[(base + t * 16 + 8 + r) & 0x7FFF];
                    int v = (w0 >> bit & 1) | (w0 >> (8 + bit) & 1) << 1 | (w1 >> bit & 1) << 2 | (w1 >> (8 + bit) & 1) << 3;
                    uint16_t col = v ? cgram[((e >> 10) & 7) * 16 + v] : 0xFFFF;
                    if (col != rd16(b2r + 2 * y)) { if (!bad) fprintf(stderr, "frame %u: BG2's sky at row %d is $%04X, the model's $%04X\n", f, y, col, rd16(b2r + 2 * y)); bad++; }
                }
            if (m6[0] != 8 || m6[1] != 247) { if (!bad) fprintf(stderr, "frame %u: the sky's window\n", f); bad++; }
        } else if (moon) {                 /* BG2 as the PPU shows it from the record's 6 bytes: every line, window 2's columns */
            const uint8_t *m6 = rout + rd16(hd + 48 + 5 * 4) - boxn;    /* just before V0 (the families' after) */
            int wh2 = m6[0], wh3 = m6[1], hofs = (int)rd16(m6 + 2), vofs = (int)rd16(m6 + 4), x, y;
            for (y = 0; y < H; y++)
                for (x = 0; x < W; x++) {
                    int sx = x + 8, L = y + 17, X = (sx + hofs) & 255, Y = (L + vofs) & 255, got2 = 0, want2 = 0;
                    if (sx >= wh2 && sx <= wh3) {
                        uint16_t e = vram[MOONMAP + (Y >> 3) * 32 + (X >> 3)];
                        uint32_t t = e & 0x3FF, r = Y & 7, c = X & 7, base = 0x4000;
                        if (e & 0x8000) r = 7 - r;
                        if (e & 0x4000) c = 7 - c;
                        uint16_t w0 = vram[(base + t * 16 + r) & 0x7FFF], w1 = vram[(base + t * 16 + 8 + r) & 0x7FFF];
                        uint32_t bit = 7 - c;
                        int v = (w0 >> bit & 1) | (w0 >> (8 + bit) & 1) << 1 | (w1 >> bit & 1) << 2 | (w1 >> (8 + bit) & 1) << 3;
                        got2 = v ? (int)((e >> 10) & 7) * 16 + v : 0;
                    }
                    if (mon && x >= mbx && x < mbx + 32 && y >= mby && y < mby + 32) {
                        int v = art[(y - mby) * 32 + (x - mbx)];
                        want2 = v ? (x - mbx < 16 ? 4 : 5) * 16 + v : 0;
                    }
                    if (got2 != want2) { if (!bad) fprintf(stderr, "frame %u: BG2 at (%d, %d) is %d, the moon's %d\n", f, x, y, got2, want2); bad++; }
                    moonshown += got2 != 0;
                }
        }
        free(rin);
    }
    if (bad) { fprintf(stderr, "r3d_hxv: FAIL, %ld faults; nothing written\n", bad); return 1; }
    if (brk) { fprintf(stderr, "r3d_hxv: -break %d went unnoticed\n", brk); return 1; }

    if (live) put32(hd + 16, 65000);       /* the player's length; the file keeps the checked records it was made from */
    FILE *o = fopen(outp, "wb");
    if (!o) die("can't write the output");
    uint8_t b[64];
    memcpy(b, "RIFF", 4); put32(b + 4, riff_len); memcpy(b + 8, "WAVE", 4); fwrite(b, 1, 12, o);
    memcpy(b, "fmt ", 4); put32(b + 4, 16); put16(b + 8, 1); put16(b + 10, 2); put32(b + 12, RATE);
    put32(b + 16, RATE * 4); put16(b + 20, 4); put16(b + 22, 16); fwrite(b, 1, 24, o);
    memcpy(b, "hxfv", 4); put32(b + 4, hxfv_len); fwrite(b, 1, 8, o);
    fwrite(hd, 1, 256, o);
    fwrite(st, 1, stlen, o);
    {
        uint8_t z[SECTOR] = { 0 };
        fwrite(z, 1, rec_off - st_off - stlen, o);
    }
    fwrite(recs, REC, nframes, o);
    memcpy(b, "data", 4); put32(b + 4, alen); fwrite(b, 1, 8, o);
    fwrite(aud, 1, alen, o);
    if (ftell(o) != (long)(riff_len + 8)) die("internal: the file's length");
    fclose(o);
    printf("r3d_hxv: %u frames (%.1f s) -> %s, %u B; every flip's picture checks, no write hits the frame on screen\n",
           nframes, nframes / 20.0, outp, riff_len + 8);
    if (grad) printf("r3d_hxv: the sky's gradient: channel 5, a 768 B table a record (V1), siphon passes %u B\n", SIP_G);
    if (skyt) printf("r3d_hxv: the sky on BG2 (15 bands), read back every row of every frame\n");
    if (moon && !skyt) printf("r3d_hxv: the moon on BG2, read back every frame: %ld pixels of it in all\n", moonshown);
    return 0;
}
