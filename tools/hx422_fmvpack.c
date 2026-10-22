/* ============================================================
 *  hx422_fmvpack.c — turn an FMV2 clip (240x200, 20 fps) into an HX-422
 *  FMV file: video records in the order the vblanks upload them, and the
 *  soundtrack as a separate stream.
 *
 *  Input: the HX-421 encoder's output, unchanged except for the height:
 *    ..\SNES_HX_421\tools\encode-fmv.ps1 movie.mp4 -Fps 20 -Height 200
 *  (per frame: audio chunk, then CGRAM 256 | tilemap 750x2 | CHR 750x32;
 *  screen tile t is tile t, with its palette in tilemap bits 10-12).
 *
 *  Output: ONE file that is also a valid RIFF WAVE:
 *
 *    RIFF/WAVE
 *    "fmt "   PCM, the clip's rate, 2 channels, 16 bits
 *    "hxfv"   the video (below)
 *    "data"   the soundtrack, as one contiguous stream
 *    "hxa1".. more soundtracks (--audio: languages, full mixes, the same
 *             format and length), up to "hxa7"; the header's table says
 *             where each starts
 *
 *  The firmware's stream open (WAVINFO/SOPEN) walks the chunks and skips
 *  "hxfv", so the soundtrack plays from this file through a lean-audio
 *  stream ring with no firmware change. The voice's sample index is the
 *  clock: frame n is due at index n * rate / fps (2205 per frame at 44.1
 *  kHz), and the player flips only once the audio has reached the frame.
 *  (The lane's index is 20 bits, ~24 s at 44.1 kHz: the player unwraps it.)
 *
 *  ---- The VRAM plan this file is baked for (words) ----
 *
 *  1 2/3 buffers: 5 slots of 250 tiles (8000 B), starting 32 B in so tile 0
 *  of the even range is a black tile:
 *
 *    slot k   word 16 + 4000k          (k = 0..4, ends at word 20016)
 *    even     BG12NBA BG1 base 0:        slots 0,1,2  -> tiles 1..750
 *    odd      BG12NBA BG1 base 4096:     slots 3,4,2  -> thirds 0,1,2
 *    black    even tile 0 (word 0), odd tile 1023 (word 20464): zeros
 *    maps     even $5800, odd $5C00 (32x32): BG1SC $58 / $5C
 *    scroll   HOFS -8 (240 wide, centred), VOFS -13 (row 0 = line 13)
 *
 *  Slot 2 is shared: it always holds the bottom third, and is written in the
 *  flip vblank, after the frame on screen has stopped needing it.
 *
 *  ---- Each frame's record: 26,112 B (51 sectors), three parts ----
 *
 *  One part per vblank, 8,704 B each: exactly one copy of the staging
 *  copier (core rev 0.31), which fills the DMA window $30:6000-7FFF +
 *  $31:6000-61FF. A DMA can't cross a bank, so the tiles take the first
 *  bank's run and everything else starts the second bank:
 *
 *    +0      third v tiles (8000), pad to 8192
 *    +8192   map high bytes: rows 0-8 (288) / 9-16 (256) / 17-24 (256)
 *            and, in part 2 only, CGRAM 0-255 (256); then the flip
 *            (BG1SC, BG12NBA). Zero-padded to 8704.
 *
 *  The high bytes (palette << 2 | tile bits 8-9) go to the HIDDEN map, the
 *  one frame n will show: one byte per entry, written to $2119 with VMAIN
 *  $80, 32 per row (columns 30-31 are the black tile). The map's low bytes
 *  never change: they are in the static block, uploaded once.
 *
 *  ---- "hxfv" chunk ----
 *
 *    +0    header, 128 B (struct below), little-endian
 *    +128  even map, 2048 B (32x32 entries, complete)
 *    +2176 odd map, 2048 B
 *    +4224 the soundtrack table, 64 B: 8 language tags of 4 B (NUL-padded),
 *          then 8 u32 file offsets (header +116 says how many are used)
 *    pad to a sector boundary in the FILE, then the records
 *
 *  All offsets in the header are absolute file offsets. Records are sector
 *  aligned, so record n is at record_off + n * record_bytes.
 *
 *  The packer replays its own output through a model of VRAM/CGRAM and checks
 *  every frame against the encoder's tiles and palettes, both when it flips
 *  and just before the next flip (so the shared slot is proven not to be
 *  overwritten early). Nothing is written unless every frame checks.
 *
 *  Build: gcc -std=c11 -Wall -O2 tools/hx422_fmvpack.c -o build/hx422_fmvpack.exe
 *  Usage: hx422_fmvpack <in.fmv> <out.hxv> [--audio lang.pcm]... [--audiolang eng,jpn,...]
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

/* ---- picture ---- */
#define W        240
#define H        200
#define FPS      20
#define TW       (W / 8)                 /* 30 */
#define TH       (H / 8)                 /* 25 */
#define NTILES   (TW * TH)               /* 750 */
#define THIRD    (NTILES / 3)            /* 250 */
#define BLOCK    (256 + NTILES * 2 + NTILES * 32)   /* 25,756 */

/* ---- VRAM plan (words) ---- */
#define SLOT_W0     16u
#define SLOT_WORDS  4000u
#define ODD_BASE    4096u                /* BG12NBA BG1 nibble 1 */
#define BLACK_EVEN  0u
#define BLACK_ODD   1023u
#define MAP_EVEN    0x5800u
#define MAP_ODD     0x5C00u
#define HOFS        0x3F8u               /* -8  */
#define VOFS        0x3F3u               /* -13 */

/* ---- record ---- */
#define SECTOR      512u
#define ROWS_V0     9
#define ROWS_V1     8
#define ROWS_V2     8
#define PART_BYTES  8704u                    /* the staging copier's block */
#define EXTRA_AT    8192u                    /* window $31:6000 */
#define REC_BYTES   (3u * PART_BYTES)        /* 26,112 */

_Static_assert(ROWS_V0 + ROWS_V1 + ROWS_V2 == TH, "the vblanks cover the rows");
_Static_assert(NTILES % 3 == 0, "three equal thirds");
_Static_assert(THIRD * 32 <= EXTRA_AT, "a third's tiles fit the first bank");
_Static_assert(ROWS_V0 * 32 <= PART_BYTES - EXTRA_AT && ROWS_V2 * 32 + 256 <= PART_BYTES - EXTRA_AT,
               "each part's extras fit the second bank's 512 B");
_Static_assert(REC_BYTES % SECTOR == 0 && REC_BYTES / SECTOR == 51, "51 sectors");

/* FMV2 header (hx421_fmv_encode.c) */
#define FMV2_HDR 32

/* slot holding third j for parity p */
static unsigned slot_of(int p, int j) { return p == 0 ? (unsigned)j : (j == 2 ? 2u : 3u + (unsigned)j); }
static unsigned base_of(int p)        { return p == 0 ? 0u : ODD_BASE; }
static unsigned black_of(int p)       { return p == 0 ? BLACK_EVEN : BLACK_ODD; }
static unsigned map_of(int p)         { return p == 0 ? MAP_EVEN : MAP_ODD; }

/* tile number of screen tile t in parity p's map */
static unsigned tile_num(int p, int t) {
    unsigned w = SLOT_W0 + SLOT_WORDS * slot_of(p, t / THIRD) + 16u * (unsigned)(t % THIRD);
    return (w - base_of(p)) / 16u;
}

/* ---- little helpers ---- */
static uint16_t rd16(const uint8_t *b) { return (uint16_t)(b[0] | (b[1] << 8)); }
static uint32_t rd32(const uint8_t *b) { return (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24); }
static void put16(uint8_t *b, uint32_t v) { b[0] = (uint8_t)v; b[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *b, uint32_t v) { put16(b, v & 0xFFFF); put16(b + 2, v >> 16); }
static void die(const char *m) { fprintf(stderr, "hx422_fmvpack: %s\n", m); exit(1); }

/* ---- the clip ---- */
static uint32_t nframes, rate, abytes;
static uint8_t *frames;                 /* nframes x BLOCK */
static uint8_t *audio;                  /* nframes x abytes */

static const uint8_t *cgram_of(uint32_t n) { return frames + (size_t)n * BLOCK; }
static const uint8_t *map_of_frame(uint32_t n) { return frames + (size_t)n * BLOCK + 256; }
static const uint8_t *chr_of(uint32_t n) { return frames + (size_t)n * BLOCK + 256 + NTILES * 2; }
static unsigned pal_of(uint32_t n, int t) { return (rd16(map_of_frame(n) + t * 2) >> 10) & 7; }

static void load(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); exit(1); }
    uint8_t h[FMV2_HDR];
    if (fread(h, 1, FMV2_HDR, f) != FMV2_HDR || memcmp(h, "FMV2", 4)) die("not an FMV2 file");
    unsigned w = rd16(h + 4), hh = rd16(h + 6), ch = rd16(h + 10), bits = rd16(h + 20);
    nframes = rd32(h + 12); rate = rd32(h + 16); abytes = rd32(h + 24);
    if (w != W || hh != H)
        die("the clip must be 240x200: encode with encode-fmv.ps1 -Fps 20 -Height 200");
    if (ch != 2 || bits != 16) die("audio must be 16-bit stereo");
    /* fps from the interleave (the header's fps field is not trusted) */
    if (!rate || abytes % 4 || rate % (abytes / 4) || rate / (abytes / 4) != FPS)
        die("the clip must be 20 fps (audio interleave != rate/20 frames)");
    if (!nframes) die("no frames");
    frames = malloc((size_t)nframes * BLOCK);
    audio  = malloc((size_t)nframes * abytes);
    if (!frames || !audio) die("out of memory");
    for (uint32_t n = 0; n < nframes; n++) {
        if (fread(audio + (size_t)n * abytes, 1, abytes, f) != abytes ||
            fread(frames + (size_t)n * BLOCK, 1, BLOCK, f) != BLOCK) die("short file");
        const uint8_t *m = map_of_frame(n);
        for (int t = 0; t < NTILES; t++)
            if ((rd16(m + t * 2) & 0x3FF) != (unsigned)t)
                die("tilemap is not screen-order (tile dedup?): the packer needs tile t at position t");
    }
    fclose(f);
}

/* ---- the static maps ---- */
static void build_map(int p, uint8_t *out /* 2048 */) {
    for (int r = 0; r < 32; r++)
        for (int c = 0; c < 32; c++) {
            unsigned e = black_of(p);
            if (r < TH && c < TW) e = tile_num(p, r * TW + c);  /* palette bits: per frame */
            put16(out + (r * 32 + c) * 2, e);
        }
}

/* high byte of map entry (r, c) for frame n in parity p */
static uint8_t hi_byte(uint32_t n, int p, int r, int c) {
    if (c >= TW) return (uint8_t)(black_of(p) >> 8);
    int t = r * TW + c;
    return (uint8_t)((tile_num(p, t) >> 8) | (pal_of(n, t) << 2));
}

/* ---- one record ---- */
static const int row0[3] = { 0, ROWS_V0, ROWS_V0 + ROWS_V1 };
static const int rows[3] = { ROWS_V0, ROWS_V1, ROWS_V2 };

static void build_record(uint32_t n, uint8_t *rec) {
    int p = (int)(n & 1);
    memset(rec, 0, REC_BYTES);
    for (int v = 0; v < 3; v++) {
        uint8_t *part = rec + (size_t)v * PART_BYTES;
        memcpy(part, chr_of(n) + (size_t)v * THIRD * 32, THIRD * 32);
        uint8_t *o = part + EXTRA_AT;
        for (int r = row0[v]; r < row0[v] + rows[v]; r++)
            for (int c = 0; c < 32; c++) *o++ = hi_byte(n, p, r, c);
        if (v == 2) { memcpy(o, cgram_of(n), 256); o += 256; }
        if (o - part > (long)PART_BYTES) die("internal: part overflow");
    }
}

/* ---- self-check: replay the records through a VRAM/CGRAM model ---- */
static uint16_t vram[32768];
static uint8_t cgram[256];
static uint8_t window[PART_BYTES];             /* the copier's DMA window */

/* One DMA channel's run from the window: it must stay inside one bank. */
static const uint8_t *dma_src(unsigned off, unsigned len) {
    unsigned bank_end = off < EXTRA_AT ? EXTRA_AT : PART_BYTES;
    if (off + len > bank_end) die("internal: a DMA run crosses the window's bank");
    return window + off;
}

static void apply_vblank(const uint8_t *rec, uint32_t n, int v) {
    int p = (int)(n & 1);
    memcpy(window, rec + (size_t)v * PART_BYTES, PART_BYTES);  /* the copier */
    const uint8_t *s = dma_src(0, THIRD * 32);
    unsigned w = SLOT_W0 + SLOT_WORDS * slot_of(p, v);          /* tiles: mode 1 to $2118 */
    for (int i = 0; i < THIRD * 16; i++, s += 2) vram[w + i] = rd16(s);
    s = dma_src(EXTRA_AT, (unsigned)rows[v] * 32);
    w = map_of(p) + (unsigned)row0[v] * 32;                      /* $2119 only, VMAIN $80 */
    for (int i = 0; i < rows[v] * 32; i++, s++) vram[w + i] = (uint16_t)((vram[w + i] & 0xFF) | (*s << 8));
    if (v == 2) memcpy(cgram, dma_src(EXTRA_AT + (unsigned)rows[v] * 32, 256), 256);
}

/* is frame n correct on screen, shown from parity p's map? */
static int check_screen(uint32_t n, const char *when) {
    int p = (int)(n & 1);
    if (memcmp(cgram, cgram_of(n), 256)) { fprintf(stderr, "frame %u %s: palette\n", n, when); return 0; }
    for (int r = 0; r < 32; r++)
        for (int c = 0; c < 32; c++) {
            uint16_t e = vram[map_of(p) + r * 32 + c];
            unsigned tn = e & 0x3FF, pal = (e >> 10) & 7;
            if (e & 0xE000) { fprintf(stderr, "frame %u %s: flip/priority bits at %d,%d\n", n, when, r, c); return 0; }
            const uint16_t *tile = vram + ((base_of(p) + tn * 16) & 0x7FFF);
            if (r < TH && c < TW) {
                int t = r * TW + c;
                if (pal != pal_of(n, t)) { fprintf(stderr, "frame %u %s: palette of tile %d\n", n, when, t); return 0; }
                for (int i = 0; i < 16; i++)
                    if (tile[i] != rd16(chr_of(n) + t * 32 + i * 2)) {
                        fprintf(stderr, "frame %u %s: pixels of tile %d (row %d col %d)\n", n, when, t, r, c);
                        return 0;
                    }
            } else {
                for (int i = 0; i < 16; i++)
                    if (tile[i]) { fprintf(stderr, "frame %u %s: band/edge tile not black at %d,%d\n", n, when, r, c); return 0; }
            }
        }
    return 1;
}

static int self_check(const uint8_t *maps /* even, odd */, const uint8_t *recs) {
    memset(vram, 0, sizeof vram);                    /* the player clears VRAM first */
    for (int p = 0; p < 2; p++)
        for (int i = 0; i < 1024; i++) vram[map_of(p) + i] = rd16(maps + p * 2048 + i * 2);
    /* slots must stay below the odd black tile, which must stay clear */
    if (SLOT_W0 + 5 * SLOT_WORDS > ODD_BASE + BLACK_ODD * 16) die("internal: slots overlap the odd black tile");
    for (int t = 0; t < NTILES; t++) if (tile_num(1, t) > 1022) die("internal: odd tiles past 1022");
    for (uint32_t n = 0; n < nframes; n++) {
        const uint8_t *rec = recs + (size_t)n * REC_BYTES;
        apply_vblank(rec, n, 0);
        apply_vblank(rec, n, 1);
        /* frame n-1 is still on screen through vblanks 0 and 1 of frame n */
        if (n > 0 && !check_screen(n - 1, "before its last vblank")) return 0;
        apply_vblank(rec, n, 2);                     /* ...then the flip */
        if (!check_screen(n, "at its flip")) return 0;
    }
    return 1;
}

/* ---- output ---- */
static void wr(FILE *f, const void *b, size_t n) { if (fwrite(b, 1, n, f) != n) die("write failed"); }

#define MAXTRACKS 8                     /* soundtracks (languages), at most */

/* "eng,jpn" -> up to 8 tags of at most 4 bytes, NUL-padded */
static unsigned tags(const char *s, char out[MAXTRACKS][4]) {
    unsigned n = 0;
    while (s && *s && n < MAXTRACKS) {
        unsigned k = 0;
        while (*s && *s != ',') { if (k < 4) out[n][k++] = *s; s++; }
        n++;
        if (*s == ',') s++;
    }
    return n;
}

int main(int argc, char **argv) {
    const char *audlang = NULL, *audp[MAXTRACKS] = { NULL };
    unsigned naud = 1;                     /* track 0 is the clip's own soundtrack */
    if (argc < 3) {
        fprintf(stderr, "usage: hx422_fmvpack <in.fmv> <out.hxv> [--audio lang.pcm]... [--audiolang eng,jpn,...]\n");
        return 2;
    }
    for (int i = 3; i < argc; i++) {
        if (!strcmp(argv[i], "--audiolang") && i + 1 < argc) audlang = argv[++i];
        else if (!strcmp(argv[i], "--audio") && i + 1 < argc) {
            if (naud == MAXTRACKS) die("at most 8 soundtracks");
            audp[naud++] = argv[++i];
        } else { fprintf(stderr, "unknown option %s\n", argv[i]); return 2; }
    }
    load(argv[1]);

    uint8_t maps[4096];
    build_map(0, maps);
    build_map(1, maps + 2048);
    uint8_t *recs = malloc((size_t)nframes * REC_BYTES);
    if (!recs) die("out of memory");
    for (uint32_t n = 0; n < nframes; n++) build_record(n, recs + (size_t)n * REC_BYTES);
    if (!self_check(maps, recs)) die("self-check FAILED: nothing written");

    /* the language soundtracks: raw s16le stereo, the same length as track 0 */
    const uint32_t alen = nframes * abytes;
    uint8_t *aud[MAXTRACKS] = { audio };
    char audtag[MAXTRACKS][4] = {{0}};
    if (tags(audlang, audtag) > naud) die("--audiolang names more tracks than there are");
    for (unsigned k = 1; k < naud; k++) {
        FILE *f = fopen(audp[k], "rb");
        if (!f) { perror(audp[k]); return 1; }
        aud[k] = calloc(alen, 1);
        if (!aud[k]) die("out of memory");
        size_t got = fread(aud[k], 1, alen, f);
        fclose(f);
        if (got < alen) fprintf(stderr, "  audio track %u is %.2f s short: padded with silence\n", k,
                                (double)(alen - got) / (rate * 4.0));
    }

    /* layout. After the two maps, the soundtrack table (64 B): 8 language
     * tags of 4 B, then 8 file offsets; inside the 4,352 B players load,
     * and the records still start at the same sector. */
    const uint32_t fmt_off = 12, hxfv_off = fmt_off + 8 + 16;     /* 36 */
    const uint32_t hdr_off = hxfv_off + 8;                       /* 44 */
    const uint32_t maps_off = hdr_off + 128;
    const uint32_t tbl_off = maps_off + 4096;
    const uint32_t rec_off = (tbl_off + 64 + SECTOR - 1) / SECTOR * SECTOR;
    uint32_t hxfv_len = rec_off + nframes * REC_BYTES - hdr_off;
    hxfv_len += hxfv_len & 1;                                    /* word-pad (it's even anyway) */
    const uint32_t data_off = hdr_off + hxfv_len;                /* "data" chunk header */
    uint32_t aoff[MAXTRACKS];              /* each soundtrack's first byte, in the file */
    for (unsigned k = 0; k < naud; k++) aoff[k] = data_off + 8 + k * (8 + alen + (alen & 1));
    uint8_t tbl[64]; memset(tbl, 0, sizeof tbl);
    for (unsigned k = 0; k < MAXTRACKS; k++) {
        memcpy(tbl + k * 4, audtag[k], 4);
        put32(tbl + 32 + k * 4, k < naud ? aoff[k] : 0);
    }
    const uint32_t riff_len = data_off + naud * (8 + alen + (alen & 1)) - 8;

    uint8_t hd[128]; memset(hd, 0, sizeof hd);
    memcpy(hd, "HXFV", 4);
    put16(hd + 4, 2);                      /* version: 2 = parts sized for the staging copier */
    put16(hd + 6, 128);                    /* header bytes */
    put16(hd + 8, W); put16(hd + 10, H); put16(hd + 12, FPS);
    put32(hd + 16, nframes);
    put32(hd + 20, REC_BYTES);
    put32(hd + 24, rec_off);               /* record 0, file offset */
    put32(hd + 28, maps_off);              /* even map, then odd map */
    put32(hd + 32, rate);
    put32(hd + 36, rate / FPS);            /* audio frames per video frame */
    put32(hd + 40, data_off + 8);          /* audio data, file offset */
    put32(hd + 44, alen);
    /* per vblank v: part offset in the record, tile bytes, map-row start,
     * map bytes. In the window, the tiles are at 0 and the map bytes at
     * EXTRA_AT (+76), the palette right after them. */
    for (int v = 0; v < 3; v++) {
        uint8_t *e = hd + 48 + v * 8;
        put16(e + 0, (uint32_t)v * PART_BYTES);
        put16(e + 2, THIRD * 32);
        put16(e + 4, (uint32_t)row0[v] * 32);
        put16(e + 6, (uint32_t)rows[v] * 32);
    }
    put16(hd + 72, 2 * PART_BYTES + EXTRA_AT + ROWS_V2 * 32);   /* palette, in the record */
    put16(hd + 74, PART_BYTES);            /* one copier block per part */
    put16(hd + 76, EXTRA_AT);              /* map bytes' offset in the part / window */
    /* per parity p (even, odd): VMADD of slots for thirds 0..2, map base, BG1SC, BG12NBA */
    for (int p = 0; p < 2; p++) {
        uint8_t *e = hd + 80 + p * 16;
        for (int j = 0; j < 3; j++) put16(e + j * 2, SLOT_W0 + SLOT_WORDS * slot_of(p, j));
        put16(e + 6, map_of(p));
        e[8] = (uint8_t)((map_of(p) >> 10) << 2);   /* BG1SC: 1K-word units in bits 2-7, 32x32 */
        e[9] = (uint8_t)(base_of(p) >> 12);         /* BG12NBA, BG1 nibble: 4K-word units */
    }
    put16(hd + 112, HOFS); put16(hd + 114, VOFS);
    /* +116: soundtracks (languages, full mixes; 0 in files from before them
     * means 1), their table at +118. Still version 2: a player that knows
     * nothing of them plays track 0, the "data" chunk, as always. */
    hd[116] = (uint8_t)naud;
    put32(hd + 118, tbl_off);

    FILE *o = fopen(argv[2], "wb");
    if (!o) { perror(argv[2]); return 1; }
    uint8_t b[64];
    memcpy(b, "RIFF", 4); put32(b + 4, riff_len); memcpy(b + 8, "WAVE", 4); wr(o, b, 12);
    memcpy(b, "fmt ", 4); put32(b + 4, 16);
    put16(b + 8, 1); put16(b + 10, 2); put32(b + 12, rate); put32(b + 16, rate * 4);
    put16(b + 20, 4); put16(b + 22, 16); wr(o, b, 24);
    memcpy(b, "hxfv", 4); put32(b + 4, hxfv_len); wr(o, b, 8);
    wr(o, hd, 128);
    wr(o, maps, 4096);
    wr(o, tbl, sizeof tbl);
    { static const uint8_t z[SECTOR] = {0}; long at = ftell(o); wr(o, z, rec_off - (uint32_t)at); }
    wr(o, recs, (size_t)nframes * REC_BYTES);
    { long at = ftell(o); if ((uint32_t)at != data_off) { static const uint8_t z[2] = {0}; wr(o, z, data_off - (uint32_t)at); } }
    for (unsigned k = 0; k < naud; k++) {  /* "data", then "hxa1".."hxa7" */
        char id[5] = "data";
        if (k) { id[0] = 'h'; id[1] = 'x'; id[2] = 'a'; id[3] = (char)('0' + k); }
        memcpy(b, id, 4); put32(b + 4, alen); wr(o, b, 8);
        wr(o, aud[k], alen);
        if (alen & 1) wr(o, "", 1);
    }
    fclose(o);

    printf("hx422_fmvpack: %u frames (%.2f s), self-check OK\n", nframes, (double)nframes / FPS);
    printf("  video  %u B/frame (51 sectors, 3 copier parts) at file %u; %u KB/s at %d fps\n",
           REC_BYTES, rec_off, REC_BYTES * FPS / 1024, FPS);
    printf("  audio  %u Hz stereo s16, %u frames per video frame, %u track%s, data at file %u\n",
           rate, rate / FPS, naud, naud == 1 ? "" : "s", data_off + 8);
    for (unsigned k = 0; k < naud; k++) printf("  audio track %u: %.4s at file %u\n", k, audtag[k][0] ? audtag[k] : "-", aoff[k]);
    printf("  vblank DMA bytes: %u / %u / %u (+ OAM in the player)\n", THIRD * 32 + ROWS_V0 * 32,
           THIRD * 32 + ROWS_V1 * 32, THIRD * 32 + ROWS_V2 * 32 + 256);
    return 0;
}
