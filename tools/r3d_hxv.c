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
 *  Check: the file is replayed through a VRAM and CGRAM model by its own
 *  header (offsets, phases, VMADDs, the flip bytes, the static map), and
 *  after every flip the picture the PPU would show (tilemap -> tile ->
 *  planes, both layers) must equal the frame's record decoded directly;
 *  no siphon or V1/V2 write may touch a word the frame on screen reads.
 *  Nothing is written unless every frame checks. -break K plants a fault
 *  (1: S0's odd VMADD on the shared slots, 2: the odd BG34NBA, 3: V0's
 *  CGRAM run one colour on); each must fail.
 *
 *  Build: gcc -std=c11 -Wall -O2 tools/r3d_hxv.c -o build/r3d_hxv.exe
 *  Usage: r3d_hxv [-wav in.wav] [-break K] <flydir> <frames> <out.hxv>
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
#define NRUN     7

static void die(const char *m) { fprintf(stderr, "r3d_hxv: %s\n", m); exit(1); }
static void put16(uint8_t *b, uint32_t v) { b[0] = (uint8_t)v; b[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *b, uint32_t v) { put16(b, v & 0xFFFF); put16(b + 2, v >> 16); }
static uint32_t rd16(const uint8_t *b) { return b[0] | (uint32_t)b[1] << 8; }
static uint32_t rd32(const uint8_t *b) { return rd16(b) | rd16(b + 2) << 16; }

/* the runs, in record order: where in the model's record, bytes, phase,
 * target (0 VRAM, 1 CGRAM), VMADD even, odd */
static struct { uint32_t src, len, phase, target, vm[2]; } run[NRUN] = {
    { 16384, 4096, 0, 0, { 0x5000, 0x6680 } },   /* S0: BG3 slots 0-255 / 720-975 */
    {     0, 8192, 1, 0, { 0x0000, 0x2D00 } },   /* V1: BG1 the same */
    { 20480, 4096, 2, 0, { 0x5800, 0x6E80 } },   /* S1: BG3 slots 256-511 / 976-1231 */
    {  8192, 8192, 3, 0, { 0x1000, 0x3D00 } },   /* V2: BG1 the same */
    { 24576, 6656, 5, 0, { 0x2000, 0x2000 } },   /* V0: BG1 shared slots 512-719 */
    { 31232, 3328, 5, 0, { 0x6000, 0x6000 } },   /* V0: BG3 shared */
    { RECIN,  256, 5, 1, { 0, 0 } },             /* V0: CGRAM, from the model's cgram.bin */
};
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
    int brk = 0, a = 1;
    while (a < argc && argv[a][0] == '-') {
        if (a + 1 >= argc) break;
        if (!strcmp(argv[a], "-wav")) wavp = argv[a + 1];
        else if (!strcmp(argv[a], "-break")) brk = atoi(argv[a + 1]);
        else die("unknown option");
        a += 2;
    }
    if (argc - a != 3) {
        fprintf(stderr, "usage: r3d_hxv [-wav in.wav] [-break K] <flydir> <frames> <out.hxv>\n");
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
    snprintf(path, sizeof path, "%s/cgram.bin", dir);
    uint8_t *cg = readall(path, &n);
    if (!cg || n != 256) die("no cgram.bin (256 B) in the flight's directory");

    /* the soundtrack: silence, or the WAVE's PCM looped to length */
    const uint32_t alen = nframes * SPF * 4;
    uint8_t *aud = calloc(alen, 1);
    if (!aud) die("out of memory");
    if (wavp) {
        uint8_t *wv = readall(wavp, &n);
        long o = 12, pcm = -1, plen = 0;
        int fmt_ok = 0;
        if (!wv || n < 44 || memcmp(wv, "RIFF", 4) || memcmp(wv + 8, "WAVE", 4)) die("-wav: not a WAVE");
        while (o + 8 <= n) {
            uint32_t cl = rd32(wv + o + 4);
            if (!memcmp(wv + o, "fmt ", 4))
                fmt_ok = rd16(wv + o + 8) == 1 && rd16(wv + o + 10) == 2 && rd32(wv + o + 12) == RATE && rd16(wv + o + 22) == 16;
            if (!memcmp(wv + o, "data", 4)) { pcm = o + 8; plen = (long)cl; if (pcm + plen > n) plen = n - pcm; break; }
            o += 8 + cl + (cl & 1);
        }
        if (!fmt_ok || pcm < 0 || plen < 4) die("-wav: needs 44.1 kHz stereo 16-bit PCM");
        plen &= ~3L;
        for (uint32_t i = 0; i < alen; i++) aud[i] = wv[pcm + (long)(i % (uint32_t)plen)];
        free(wv);
    }

    /* layout, as hx422_fmv2l_pack.c: RIFF 12, "fmt " 24, "hxfv" 8, header 256, static block */
    const uint32_t hdr_off = 44, st_off = hdr_off + 256, stlen = 1824;
    const uint32_t rec_off = (st_off + stlen + SECTOR - 1) / SECTOR * SECTOR;   /* 2,560 */
    const uint32_t hxfv_len = rec_off + nframes * REC - hdr_off;
    const uint32_t data_off = hdr_off + hxfv_len;
    const uint32_t riff_len = data_off + 8 + alen - 8;

    uint8_t hd[256], st[1824];
    memset(hd, 0, sizeof hd); memset(st, 0, sizeof st);
    memcpy(hd, "HXFV", 4);
    put16(hd + 4, 4); put16(hd + 6, 256);
    put16(hd + 8, W); put16(hd + 10, H); put16(hd + 12, 20); put16(hd + 14, 2);
    put32(hd + 16, nframes); put32(hd + 20, REC); put32(hd + 24, rec_off); put32(hd + 28, st_off);
    put32(hd + 32, RATE); put32(hd + 36, SPF); put32(hd + 40, data_off + 8); put32(hd + 44, alen);
    {   /* +48: per phase S0 V1 S1 V2 S2 V0, offset and bytes in the record */
        uint32_t at = 0, ph, k;
        for (ph = 0; ph < 6; ph++) {
            uint32_t o = at, len = 0;
            for (k = 0; k < NRUN; k++) if (run[k].phase == ph) len += run[k].len;
            put16(hd + 48 + ph * 4, o); put16(hd + 50 + ph * 4, len);
            at += len;
        }
        put16(hd + 72, NRUN);
        at = 0;
        for (k = 0; k < NRUN; k++) {
            uint8_t *e = hd + 74 + k * 12;
            put16(e, at); put16(e + 2, run[k].len);
            e[4] = (uint8_t)run[k].phase; e[5] = (uint8_t)run[k].target;
            put16(e + 6, run[k].vm[0]); put16(e + 8, run[k].vm[1]);
            at += run[k].len;
        }
    }
    hd[218] = 0;                           /* no subtitle box */
    hd[224] = 1; hd[225] = 1;              /* one (empty) subtitle track, one soundtrack */
    put16(hd + 226, REC / SECTOR);
    put32(hd + 228, REC);
    hd[240] = NBA12[0]; hd[241] = NBA12[1];
    hd[242] = NBA34[0]; hd[243] = (uint8_t)(brk == 2 ? 0x05 : NBA34[1]);
    hd[244] = (uint8_t)(MAPW >> 8);        /* BG1SC = BG2SC = $7C */
    hd[245] = (uint8_t)(MAPW >> 8);        /* BG3SC: the same map */
    hd[246] = 16; hd[247] = 24;
    put16(hd + 248, 0x3F8);                /* HOFS -8: the 240 centred */
    put16(hd + 250, 0x3EF);                /* VOFS: row 0 on line 17 */
    /* the static block: the map (screen tile p = tile p, palette 2), BG2's rows (zero), the track table */
    for (int p = 0; p < NTILE; p++) put16(st + 2 * ((p / TCOL) * 32 + p % TCOL), (uint32_t)p | 2u << 10);
    put32(st + 1792, data_off + 8);

    /* the records, and the check: replay by the header, as the player does */
    uint8_t *recs = calloc((size_t)nframes, REC);
    static uint8_t want[W * H * 2], got[W * H * 2];
    if (!recs) die("out of memory");
    memset(vram, 0, sizeof vram); memset(cgram, 0, sizeof cgram);
    for (uint32_t k = 0; k < 768; k++) vram[MAPW + k] = (uint16_t)rd16(st + 2 * k);
    long bad = 0;
    int shown = -1;                        /* parity on screen, -1 none */
    for (uint32_t f = 0; f < nframes; f++) {
        uint8_t *rin, *rout = recs + (size_t)f * REC;
        int par = (int)(f & 1);
        snprintf(path, sizeof path, "%s/f%03u.rec", dir, f);
        rin = readall(path, &n);
        if (!rin || n != RECIN) { fprintf(stderr, "r3d_hxv: %s missing or not %d B\n", path, RECIN); return 1; }
        rin = realloc(rin, RECIN + 256);
        {   /* the frame's own palette (fNNN.cg, a day/night flight), else the flight's */
            long cn;
            uint8_t *fcg;
            snprintf(path, sizeof path, "%s/f%03u.cg", dir, f);
            fcg = readall(path, &cn);
            if (fcg && cn != 256) die("a frame's .cg isn't 256 B");
            if (fcg) { memcpy(cg, fcg, 256); free(fcg); }
        }
        memcpy(rin + RECIN, cg, 256);
        {
            uint32_t at = 0;
            for (int k = 0; k < NRUN; k++) { memcpy(rout + at, rin + run[k].src, run[k].len); at += run[k].len; }
        }
        if (shown >= 0) mark(hd[240 + shown], hd[242 + shown], hd[244]);
        else memset(onscreen, 0, sizeof onscreen);
        /* the runs, from the file's bytes and the header's table */
        for (int k = 0; k < NRUN; k++) {
            const uint8_t *e = hd + 74 + k * 12, *src = rout + rd16(e);
            uint32_t len = rd16(e + 2), vm = rd16(e + 6 + par * 2), i;
            if (e[5] == 1) { for (i = 0; i < len / 2; i++) cgram[(vm + i) & 0xFF] = (uint16_t)rd16(src + 2 * i); continue; }
            for (i = 0; i < len / 2; i++) {
                uint32_t w = (vm + i) & 0x7FFF;
                if (e[4] < 5 && onscreen[w]) { if (!bad) fprintf(stderr, "frame %u: run %d writes word $%04X, on screen\n", f, k, w); bad++; }
                vram[w] = (uint16_t)rd16(src + 2 * i);
            }
        }
        shown = par;                       /* the flip: the parity's bases */
        ppu(hd[240 + par], hd[242 + par], hd[245], got);
        direct(rin, par, want);
        if (memcmp(got, want, sizeof got)) { if (!bad) fprintf(stderr, "frame %u: the picture differs from its record\n", f); bad++; }
        if (memcmp(cgram, cg, 256)) { if (!bad) fprintf(stderr, "frame %u: CGRAM differs\n", f); bad++; }
        free(rin);
    }
    if (bad) { fprintf(stderr, "r3d_hxv: FAIL, %ld faults; nothing written\n", bad); return 1; }
    if (brk) { fprintf(stderr, "r3d_hxv: -break %d went unnoticed\n", brk); return 1; }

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
    return 0;
}
