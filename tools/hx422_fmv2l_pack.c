/* ============================================================
 *  hx422_fmv2l_pack.c — turn a two-layer .fmv3 (hx422_fmv2l_encode.c,
 *  2 layers at 240x192) into an HX-422 FMV file laid out for the plan in
 *  docs/fmv-2layer.md: BG1 4bpp in 1 3/4 buffers, BG3 2bpp gray overlapped
 *  in 8 KB steps, BG2 subtitles, each frame over three refreshes with an
 *  H-blank siphon.
 *
 *  Output: ONE file that is also a valid RIFF WAVE, as hx422_fmvpack.c:
 *
 *    RIFF/WAVE
 *    "fmt "   PCM, the clip's rate, 2 channels, 16 bits
 *    "hxfv"   the video (below), header version 3
 *    "data"   the soundtrack, as one contiguous stream
 *
 *  ---- The VRAM plan (words; docs/fmv-2layer.md has the reasoning) ----
 *
 *    $0000-$0FFF  gray A only: even frames' gray tiles 0-511
 *    $1000-$167F  gray shared: A's tiles 512-719 = B's tiles 0-207
 *    $1680-$267F  gray B only: odd frames' gray tiles 208-719
 *    $2680-$753F  4bpp slots 0-6, 180 tiles ($B40 words) each
 *                 even: base $2000, quarter q in slot q
 *                 odd:  base $4000, quarter 3 in slot 3, quarter q in slot 4+q
 *    $7540-$77FF  subtitle tiles 340-383 (BG2 base $6000)
 *    $7800-$7AFF  map rows 0-23: BG1, rewritten at every flip
 *    $7B00-$7B5F  map rows 24-26: BG2's subtitle layout (static)
 *    $7B60-$7BFF  subtitle tiles 438-447
 *    $7C00-$7EFF  BG3 map rows 0-23: position p = tile p (static)
 *    $7F00-$7FFF  subtitle tiles 496-511 (505 is the blank tile, never written)
 *
 *  ---- Record n = frame n, 38,368 B in the order it's used, padded to 75
 *  sectors (38,400). It's consumed while frame n-1 is on screen, ending with
 *  the flip to frame n:
 *
 *    S0  siphon   gray, frame n's own half, first 4,096 B
 *    V1  vblank   4bpp quarters 0-2, first 8,640 B; subtitle bytes 0-1,007
 *    S1  siphon   gray own half, last 4,096 B
 *    V2  vblank   4bpp quarters 0-2, last 8,640 B; subtitle bytes 1,008-2,015;
 *                 then the box, 4 B the 65816 reads itself (when the .fmv3
 *                 has one: 38,372 B)
 *    S2  siphon   nothing
 *    V0  vblank   4bpp quarter 3 -> slot 3 (5,760), BG1 map (1,536),
 *                 CGRAM (256), gray shared block (3,328); then the flip
 *                 (BG12NBA, BG34NBA)
 *
 *  The siphon halves are 4,096 B (171 lines at 24 B) of the 4,608 B a
 *  refresh can carry, so the two lines whose HDMA writes TM for the
 *  subtitle band can't push gray bytes into the next vblank.
 *
 *  The subtitle lands one or two refreshes before the picture it belongs
 *  to. Frames are self-contained given their parity, so the player can skip
 *  them in pairs.
 *
 *  The box (hx422_fmv2l_encode.c): x0, x1, t, b for the track's text, all
 *  zero for none. It follows the subtitle's second half in the record, so it
 *  is part of that half for the ARM's track swap (header +238 counts it) and
 *  lands with the text. It isn't a DMA run: header +218 says how many bytes
 *  the player reads from the port after V2's runs (4, or 0 with no box).
 *
 *  ---- "hxfv" chunk ----
 *
 *    +0    header, 256 B (written in main, field by field), little-endian
 *    +256  static block: BG3 map rows 0-23 (1,536 B), BG2 layout rows
 *          24-26 (192 B)
 *    pad to a sector boundary in the FILE, then the records
 *
 *  The header carries every DMA run (record offset, length, target, VRAM
 *  word address for each parity), so the player repeats nothing about the
 *  plan. All file offsets are absolute.
 *
 *  The packer replays its output through a model of VRAM and CGRAM and
 *  checks it: the frame on screen after every phase, frame n's subtitle once
 *  its last half is in, and that no siphon or V1/V2 write touches a word the
 *  frame on screen reads. Nothing is written unless every frame checks.
 *
 *  Build: gcc -std=c11 -Wall -O2 tools/hx422_fmv2l_pack.c -o build/hx422_fmv2l_pack.exe
 *  Usage: hx422_fmv2l_pack <in.fmv3> <out.hxv>
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

/* ---- picture ---- */
#define W        240
#define H        192
#define FPS      20
#define TW       (W / 8)                 /* 30 */
#define TH       (H / 8)                 /* 24 */
#define NTILES   (TW * TH)               /* 720 */
#define QUARTER  (NTILES / 4)            /* 180 tiles = 6 rows */
#define SUBW     21                      /* subtitle bitmap, tiles */
#define SUBH     3
#define SUBT     (SUBW * SUBH)           /* 63 */
#define SUBX     36                      /* picture x of the bitmap (hx422_fmv2l_play.c) */
#define SUBY     160
#define BLOCK    (256 + NTILES * 2 + NTILES * 32 + NTILES * 16 + SUBT * 32)   /* 38,272 */

/* ---- VRAM plan (words) ---- */
#define GRAY_A       0x0000u             /* BG34NBA $00 */
#define GRAY_B       0x1000u             /* BG34NBA $01 */
#define GRAY_SHARED  208                 /* tiles shared: A 512-719 = B 0-207 */
#define SLOT0        0x2680u
#define SLOT_WORDS   0xB40u              /* 180 x 16 */
#define BG1_EVEN     0x2000u
#define BG1_ODD      0x4000u
#define BG2_BASE     0x6000u
#define MAP          0x7800u             /* BG1SC = BG2SC = $78 */
#define MAP_SUB      (MAP + 24 * 32)     /* $7B00: BG2 rows 24-26 */
#define GRAY_MAP     0x7C00u             /* BG3SC = $7C */
#define SUB_BLANK    505u                /* BG2 tile: all zero, never written */

/* where subtitle tiles live: runs of BG2 tile numbers, in bitmap order */
static const struct { unsigned first, count; } subruns[3] = { { 340, 44 }, { 438, 10 }, { 496, 9 } };

/* ---- record ---- */
#define SECTOR      512u
#define SIPHON      4096u                /* gray bytes per siphon pass */
#define HALF4       (3u * QUARTER * 32 / 2)      /* 8,640: V1 / V2 4bpp */
#define SUBHALF     (SUBT * 32 / 2)              /* 1,008 */
#define GRAY_OWN    ((NTILES - GRAY_SHARED) * 16)   /* 8,192 */
#define REC_DATA    (2 * SIPHON + 2 * HALF4 + 2 * SUBHALF + QUARTER * 32 + TH * 32 * 2 + 256 + GRAY_SHARED * 16)
#define BOXB        4u                   /* the box after the subtitle's second half */
#define REC_BYTES   ((REC_DATA + BOXB + SECTOR - 1) / SECTOR * SECTOR)

#define MAXTRACKS   8                    /* subtitle tracks, and audio tracks, at most */
#define SUBTAGS     1728u                /* static block: the language/track table's offset */
#define STATIC_LEN  (SUBTAGS + 96u)      /* 8 x 4 subtitle tags, 8 x 4 audio tags, 8 x u32 audio offsets */

_Static_assert(2 * SIPHON == GRAY_OWN, "the siphon passes carry the gray's own half");
_Static_assert(REC_DATA == 38368, "record payload as in docs/fmv-2layer.md");
_Static_assert(REC_BYTES == 75 * SECTOR, "75 sectors");
_Static_assert(SIPHON <= 192 * 24, "a siphon pass fits a refresh");
_Static_assert(SLOT0 + 7 * SLOT_WORDS == 0x7540u, "7 slots end where the subtitle tiles start");

/* ---- phases and runs ---- */
enum { S0, V1, S1, V2, S2, V0, NPHASE };
static const char *const phase_name[NPHASE] = { "S0", "V1", "S1", "V2", "S2", "V0" };
enum { T_VRAM, T_CGRAM };                /* DMA target: $2118/9 words, $2122 */
enum { K_GRAY, K_4BPP, K_SUB, K_MAP, K_CGRAM };

typedef struct {
    int phase, target, kind;
    unsigned off, len;                   /* in the record */
    unsigned vmadd[2];                   /* VRAM word address, even / odd frame */
} Run;
#define MAXRUNS 16
static Run runs[MAXRUNS];
static int nruns;
static unsigned phase_off[NPHASE], phase_len[NPHASE];

/* 4bpp slot holding quarter q for parity p */
static unsigned slot_of(int p, int q) { return p == 0 ? (unsigned)q : (q == 3 ? 3u : 4u + (unsigned)q); }
static unsigned slot_w(unsigned s)    { return SLOT0 + SLOT_WORDS * s; }
static unsigned bg1_base(int p)       { return p == 0 ? BG1_EVEN : BG1_ODD; }
static unsigned gray_base(int p)      { return p == 0 ? GRAY_A : GRAY_B; }
/* the gray tiles of a frame that go through the siphon / V0 */
static unsigned gray_own0(int p)      { return p == 0 ? 0 : GRAY_SHARED; }
static unsigned gray_sh0(int p)       { return p == 0 ? NTILES - GRAY_SHARED : 0; }
/* BG2 tile number of subtitle bitmap tile i */
static unsigned sub_tile(int i) {
    for (int r = 0; r < 3; r++) { if (i < (int)subruns[r].count) return subruns[r].first + (unsigned)i; i -= (int)subruns[r].count; }
    return SUB_BLANK;
}

static void die(const char *m) { fprintf(stderr, "hx422_fmv2l_pack: %s\n", m); exit(1); }

/* The subtitle bitmap's two halves in the record: V1's runs carry bytes
 * 0-1,007, V2's 1,008-2,015, each contiguous. Another track is the same
 * record with these two ranges replaced, which is all the ARM does. */
static unsigned sub_part_off[2], sub_part_len[2];
static unsigned g_boxb;                  /* the box's bytes: BOXB if the .fmv3 has one, else 0 */
static unsigned box_off;                 /* its place in the record */

static unsigned at;                      /* record layout cursor */
static void add(int phase, int target, int kind, unsigned len, unsigned ve, unsigned vo) {
    if (nruns == MAXRUNS) die("internal: too many runs");
    runs[nruns++] = (Run){ phase, target, kind, at, len, { ve, vo } };
    at += len;
}
static void layout(void) {
    unsigned q0e = slot_w(slot_of(0, 0)), q0o = slot_w(slot_of(1, 0));
    unsigned go0 = GRAY_A + gray_own0(0) * 8, go1 = GRAY_B + gray_own0(1) * 8;
    for (int ph = 0; ph < NPHASE; ph++) {
        phase_off[ph] = at;
        switch (ph) {
        case S0: add(S0, T_VRAM, K_GRAY, SIPHON, go0, go1); break;
        case S1: add(S1, T_VRAM, K_GRAY, SIPHON, go0 + SIPHON / 2, go1 + SIPHON / 2); break;
        case V1: case V2: {
            unsigned h = ph == V1 ? 0 : HALF4 / 2;                 /* words */
            add(ph, T_VRAM, K_4BPP, HALF4, q0e + h, q0o + h);       /* slots 0-2 / 4-6 are contiguous */
            /* the subtitle half: bytes [b, b + SUBHALF) of the bitmap, split by tile run */
            unsigned b = ph == V1 ? 0 : SUBHALF, end = b + SUBHALF, rb = 0;
            for (int r = 0; r < 3; r++) {
                unsigned rlen = subruns[r].count * 32, lo = b > rb ? b : rb, hi = end < rb + rlen ? end : rb + rlen;
                if (lo < hi) {
                    unsigned w = BG2_BASE + subruns[r].first * 16 + (lo - rb) / 2, part = ph == V1 ? 0 : 1;
                    if (!sub_part_len[part]) sub_part_off[part] = at;
                    if (sub_part_off[part] + sub_part_len[part] != at) die("internal: a subtitle half isn't contiguous");
                    add(ph, T_VRAM, K_SUB, hi - lo, w, w);
                    sub_part_len[part] += hi - lo;
                }
                rb += rlen;
            }
            if (ph == V2 && g_boxb) {        /* the box: read by the 65816, part of half B */
                box_off = at;
                at += g_boxb;
                sub_part_len[1] += g_boxb;
            }
            break;
        }
        case S2: break;
        case V0:
            add(V0, T_VRAM, K_4BPP, QUARTER * 32, slot_w(slot_of(0, 3)), slot_w(slot_of(1, 3)));
            add(V0, T_VRAM, K_MAP, TH * 32 * 2, MAP, MAP);
            add(V0, T_CGRAM, K_CGRAM, 256, 0, 0);
            add(V0, T_VRAM, K_GRAY, GRAY_SHARED * 16, GRAY_A + gray_sh0(0) * 8, GRAY_B + gray_sh0(1) * 8);
            break;
        }
        phase_len[ph] = at - phase_off[ph];
    }
    if (at != REC_DATA + g_boxb) die("internal: record layout size");
    /* the blank tile must stay zero whatever the text: no run may write it
     * (the pixel check alone passes while the text never reaches it) */
    unsigned bw = BG2_BASE + SUB_BLANK * 16;
    for (int k = 0; k < nruns; k++)
        for (int p = 0; p < 2; p++)
            if (runs[k].target == T_VRAM && runs[k].vmadd[p] < bw + 16 && runs[k].vmadd[p] + runs[k].len / 2 > bw)
                die("internal: a run writes the blank subtitle tile");
    if (GRAY_A + gray_sh0(0) * 8 != GRAY_B + gray_sh0(1) * 8) die("internal: gray shared block differs by parity");
}

/* ---- little helpers ---- */
static uint16_t rd16(const uint8_t *b) { return (uint16_t)(b[0] | (b[1] << 8)); }
static uint32_t rd32(const uint8_t *b) { return (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24); }
static void put16(uint8_t *b, uint32_t v) { b[0] = (uint8_t)v; b[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *b, uint32_t v) { put16(b, v & 0xFFFF); put16(b + 2, v >> 16); }

/* ---- the clip ---- */
static uint32_t nframes, rate, abytes;
static uint8_t *frames;                  /* nframes x g_block */
static uint8_t *audio;                   /* nframes x abytes */
static unsigned g_ntracks = 1;           /* subtitle tracks in the .fmv3 (1-8) */
static size_t g_block = BLOCK;           /* its video bytes per frame: BLOCK + 2,016 (+ the box) per track past 1 */
static unsigned g_slot = SUBT * 32;      /* one track's bytes in the .fmv3: the bitmap, + the box */
static unsigned g_track;                 /* the subtitle track records are built with (0 in the file) */

static const uint8_t *cgram_of(uint32_t n) { return frames + (size_t)n * g_block; }
static const uint8_t *map_of(uint32_t n)   { return cgram_of(n) + 256; }
static const uint8_t *chr4_of(uint32_t n)  { return map_of(n) + NTILES * 2; }
static const uint8_t *chr2_of(uint32_t n)  { return chr4_of(n) + NTILES * 32; }
static const uint8_t *subk_of(uint32_t n, unsigned k) { return chr2_of(n) + NTILES * 16 + (size_t)g_slot * k; }
static const uint8_t *sub_of(uint32_t n)   { return subk_of(n, g_track); }
static unsigned pal_of(uint32_t n, int t)  { return (rd16(map_of(n) + t * 2) >> 10) & 7; }

static void load(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); exit(1); }
    uint8_t h[32];
    if (fread(h, 1, 32, f) != 32 || memcmp(h, "FMV3", 4)) die("not an FMV3 file (hx422_fmv2l_encode)");
    unsigned w = rd16(h + 4), hh = rd16(h + 6), fps = rd16(h + 8), ch = rd16(h + 10), bits = rd16(h + 20), layers = rd16(h + 22);
    nframes = rd32(h + 12); rate = rd32(h + 16); abytes = rd32(h + 24);
    if (w != W || hh != H || (layers & 0xFF) != 2 || (layers & ~0x1FFu))
        die("the clip must be 2 layers at 240x192: encode-fmv2l.ps1 -Height 192");
    g_boxb = layers & 0x100 ? BOXB : 0;  /* each track's bitmap is followed by its box */
    g_slot = SUBT * 32 + g_boxb;
    /* one subtitle bitmap (+ box) per track; the header has no count */
    uint32_t vb = rd32(h + 28), base = BLOCK + g_boxb;
    if (vb < base || (vb - base) % g_slot || (vb - base) / g_slot >= MAXTRACKS)
        die("unexpected video bytes per frame (no subtitle slot?)");
    g_block = vb;
    g_ntracks = 1 + (vb - base) / g_slot;
    if (fps != FPS || ch != 2 || bits != 16 || !rate || abytes != rate / FPS * 4) die("audio must be 16-bit stereo at rate/20 per frame");
    if (!nframes) die("no frames");
    frames = malloc((size_t)nframes * g_block);
    audio  = malloc((size_t)nframes * abytes);
    if (!frames || !audio) die("out of memory");
    for (uint32_t n = 0; n < nframes; n++) {
        if (fread(audio + (size_t)n * abytes, 1, abytes, f) != abytes ||
            fread(frames + (size_t)n * g_block, 1, g_block, f) != g_block) die("short file");
        for (int t = 0; t < NTILES; t++) {
            unsigned e = rd16(map_of(n) + t * 2);
            if ((e & 0x3FF) != (unsigned)t || (e & 0xE000) || !((e >> 10) & 7))
                die("map entry isn't tile t, palette 1-7, no flip/priority: not from hx422_fmv2l_encode?");
        }
    }
    fclose(f);
}

/* ---- per-frame and static data ---- */
static unsigned bg1_tile(int p, int t) {             /* tile number of screen tile t */
    return (slot_w(slot_of(p, t / QUARTER)) - bg1_base(p)) / 16 + (unsigned)(t % QUARTER);
}
static uint16_t bg1_entry(uint32_t n, int r, int c) {
    int p = (int)(n & 1);
    int cc = c < TW ? c : TW - 1;                    /* columns 30-31: hidden by the colour window */
    int t = r * TW + cc;
    return (uint16_t)(bg1_tile(p, t) | pal_of(n, t) << 10);
}
static void build_static(uint8_t *st /* 1536 + 192 */) {
    for (int r = 0; r < TH; r++)                     /* BG3: position p -> tile p, palette 0 */
        for (int c = 0; c < 32; c++) put16(st + (r * 32 + c) * 2, (uint32_t)(r * TW + (c < TW ? c : TW - 1)));
    for (int r = 0; r < SUBH; r++)                   /* BG2 rows 24-26: priority 1, palette 0 */
        for (int c = 0; c < 32; c++)
            put16(st + 1536 + (r * 32 + c) * 2, 0x2000u | (c < SUBW ? sub_tile(r * SUBW + c) : SUB_BLANK));
}

/* the bytes run k carries for frame n */
static void run_bytes(const Run *u, uint32_t n, uint8_t *dst) {
    int p = (int)(n & 1);
    switch (u->kind) {
    case K_GRAY: {                                   /* tile number from the VRAM address */
        unsigned t0 = (u->vmadd[p] - gray_base(p)) / 8;
        memcpy(dst, chr2_of(n) + t0 * 16, u->len); break;
    }
    case K_4BPP: {                                   /* which quarters: V0 = quarter 3, else from the offset */
        unsigned src = u->phase == V0 ? 3 * QUARTER * 32 : (u->phase == V1 ? 0 : HALF4);
        memcpy(dst, chr4_of(n) + src, u->len); break;
    }
    case K_SUB: {
        unsigned b = 0;                              /* bitmap byte of this run's first word */
        for (int r = 0, rb = 0; r < 3; rb += (int)subruns[r].count * 32, r++) {
            unsigned w0 = BG2_BASE + subruns[r].first * 16, w1 = w0 + subruns[r].count * 16;
            if (u->vmadd[p] >= w0 && u->vmadd[p] < w1) b = (unsigned)rb + (u->vmadd[p] - w0) * 2;
        }
        memcpy(dst, sub_of(n) + b, u->len); break;
    }
    case K_MAP:
        for (int r = 0; r < TH; r++) for (int c = 0; c < 32; c++) put16(dst + (r * 32 + c) * 2, bg1_entry(n, r, c));
        break;
    case K_CGRAM:
        memcpy(dst, cgram_of(n), 256); break;
    }
}
static void build_record(uint32_t n, uint8_t *rec) {
    memset(rec, 0, REC_BYTES);
    for (int k = 0; k < nruns; k++) run_bytes(&runs[k], n, rec + runs[k].off);
    if (g_boxb) memcpy(rec + box_off, sub_of(n) + SUBT * 32, g_boxb);
}

/* the box as the player takes it: none (all zero), or lines 176 <= t,
 * t + 4 <= b <= 200 and 8 <= x0 <= x1 <= 247, with the text inside */
static int check_box(uint32_t n) {
    if (!g_boxb) return 1;
    const uint8_t *b = sub_of(n) + SUBT * 32, *sub = sub_of(n);
    if (!b[2]) return !(b[0] | b[1] | b[3]) || (fprintf(stderr, "record %u: a box with no lines\n", n), 0);
    if (b[2] < 176 || b[3] > 200 || b[3] < b[2] + 4 || b[0] < 8 || b[1] > 247 || b[1] < b[0]) {
        fprintf(stderr, "record %u: box %u-%u, lines %u-%u: out of range\n", n, b[0], b[1], b[2], b[3]);
        return 0;
    }
    for (int y = 0; y < SUBH * 8; y++)                 /* BG2 is on for the box's lines only */
        for (int x = 0; x < SUBW * 8; x++) {
            const uint8_t *t = sub + ((y / 8) * SUBW + x / 8) * 32;
            int bit = 7 - (x & 7), r = y & 7;
            int v = ((t[r*2] >> bit) & 1) | ((t[r*2 + 1] >> bit) & 1) | ((t[16 + r*2] >> bit) & 1) | ((t[17 + r*2] >> bit) & 1);
            if (v && (17 + SUBY + y <= b[2] || 17 + SUBY + y > b[3])) {
                fprintf(stderr, "record %u: text on line %d, outside its box's lines %u-%u\n", n, 17 + SUBY + y, b[2] + 1, b[3]);
                return 0;
            }
        }
    return 1;
}

/* ---- self-check: replay the records through a VRAM/CGRAM model ---- */
static uint16_t vram[32768];
static uint8_t  vis[32768];                          /* words the frame on screen reads */
static uint8_t  cgram[256];
static uint32_t shown = UINT32_MAX;                  /* frame on screen */

static int fail(uint32_t n, const char *ph, const char *what, int t) {
    fprintf(stderr, "record %u, after %s: %s (tile %d)\n", n, ph, what, t);
    return 0;
}

/* is frame m's picture on screen: BG1 through its map, BG3 through the
 * static map, and CGRAM? Marks every word it reads in vis[]. */
static int check_picture(uint32_t m, uint32_t n, const char *ph) {
    int p = (int)(m & 1);
    memset(vis, 0, sizeof vis);
    if (memcmp(cgram, cgram_of(m), 256)) return fail(n, ph, "CGRAM", -1);
    for (int r = 0; r < TH; r++)
        for (int c = 0; c < 32; c++) {                /* columns 30-31 show at the edges, under the window */
            unsigned mw = MAP + r * 32 + c, gw = GRAY_MAP + r * 32 + c;
            vis[mw] = vis[gw] = 1;
            uint16_t e = vram[mw], g = vram[gw];
            int t = r * TW + (c < TW ? c : TW - 1);
            if ((e & 0xE000) || ((e >> 10) & 7) != pal_of(m, t)) return fail(n, ph, "BG1 map entry", t);
            unsigned w4 = (bg1_base(p) + (e & 0x3FF) * 16) & 0x7FFF, w2 = (gray_base(p) + (g & 0x3FF) * 8) & 0x7FFF;
            if (g & 0xFC00) return fail(n, ph, "BG3 map entry", t);
            for (int i = 0; i < 16; i++) { vis[w4 + i] = 1; if (vram[w4 + i] != rd16(chr4_of(m) + t * 32 + i * 2)) return fail(n, ph, "BG1 pixels", t); }
            for (int i = 0; i < 8; i++)  { vis[w2 + i] = 1; if (vram[w2 + i] != rd16(chr2_of(m) + t * 16 + i * 2)) return fail(n, ph, "BG3 pixels", t); }
        }
    return 1;
}
/* is frame m's subtitle in BG2 rows 24-26? Also marks its words visible. */
static int check_sub(uint32_t m, uint32_t n, const char *ph) {
    for (int r = 0; r < SUBH; r++)
        for (int c = 0; c < 32; c++) {
            unsigned mw = MAP_SUB + r * 32 + c; uint16_t e = vram[mw];
            vis[mw] = 1;
            if ((e & 0xDC00) != 0x0000 || !(e & 0x2000)) return fail(n, ph, "BG2 map entry", c);
            unsigned w = BG2_BASE + (e & 0x3FF) * 16;
            if (w < 0x7540u) return fail(n, ph, "BG2 tile inside the 4bpp slots", c);
            for (int i = 0; i < 16; i++) {
                uint16_t want = c < SUBW ? rd16(sub_of(m) + (r * SUBW + c) * 32 + i * 2) : 0;
                vis[w + i] = 1;
                if (vram[w + i] != want) return fail(n, ph, c < SUBW ? "subtitle pixels" : "blank subtitle tile", r * SUBW + c);
            }
        }
    return 1;
}
/* the subtitle mid-change (one half new): its map and tiles still show */
static void mark_sub(void) {
    for (int i = 0; i < SUBH * 32; i++) {
        unsigned mw = MAP_SUB + i, w = BG2_BASE + (vram[mw] & 0x3FF) * 16;
        vis[mw] = 1;
        for (int j = 0; j < 16; j++) vis[w + j] = 1;
    }
}

static int apply_phase(const uint8_t *rec, uint32_t n, int ph) {
    int p = (int)(n & 1);
    for (int k = 0; k < nruns; k++) {
        const Run *u = &runs[k];
        if (u->phase != ph) continue;
        const uint8_t *s = rec + u->off;
        if (u->target == T_CGRAM) { memcpy(cgram, s, u->len); continue; }
        for (unsigned i = 0; i < u->len / 2; i++) {
            unsigned w = u->vmadd[p] + i;
            if (w > 0x7FFF) return fail(n, phase_name[ph], "run past the end of VRAM", -1);
            /* only V0 (with the flip) and the subtitle may touch what's on screen */
            if (ph != V0 && u->kind != K_SUB && shown != UINT32_MAX && vis[w])
                return fail(n, phase_name[ph], "writes a word the frame on screen reads", (int)w);
            vram[w] = rd16(s + i * 2);
        }
    }
    return 1;
}

static int self_check(const uint8_t *st, const uint8_t *recs) {
    shown = UINT32_MAX;                              /* once per subtitle track */
    memset(vram, 0, sizeof vram);                    /* the player clears VRAM first */
    memset(cgram, 0, sizeof cgram);
    for (int i = 0; i < TH * 32; i++) vram[GRAY_MAP + i] = rd16(st + i * 2);
    for (int i = 0; i < SUBH * 32; i++) vram[MAP_SUB + i] = rd16(st + 1536 + i * 2);
    for (uint32_t n = 0; n < nframes; n++) {
        const uint8_t *rec = recs + (size_t)n * REC_BYTES;
        if (!check_box(n)) return 0;
        for (int ph = 0; ph < NPHASE; ph++) {
            if (!apply_phase(rec, n, ph)) return 0;
            if (ph == V0) {                          /* the flip */
                shown = n;
                if (!check_picture(n, n, "the flip") || !check_sub(n, n, "the flip")) return 0;
            } else if (shown != UINT32_MAX) {        /* frame n-1 must still be whole */
                if (!check_picture(shown, n, phase_name[ph])) return 0;
                if (ph == S0) { if (!check_sub(shown, n, "S0")) return 0; }     /* n-1's subtitle */
                else if (ph >= V2) { if (!check_sub(n, n, phase_name[ph])) return 0; }   /* n's is in */
                else mark_sub();                     /* V1, S1: half of each */
            }
        }
    }
    return 1;
}

/* ---- output ---- */
static void wr(FILE *f, const void *b, size_t n) { if (fwrite(b, 1, n, f) != n) die("write failed"); }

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
    const char *sublang = NULL, *audlang = NULL, *audp[MAXTRACKS] = { NULL };
    unsigned naud = 1;                     /* track 0 is the .fmv3's own soundtrack */
    if (argc < 3) {
        fprintf(stderr, "usage: hx422_fmv2l_pack <in.fmv3> <out.hxv> [--sublang eng,jpn,...]\n"
                        "         [--audio lang.pcm]... [--audiolang eng,jpn,...]\n");
        return 2;
    }
    for (int i = 3; i < argc; i++) {
        if (!strcmp(argv[i], "--sublang") && i + 1 < argc) sublang = argv[++i];
        else if (!strcmp(argv[i], "--audiolang") && i + 1 < argc) audlang = argv[++i];
        else if (!strcmp(argv[i], "--audio") && i + 1 < argc) {
            if (naud == MAXTRACKS) die("at most 8 audio tracks");
            audp[naud++] = argv[++i];
        } else { fprintf(stderr, "unknown option %s\n", argv[i]); return 2; }
    }
    load(argv[1]);
    layout();
    if (sub_part_len[0] + sub_part_len[1] != SUBT * 32 + g_boxb) die("internal: the subtitle halves don't make a bitmap");

    /* the static block, and after it the track table */
    uint8_t st[STATIC_LEN]; memset(st, 0, sizeof st);
    build_static(st);
    char subtag[MAXTRACKS][4] = {{0}}, audtag[MAXTRACKS][4] = {{0}};
    if (tags(sublang, subtag) > g_ntracks) die("--sublang names more tracks than the .fmv3 has");
    if (tags(audlang, audtag) > naud) die("--audiolang names more tracks than there are");
    for (unsigned k = 0; k < MAXTRACKS; k++) {
        memcpy(st + SUBTAGS + k * 4, subtag[k], 4);
        memcpy(st + SUBTAGS + 32 + k * 4, audtag[k], 4);
    }

    /* the language soundtracks: raw s16le stereo, the same length as track 0 */
    const uint32_t alen = nframes * abytes;
    uint8_t *aud[MAXTRACKS] = { audio };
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

    /* Every subtitle track through the VRAM model. Track 0's records are
     * the file's; any other must equal track 0's with the two halves
     * replaced, which is exactly what the ARM does on the cart. */
    uint8_t *recs = malloc((size_t)nframes * REC_BYTES), *rk = malloc(REC_BYTES);
    if (!recs || !rk) die("out of memory");
    for (unsigned k = g_ntracks; k-- > 0; ) {
        g_track = k;
        for (uint32_t n = 0; n < nframes; n++) build_record(n, recs + (size_t)n * REC_BYTES);
        if (!self_check(st, recs)) { fprintf(stderr, "subtitle track %u\n", k); die("self-check FAILED: nothing written"); }
        if (k) for (uint32_t n = 0; n < nframes; n++) {
            g_track = 0; build_record(n, rk);
            memcpy(rk + sub_part_off[0], subk_of(n, k), sub_part_len[0]);
            memcpy(rk + sub_part_off[1], subk_of(n, k) + sub_part_len[0], sub_part_len[1]);   /* with the box */
            if (memcmp(rk, recs + (size_t)n * REC_BYTES, REC_BYTES)) die("internal: a track isn't its two halves");
        }
    }
    g_track = 0;                           /* recs: track 0, as the file carries them */

    /* layout. A file record is the ring record (track 0 in place) and then
     * the other tracks' bitmaps, padded to whole sectors. */
    const uint32_t frec = (REC_BYTES + (g_ntracks - 1) * g_slot + SECTOR - 1) / SECTOR * SECTOR;
    const uint32_t fmt_off = 12, hxfv_off = fmt_off + 8 + 16;     /* 36 */
    const uint32_t hdr_off = hxfv_off + 8;                       /* 44 */
    const uint32_t st_off = hdr_off + 256;
    const uint32_t rec_off = (st_off + sizeof st + SECTOR - 1) / SECTOR * SECTOR;
    uint32_t hxfv_len = rec_off + nframes * frec - hdr_off;
    const uint32_t data_off = hdr_off + hxfv_len;                /* "data" chunk header */
    uint32_t aoff[MAXTRACKS];              /* each soundtrack's first byte, in the file */
    for (unsigned k = 0; k < naud; k++) aoff[k] = data_off + 8 + k * (8 + alen + (alen & 1));
    for (unsigned k = 0; k < MAXTRACKS; k++) put32(st + SUBTAGS + 64 + k * 4, k < naud ? aoff[k] : 0);
    const uint32_t riff_len = data_off + naud * (8 + alen + (alen & 1)) - 8;

    uint8_t hd[256]; memset(hd, 0, sizeof hd);
    memcpy(hd, "HXFV", 4);
    put16(hd + 4, 4);                      /* version 4: 3 + subtitle and audio tracks */
    put16(hd + 6, 256);                    /* header bytes */
    put16(hd + 8, W); put16(hd + 10, H); put16(hd + 12, FPS); put16(hd + 14, 2);   /* layers */
    put32(hd + 16, nframes);
    put32(hd + 20, REC_BYTES);
    put32(hd + 24, rec_off);               /* record 0, file offset */
    put32(hd + 28, st_off);                /* static block, file offset */
    put32(hd + 32, rate);
    put32(hd + 36, rate / FPS);            /* audio frames per video frame */
    put32(hd + 40, data_off + 8);          /* audio data, file offset */
    put32(hd + 44, alen);
    /* +48: per phase S0 V1 S1 V2 S2 V0: offset in the record, bytes */
    for (int ph = 0; ph < NPHASE; ph++) { put16(hd + 48 + ph * 4, phase_off[ph]); put16(hd + 50 + ph * 4, phase_len[ph]); }
    /* +72: runs, 12 B each, in record order: offset, bytes, phase, target
     * (0 VRAM words via $2118/9, VMAIN $80; 1 CGRAM from 0), VMADD even, VMADD odd, 2 spare */
    put16(hd + 72, (uint32_t)nruns);
    for (int k = 0; k < nruns; k++) {
        uint8_t *e = hd + 74 + k * 12;
        put16(e, runs[k].off); put16(e + 2, runs[k].len);
        e[4] = (uint8_t)runs[k].phase; e[5] = (uint8_t)runs[k].target;
        put16(e + 6, runs[k].vmadd[0]); put16(e + 8, runs[k].vmadd[1]);
    }
    if (74 + nruns * 12 > 218) die("internal: run table overflows the header");   /* room for 12 */
    hd[218] = (uint8_t)g_boxb;             /* the box: bytes the player reads after V2's runs */
    /* +224: tracks (version 4). The ARM swaps subtitle tracks per record:
     * track k > 0 is 2,016 B (2,020 with the box) at file record + 38,400 +
     * (k-1) * that, and it goes over the record's two halves. */
    hd[224] = (uint8_t)g_ntracks;                               /* subtitle tracks */
    hd[225] = (uint8_t)naud;                                    /* audio tracks (full mixes) */
    put16(hd + 226, frec / SECTOR);                             /* file record stride, sectors */
    put32(hd + 228, REC_BYTES);                                 /* track 1's offset in a file record */
    put16(hd + 232, sub_part_off[0]); put16(hd + 234, sub_part_len[0]);   /* half A in the record */
    put16(hd + 236, sub_part_off[1]); put16(hd + 238, sub_part_len[1]);   /* half B */
    /* +240: the PPU. Flip registers per parity, then fixed ones and scrolls. */
    hd[240] = (uint8_t)(BG2_BASE >> 12 << 4 | BG1_EVEN >> 12);  /* BG12NBA even: $62 */
    hd[241] = (uint8_t)(BG2_BASE >> 12 << 4 | BG1_ODD >> 12);   /* odd: $64 */
    hd[242] = (uint8_t)(GRAY_A >> 12);                          /* BG34NBA even: $00 */
    hd[243] = (uint8_t)(GRAY_B >> 12);                          /* odd: $01 */
    hd[244] = (uint8_t)(MAP >> 10 << 2);                        /* BG1SC = BG2SC: $78 */
    hd[245] = (uint8_t)(GRAY_MAP >> 10 << 2);                   /* BG3SC: $7C */
    hd[246] = 16;                                               /* force-blank lines above the picture */
    hd[247] = (uint8_t)SUBH * 8;                                /* subtitle band height */
    put16(hd + 248, 0x3F8);                                     /* BG1/BG3 HOFS: -8 (240 centred) */
    put16(hd + 250, 0x3EF);                                     /* BG1/BG3 VOFS: row 0 on line 17 */
    put16(hd + 252, (uint32_t)(-(8 + SUBX)) & 0x3FF);           /* BG2 HOFS: column 0 at screen x 44 */
    put16(hd + 254, (uint32_t)(TH * 8 - (17 + SUBY)) & 0x3FF);  /* BG2 VOFS: row 24 on line 177 */

    uint8_t *hx = malloc(rec_off - hdr_off);         /* header, static block, pad */
    if (!hx) die("out of memory");
    memset(hx, 0, rec_off - hdr_off);
    memcpy(hx, hd, 256); memcpy(hx + 256, st, sizeof st);

    FILE *o = fopen(argv[2], "wb");
    if (!o) { perror(argv[2]); return 1; }
    uint8_t b[64];
    memcpy(b, "RIFF", 4); put32(b + 4, riff_len); memcpy(b + 8, "WAVE", 4); wr(o, b, 12);
    memcpy(b, "fmt ", 4); put32(b + 4, 16);
    put16(b + 8, 1); put16(b + 10, 2); put32(b + 12, rate); put32(b + 16, rate * 4);
    put16(b + 20, 4); put16(b + 22, 16); wr(o, b, 24);
    memcpy(b, "hxfv", 4); put32(b + 4, hxfv_len); wr(o, b, 8);
    wr(o, hx, rec_off - hdr_off);
    uint8_t *fr = calloc(frec, 1);
    if (!fr) die("out of memory");
    for (uint32_t n = 0; n < nframes; n++) {
        memcpy(fr, recs + (size_t)n * REC_BYTES, REC_BYTES);
        for (unsigned k = 1; k < g_ntracks; k++) memcpy(fr + REC_BYTES + (k - 1) * g_slot, subk_of(n, k), g_slot);
        wr(o, fr, frec);
    }
    for (unsigned k = 0; k < naud; k++) {  /* "data", then "hxa1".."hxa7" */
        char id[5] = "data";
        if (k) { id[0] = 'h'; id[1] = 'x'; id[2] = 'a'; id[3] = (char)('0' + k); }
        memcpy(b, id, 4); put32(b + 4, alen); wr(o, b, 8);
        wr(o, aud[k], alen);
        if (alen & 1) wr(o, "", 1);
    }
    fclose(o);

    printf("hx422_fmv2l_pack: %u frames (%.2f s), self-check OK on %u subtitle track%s\n", nframes,
           (double)nframes / FPS, g_ntracks, g_ntracks == 1 ? "" : "s");
    printf("  video  %u B/frame (%u sectors; %u in the file with the tracks) at file %u; %u KB/s at %d fps\n",
           REC_BYTES, REC_BYTES / SECTOR, frec / SECTOR, rec_off, REC_BYTES * FPS / 1024, FPS);
    printf("  audio  %u Hz stereo s16, %u frames per video frame, %u track%s, data at file %u\n",
           rate, rate / FPS, naud, naud == 1 ? "" : "s", data_off + 8);
    for (unsigned k = 0; k < g_ntracks; k++) printf("  subtitle track %u: %.4s\n", k, subtag[k][0] ? subtag[k] : "-");
    for (unsigned k = 0; k < naud; k++) printf("  audio track %u: %.4s at file %u\n", k, audtag[k][0] ? audtag[k] : "-", aoff[k]);
    if (g_boxb) {
        unsigned nb = 0;
        for (unsigned k = 0; k < g_ntracks; k++) { g_track = k; for (uint32_t n = 0; n < nframes; n++) nb += sub_of(n)[SUBT * 32 + 2] != 0; }
        g_track = 0;
        printf("  box: %u B after V2's subtitle half; %u track-frames have one\n", g_boxb, nb);
    }
    printf("  per phase:");
    for (int ph = 0; ph < NPHASE; ph++) printf(" %s %u", phase_name[ph], phase_len[ph]);
    printf("\n");
    return 0;
}
