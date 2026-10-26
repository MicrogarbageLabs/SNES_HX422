/* ============================================================
 *  hx422_fmv2l_encode.c — HX-422 TWO-LAYER FMV encoder (test tool).
 *
 *  240x200 or 240x192 (--height), 20 fps. Each frame is a 4bpp BG1 main layer
 *  plus a 2bpp BG3 sub layer, summed by SNES additive color math:
 *
 *    BG1  7 palettes (CGRAM pal 1-7) of 15 colors + transparent/black
 *    BG3  ONE palette for every tile (CGRAM 0-3): 0 = transparent, 1-3 = gray
 *         levels g1<g2<g3 (5-bit units, default 1,2,3)
 *    out  min(31, main5 + gray5) per channel  (CGADSUB add, BG1 + backdrop)
 *
 *  So every main color becomes a 4-step brightness ramp. BG3 palette 0 only
 *  overlaps BG1 palette 0, which is why BG1 gets 7 palettes, not 8. The BG3
 *  map is static (screen tile t = tile t, palette 0) and is not in the file.
 *  Probe numbers (15 Big Buck Bunny frames, mean PSNR): production 4bpp x8 at
 *  dither 18 = 27.2 dB; this layout at dither 4 = 34.5 dB, at dither 0 = 35.3.
 *
 *  --layers 1 writes the production layout instead (8 palettes, no BG3, dither
 *  18) in the same container, for A/B previews.
 *
 *  ---- .fmv3 = 32 B header, then nframes units of [audio | video] ----
 *
 *    +0  "FMV3"   +4 u16 w   +6 u16 h   +8 u16 fps   +10 u16 audio channels
 *    +12 u32 nframes   +16 u32 audio rate   +20 u16 audio bits
 *    +22 u16 layers (1 or 2)   +24 u32 audio bytes per frame
 *    +28 u32 video bytes per frame
 *
 *    video = CGRAM 256 B (BGR555 LE, all 8 palettes)
 *          | BG1 map N x u16 (tile t = screen tile t, palette in bits 10-12)
 *          | BG1 CHR N x 32 B (4bpp planar)
 *          | BG3 CHR N x 16 B (2bpp planar; layers 2 only); N = 750 at 200, 720 at 192
 *          | subtitle CHR 63 x 32 B per track (2 layers at 192 only, see below)
 *    = 25,756 / 37,756 B at 200 (1 / 2 layers), 24,736 / 38,272 B at 192
 *      (+2,016 B for each subtitle track past the first: readers get the track
 *      count from +28, the header having no spare field)
 *
 *  ---- subtitles (the cart layout, docs/fmv-2layer.md) ----
 *
 *  2 layers at 192 always carry a subtitle slot: a 168x24 BG2 4bpp bitmap,
 *  21x3 tiles row-major, all zero when there's no text. The player shows it
 *  at x 36, y 160 of the picture, over BG1, without color math. Its colors
 *  are BG1/BG2 palette 0, which the video never uses: 0 transparent, 1-3 the
 *  BG3 grays, 4-15 a palette fitted once for the whole clip (so CGRAM 4-15 is
 *  the same in every frame, and the bitmap can land in any vblank).
 *  --subs takes the text pre-rendered as raw RGBA 168x24 frames (encode-fmv2l.ps1
 *  renders .srt/.ass with ffmpeg's libass); alpha < 128 is transparent.
 *  --subs again adds another track (a language), up to 8. Every track shares
 *  the one palette, fitted over all of them, because CGRAM 4-15 is fixed for
 *  the clip whichever track plays. Without --subs there is one blank track.
 *
 *  The box (unless --no-box): each track's bitmap is followed by 4 bytes, the
 *  translucent box the player can draw behind the text: x0, x1 (screen x,
 *  WH2/WH3, inclusive), t (the line whose hblank starts it) and b (its last
 *  line), the text's bounds plus --box-margin (4,2); all zero with no text.
 *  On the box's lines the cart halves BG1 inside it and adds no gray anywhere
 *  on the line (one colour-math setting for the whole line), so the encoder
 *  fits those rows without gray, for the union of every track's box: the
 *  frame then shows the same whichever track plays, box on or off. Header +22
 *  carries the flag: layers | $100.
 *
 *  Build: gcc -std=c11 -Wall -O2 -fopenmp -static tools/hx422_fmv2l_encode.c -o build/hx422_fmv2l_encode.exe
 *  Usage: hx422_fmv2l_encode <in.rgb|-> <out.fmv3> [audio.pcm|none]
 *           [--layers 1|2] [--height 192|200] [--dither N] [--gray a,b,c] [--weights r,g,b] [--black N] [--total N] [-n N]
 *           [--subs subs.rgba] [--no-box] [--box-margin x,y]
 *         input = raw RGB24 240xH frames; audio = s16le stereo 44.1 kHz.
 *  (tools/encode-fmv2l.ps1 runs the whole thing.)
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>
#ifdef _WIN32
#include <io.h>
#include <fcntl.h>
#endif

#define W        240
#define HMAX     200                      /* --height 192 or 200 */
#define TS       8
#define TW       (W / TS)
#define NTMAX    (TW * HMAX / TS)         /* 750 */
#define FPS      20
#define RATE     44100
#define ACH      2
#define ABITS    16
#define ABYTES   (RATE / FPS * ACH * (ABITS / 8))   /* 8820 */
#define HDRSZ    32
#define KMEANS_TILE   10
#define REFINE_PASSES 3
#define COLOR_LLOYD   4
#define JOINT_ITERS   6
#define BATCH    64                       /* frames encoded in parallel */
#define SUBW     168                      /* subtitle bitmap, 21 x 3 tiles */
#define SUBH     24
#define SUBBYTES (SUBW / TS * SUBH / TS * 32)      /* 2016 */
#define SUBPOOL  1000000                  /* pixels sampled for the subtitle palette */
#define SUBTRACKS 8                       /* subtitle tracks (languages), at most */
#define SUBX     36                       /* the bitmap's place in the picture */
#define SUBY     160
#define BOXB     4                        /* the box after each track's bitmap */

typedef struct { int r, g, b, ng; } Col;  /* 0..255; ng: a picture pixel on a box line, no gray */
typedef struct { int r, g, b; } P5;       /* 0..31  */

/* ---- options (set once in main, read-only in the workers) ---- */
static int g_layers = 2;
static int g_dither = -1;                 /* -1: 4 for two layers, 18 for one */
static int g_gray[4] = { 0, 1, 2, 3 };
static long g_wt[3] = { 3, 6, 2 };         /* --weights r,g,b: cdist's */
static int g_h = 200, g_ntiles = NTMAX;   /* picture height and its tile count (720 at 192) */
static int g_subslot;                     /* 2 layers at 192: the file carries the subtitle slot */
static P5  g_subpal[16];                  /* palette 0 as written: 1-3 grays, 4-15 subtitle colors */
static int g_ntracks = 1;                 /* subtitle tracks written per frame (a blank one without --subs) */
static int g_box = 1, g_boxmx = 4, g_boxmy = 2;   /* --no-box, --box-margin x,y */
static int g_slot = SUBBYTES;             /* one track's bytes: the bitmap, + the box */

typedef struct {
    Col img[W * HMAX];
    int npal, pal0;                       /* palettes pal0 .. pal0+npal-1 */
    int tilepal[NTMAX];                  /* 0..npal-1 */
    P5  mainp[8][16];                     /* [.][0] black */
    P5  sub[4];                           /* BG3 palette 0; all black for 1 layer */
    uint8_t chr4[NTMAX][32], chr2[NTMAX][16];
    double mse;
} Frame;

static int b5(int v8) { return v8 >> 3; }
static int e8(int v5) { return (v5 << 3) | (v5 >> 2); }     /* = ppu.c at brightness 15 */
static int clampi(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }
static P5  to5(Col c) { return (P5){ b5(c.r), b5(c.g), b5(c.b) }; }
/* the picture's color error, weighted the way the eye sees it (--weights,
 * default 3:6:2). Plain RGB let green tiles join palettes of teal, blue and
 * gray: grass and bushes came out colder and darker than the tiles round
 * them and popped (John, 2026-10-25). On 30 s of Big Buck Bunny 3:6:2 cut
 * tiles 3+ darker than their neighbours from 3.3 to 0.3 a frame and tiles
 * jumping 3+ in brightness on a still source from 20 to 9, for -0.36 dB of
 * plain-RGB PSNR. */
static long cdist(Col a, Col b) {
    long dr = a.r - b.r, dg = a.g - b.g, db = a.b - b.b;
    return g_wt[0]*dr*dr + g_wt[1]*dg*dg + g_wt[2]*db*db;
}
static long cdist_rgb(Col a, Col b) {                    /* plain: the PSNR, the subtitle colors */
    long dr = a.r - b.r, dg = a.g - b.g, db = a.b - b.b;
    return dr*dr + dg*dg + db*db;
}
/* what the PPU shows for main color m + sub color s (additive, clamped) */
static Col disp(P5 m, P5 s) {
    int r = m.r + s.r, g = m.g + s.g, b = m.b + s.b;
    return (Col){ e8(r > 31 ? 31 : r), e8(g > 31 ? 31 : g), e8(b > 31 ? 31 : b) };
}

static const int bayer8[64] = {
     0,32, 8,40, 2,34,10,42,  48,16,56,24,50,18,58,26,
    12,44, 4,36,14,46, 6,38,  60,28,52,20,62,30,54,22,
     3,35,11,43, 1,33, 9,41,  51,19,59,27,49,17,57,25,
    15,47, 7,39,13,45, 5,37,  63,31,55,23,61,29,53,21
};

static void tile_pixels(const Frame *f, int t, Col *dst) {
    int tx = (t % TW) * TS, ty = (t / TW) * TS, n = 0;
    for (int y = 0; y < TS; y++)
        for (int x = 0; x < TS; x++) dst[n++] = f->img[(ty + y) * W + tx + x];
}

/* nearest displayable (main i, sub j) to target t in palette p. The black
 * slot (main 0, so black + a gray) only for a target that is dark itself:
 * where a tile's palette has nothing dark enough, black + gray 3 came out
 * nearest for single pixels inside green and brown, and a neutral gray in a
 * coloured area reads as a black hole (sparse dots, a new place each frame,
 * on the cart) */
static int g_black = -1;                 /* --black N: the slot for targets up to N (8-bit, every channel); -1 = the top gray's level, 255 = always */
static long best_pair(const Frame *f, int p, Col t, int *bi, int *bj) {
    int nj = g_layers == 2 && !t.ng ? 4 : 1;
    long best = -1; int Bi = 0, Bj = 0;
    int lim = g_black >= 0 ? g_black : e8(g_gray[3]);   /* 24 at the default grays: 0 dots, -0.02 dB (BBB, 10 s) */
    int i0 = (t.r > lim || t.g > lim || t.b > lim) ? 1 : 0;
    for (int i = i0; i < 16; i++)
        for (int j = 0; j < nj; j++) {
            long d = cdist(disp(f->mainp[p][i], f->sub[j]), t);
            if (best < 0 || d < best) { best = d; Bi = i; Bj = j; }
        }
    *bi = Bi; *bj = Bj; return best;
}
static long tile_err(const Frame *f, const Col *px, int p) {
    long e = 0; int bi, bj;
    for (int i = 0; i < 64; i++) e += best_pair(f, p, px[i], &bi, &bj);
    return e;
}

/* ---- median cut ---- */
typedef struct { int lo, hi; } Range;
static int col_axis(const Col *c, int ax) { return ax == 0 ? c->r : ax == 1 ? c->g : c->b; }
static void sort_axis(Col *px, int n, int ax) {          /* counting sort: thread-safe, no qsort state */
    static const int K = 256;
    int cnt[256] = {0};
    for (int i = 0; i < n; i++) cnt[col_axis(&px[i], ax)]++;
    Col *tmp = malloc(sizeof(Col) * (size_t)n); int pos[256], s = 0;
    for (int k = 0; k < K; k++) { pos[k] = s; s += cnt[k]; }
    for (int i = 0; i < n; i++) tmp[pos[col_axis(&px[i], ax)]++] = px[i];
    memcpy(px, tmp, sizeof(Col) * (size_t)n); free(tmp);
}
static void box_range(const Col *px, int lo, int hi, int *rng, int *amax) {
    int mn[3] = {255,255,255}, mx[3] = {0,0,0};
    for (int j = lo; j < hi; j++) {
        int v[3] = { px[j].r, px[j].g, px[j].b };
        for (int a = 0; a < 3; a++) { if (v[a] < mn[a]) mn[a] = v[a]; if (v[a] > mx[a]) mx[a] = v[a]; }
    }
    *rng = (mx[0]-mn[0]) + (mx[1]-mn[1]) + (mx[2]-mn[2]);
    *amax = (mx[0]-mn[0] >= mx[1]-mn[1] && mx[0]-mn[0] >= mx[2]-mn[2]) ? 0
          : (mx[1]-mn[1] >= mx[2]-mn[2]) ? 1 : 2;
}
static void median_cut(Col *px, int n, int k, Col *out) {
    if (n <= 0) { for (int i = 0; i < k; i++) out[i] = (Col){0,0,0}; return; }
    Range box[16]; int nb = 1; box[0] = (Range){0, n};
    while (nb < k) {
        int best = -1, bestr = -1;
        for (int i = 0; i < nb; i++) {
            if (box[i].hi - box[i].lo < 2) continue;
            int rng, ax; box_range(px, box[i].lo, box[i].hi, &rng, &ax);
            if (rng > bestr) { bestr = rng; best = i; }
        }
        if (best < 0) break;
        int rng, ax; box_range(px, box[best].lo, box[best].hi, &rng, &ax);
        sort_axis(px + box[best].lo, box[best].hi - box[best].lo, ax);
        int mid = (box[best].lo + box[best].hi) / 2;
        box[nb++] = (Range){ mid, box[best].hi };
        box[best].hi = mid;
    }
    for (int i = 0; i < k; i++) {
        if (i < nb && box[i].hi > box[i].lo) {
            long sr = 0, sg = 0, sb = 0; int lo = box[i].lo, hi = box[i].hi;
            for (int j = lo; j < hi; j++) { sr += px[j].r; sg += px[j].g; sb += px[j].b; }
            int c = hi - lo; out[i] = (Col){ (int)(sr/c), (int)(sg/c), (int)(sb/c) };
        } else out[i] = (Col){0,0,0};
    }
}

/* Fit palette p's 15 main colors to its tiles. Seed = a plain 4bpp palette
 * (median cut + Lloyd, black free), then, with the gray sub held fixed,
 * alternating least squares: assign every pixel its best (main, gray) pair and
 * move each main color to the mean of (target - its gray). Keep the best seen,
 * so the result is never worse than the seed. */
static void build_palette(Frame *f, int p, Col *pool) {
    int n = 0;
    for (int t = 0; t < g_ntiles; t++)
        if (f->tilepal[t] == p) { tile_pixels(f, t, pool + n); n += 64; }
    P5 *m = f->mainp[p];
    m[0] = (P5){0,0,0};
    if (n == 0) { for (int i = 1; i < 16; i++) m[i] = (P5){0,0,0}; return; }

    Col cen[15]; median_cut(pool, n, 15, cen);
    for (int it = 0; it < COLOR_LLOYD; it++) {
        long sr[15] = {0}, sg[15] = {0}, sb[15] = {0}; int cn[15] = {0};
        for (int i = 0; i < n; i++) {
            long bd = cdist(pool[i], (Col){0,0,0}); int bk = -1;
            for (int k = 0; k < 15; k++) { long d = cdist(pool[i], cen[k]); if (d < bd) { bd = d; bk = k; } }
            if (bk < 0) continue;                           /* the black slot takes it */
            sr[bk] += pool[i].r; sg[bk] += pool[i].g; sb[bk] += pool[i].b; cn[bk]++;
        }
        for (int k = 0; k < 15; k++) if (cn[k]) cen[k] = (Col){ (int)(sr[k]/cn[k]), (int)(sg[k]/cn[k]), (int)(sb[k]/cn[k]) };
    }
    for (int k = 0; k < 15; k++) m[k + 1] = to5(cen[k]);
    if (g_layers == 1) return;

    P5 bm[16]; memcpy(bm, m, sizeof bm);
    long berr = 0; int bi, bj;
    for (int i = 0; i < n; i++) berr += best_pair(f, p, pool[i], &bi, &bj);
    for (int it = 0; it < JOINT_ITERS; it++) {
        long acc[16][3] = {{0}}; int cnt[16] = {0}; long worst = -1; int wi = 0;
        for (int i = 0; i < n; i++) {
            long e = best_pair(f, p, pool[i], &bi, &bj);
            if (e > worst) { worst = e; wi = i; }
            if (!bi) continue;
            P5 t5 = to5(pool[i]); P5 s = f->sub[bj];
            acc[bi][0] += clampi(t5.r - s.r, 0, 31); acc[bi][1] += clampi(t5.g - s.g, 0, 31);
            acc[bi][2] += clampi(t5.b - s.b, 0, 31); cnt[bi]++;
        }
        for (int i = 1; i < 16; i++)
            m[i] = cnt[i] ? (P5){ (int)((acc[i][0] + cnt[i]/2) / cnt[i]), (int)((acc[i][1] + cnt[i]/2) / cnt[i]),
                                  (int)((acc[i][2] + cnt[i]/2) / cnt[i]) }
                          : to5(pool[wi]);                  /* reseed an unused color at the worst pixel */
        long e = 0;
        for (int i = 0; i < n; i++) e += best_pair(f, p, pool[i], &bi, &bj);
        if (e < berr) { berr = e; memcpy(bm, m, sizeof bm); }
    }
    memcpy(m, bm, sizeof bm);
}

static void encode_frame(Frame *f) {
    static const int NP[3] = { 0, 8, 7 };
    f->npal = NP[g_layers]; f->pal0 = 8 - f->npal;          /* 2 layers: pal 1-7 */
    for (int j = 0; j < 4; j++) {
        int v = g_layers == 2 ? g_gray[j] : 0; f->sub[j] = (P5){ v, v, v };
    }
    Col *pool = malloc(sizeof(Col) * g_ntiles * 64);

    /* seed: k-means on tile averages */
    Col avg[NTMAX], cen[8];
    for (int t = 0; t < g_ntiles; t++) {
        Col px[64]; tile_pixels(f, t, px); long r = 0, g = 0, b = 0;
        for (int i = 0; i < 64; i++) { r += px[i].r; g += px[i].g; b += px[i].b; }
        avg[t] = (Col){ (int)(r/64), (int)(g/64), (int)(b/64) };
    }
    for (int c = 0; c < f->npal; c++) cen[c] = avg[c * g_ntiles / f->npal];
    for (int it = 0; it < KMEANS_TILE; it++) {
        for (int t = 0; t < g_ntiles; t++) {
            long bd = -1; int bc = 0;
            for (int c = 0; c < f->npal; c++) { long d = cdist(avg[t], cen[c]); if (bd < 0 || d < bd) { bd = d; bc = c; } }
            f->tilepal[t] = bc;
        }
        for (int c = 0; c < f->npal; c++) {
            long r = 0, g = 0, b = 0; int n = 0;
            for (int t = 0; t < g_ntiles; t++) if (f->tilepal[t] == c) { r += avg[t].r; g += avg[t].g; b += avg[t].b; n++; }
            if (n) cen[c] = (Col){ (int)(r/n), (int)(g/n), (int)(b/n) };
        }
    }
    for (int c = 0; c < f->npal; c++) build_palette(f, c, pool);

    /* refine: move each tile to the palette that renders it best, rebuild;
     * an emptied palette steals the worst-fit tile (as the production encoder). */
    for (int pass = 0; pass < REFINE_PASSES; pass++) {
        int changed = 0;
        for (int t = 0; t < g_ntiles; t++) {
            Col px[64]; tile_pixels(f, t, px); long best = -1; int bc = f->tilepal[t];
            for (int c = 0; c < f->npal; c++) { long e = tile_err(f, px, c); if (best < 0 || e < best) { best = e; bc = c; } }
            if (bc != f->tilepal[t]) { f->tilepal[t] = bc; changed++; }
        }
        int cnt[8] = {0}; for (int t = 0; t < g_ntiles; t++) cnt[f->tilepal[t]]++;
        for (int c = 0; c < f->npal; c++) if (!cnt[c]) {
            long worst = -1; int wt = -1;
            for (int t = 0; t < g_ntiles; t++) if (cnt[f->tilepal[t]] > 1) {
                Col px[64]; tile_pixels(f, t, px); long e = tile_err(f, px, f->tilepal[t]);
                if (e > worst) { worst = e; wt = t; }
            }
            if (wt >= 0) { cnt[f->tilepal[wt]]--; f->tilepal[wt] = c; cnt[c]++; changed++; }
        }
        for (int c = 0; c < f->npal; c++) build_palette(f, c, pool);
        if (!changed) break;
    }
    free(pool);

    /* final: ordered dither, nearest pair -> CHR planes */
    int dith = g_dither >= 0 ? g_dither : (g_layers == 2 ? 4 : 18);
    double mse = 0;
    memset(f->chr4, 0, sizeof f->chr4); memset(f->chr2, 0, sizeof f->chr2);
    for (int t = 0; t < g_ntiles; t++) {
        int p = f->tilepal[t], tx = (t % TW) * TS, ty = (t / TW) * TS;
        for (int y = 0; y < TS; y++) for (int x = 0; x < TS; x++) {
            Col c = f->img[(ty + y) * W + tx + x];
            int d = (bayer8[((ty + y) & 7) * 8 + ((tx + x) & 7)] - 32) * dith / 32;
            Col cd = { clampi(c.r + d, 0, 255), clampi(c.g + d, 0, 255), clampi(c.b + d, 0, 255), c.ng };
            int bi, bj; best_pair(f, p, cd, &bi, &bj);
            mse += cdist_rgb(disp(f->mainp[p][bi], f->sub[bj]), c);
            int bit = 7 - x;
            f->chr4[t][y*2]      |= ((bi >> 0) & 1) << bit;
            f->chr4[t][y*2 + 1]  |= ((bi >> 1) & 1) << bit;
            f->chr4[t][16 + y*2] |= ((bi >> 2) & 1) << bit;
            f->chr4[t][17 + y*2] |= ((bi >> 3) & 1) << bit;
            f->chr2[t][y*2]      |= ((bj >> 0) & 1) << bit;
            f->chr2[t][y*2 + 1]  |= ((bj >> 1) & 1) << bit;
        }
    }
    f->mse = mse / (double)(W * g_h * 3);
}

/* ---- output ---- */
static void w16(FILE *o, unsigned v) { fputc(v & 0xFF, o); fputc((v >> 8) & 0xFF, o); }
static void w32(FILE *o, unsigned v) { w16(o, v & 0xFFFF); w16(o, v >> 16); }
static unsigned video_bytes(void) {
    return 256 + g_ntiles * 2 + g_ntiles * 32 + (g_layers == 2 ? g_ntiles * 16 : 0) + (g_subslot ? g_slot * g_ntracks : 0);
}
static void header(FILE *o, unsigned nframes) {
    fwrite("FMV3", 1, 4, o);
    w16(o, W); w16(o, (unsigned)g_h); w16(o, FPS); w16(o, ACH);
    w32(o, nframes); w32(o, RATE); w16(o, ABITS); w16(o, (unsigned)g_layers | (g_slot > SUBBYTES ? 0x100u : 0));
    w32(o, ABYTES); w32(o, video_bytes());
}
static unsigned bgr(P5 c) { return (unsigned)(c.r | (c.g << 5) | (c.b << 10)); }
static void write_video(FILE *o, const Frame *f, const uint8_t *subchr) {
    for (int p = 0; p < 8; p++) for (int k = 0; k < 16; k++) {
        P5 c = {0,0,0};
        if (p >= f->pal0) c = f->mainp[p - f->pal0][k];
        else if (p == 0 && k < 4 && g_layers == 2) c = f->sub[k];  /* BG3 palette 0 */
        else if (p == 0 && g_subslot) c = g_subpal[k];             /* subtitle colors 4-15 */
        w16(o, bgr(c));
    }
    for (int t = 0; t < g_ntiles; t++) w16(o, (unsigned)t | (unsigned)(f->tilepal[t] + f->pal0) << 10);
    fwrite(f->chr4, 32, (size_t)g_ntiles, o);
    if (g_layers == 2) fwrite(f->chr2, 16, (size_t)g_ntiles, o);
    if (g_subslot) fwrite(subchr, 1, (size_t)g_slot * g_ntracks, o);
}

/* ---- subtitles ---- */
static int read_sub(FILE *sf, uint8_t *rgba) {
    return sf && fread(rgba, 1, SUBW * SUBH * 4, sf) == SUBW * SUBH * 4;
}
static int sub_nearest(Col c) {                          /* palette 0 entry 1..15 */
    long bd = -1; int bk = 1;
    for (int k = 1; k < 16; k++) {
        P5 p = g_subpal[k]; long d = cdist_rgb(c, (Col){ e8(p.r), e8(p.g), e8(p.b) });
        if (bd < 0 || d < bd) { bd = d; bk = k; }
    }
    return bk;
}
/* Fit colors 4-15 to every opaque subtitle pixel in the clip, over every
 * track (median cut + Lloyd, with the three grays held fixed as extra
 * choices), then rewind them. */
static void sub_palette(FILE **sf, int nsf) {
    for (int k = 1; k < 4; k++) g_subpal[k] = (P5){ g_gray[k], g_gray[k], g_gray[k] };
    static uint8_t rgba[SUBW * SUBH * 4];
    long nop = 0;
    for (int s = 0; s < nsf; s++) {
        while (read_sub(sf[s], rgba)) for (int i = 0; i < SUBW * SUBH; i++) nop += rgba[i*4 + 3] >= 128;
        rewind(sf[s]);
    }
    if (!nop) return;
    long stride = nop / SUBPOOL + 1, seen = 0; int n = 0;
    Col *pool = malloc(sizeof(Col) * (size_t)(nop / stride + 1));
    for (int s = 0; s < nsf; s++) {
        while (read_sub(sf[s], rgba))
            for (int i = 0; i < SUBW * SUBH; i++)
                if (rgba[i*4 + 3] >= 128 && seen++ % stride == 0) pool[n++] = (Col){ rgba[i*4], rgba[i*4 + 1], rgba[i*4 + 2] };
        rewind(sf[s]);
    }
    /* 12 colours or fewer (hx422_subrender's three): take them as they are.
     * Median cut splits by count, and merged a few yellow pixels into white */
    int nd = 0; P5 dist[12];
    for (int i = 0; i < n && nd <= 12; i++) {
        P5 c = to5(pool[i]); int k = 0;
        while (k < nd && (dist[k].r != c.r || dist[k].g != c.g || dist[k].b != c.b)) k++;
        if (k == nd) { if (nd < 12) dist[nd] = c; nd++; }
    }
    if (nd <= 12) {
        for (int k = 0; k < 12; k++) g_subpal[k + 4] = dist[k < nd ? k : 0];
        free(pool);
        return;
    }
    Col cen[12]; median_cut(pool, n, 12, cen);
    for (int k = 0; k < 12; k++) g_subpal[k + 4] = to5(cen[k]);
    for (int it = 0; it < COLOR_LLOYD; it++) {
        long acc[16][3] = {{0}}; int cnt[16] = {0};
        for (int i = 0; i < n; i++) {
            int k = sub_nearest(pool[i]);
            acc[k][0] += pool[i].r; acc[k][1] += pool[i].g; acc[k][2] += pool[i].b; cnt[k]++;
        }
        for (int k = 4; k < 16; k++)
            if (cnt[k]) g_subpal[k] = to5((Col){ (int)(acc[k][0] / cnt[k]), (int)(acc[k][1] / cnt[k]), (int)(acc[k][2] / cnt[k]) });
    }
    free(pool);
}
/* next subtitle frame -> 63 planar 4bpp tiles, then (g_box) the box; returns
 * 1 if any pixel shows, and widens picture rows *r0..*r1 to the box's */
static int sub_frame(FILE *sf, uint8_t *chr, int *r0, int *r1) {
    static uint8_t rgba[SUBW * SUBH * 4];
    memset(chr, 0, (size_t)g_slot);
    if (!read_sub(sf, rgba)) return 0;
    int any = 0, x0 = SUBW, x1 = -1, y0 = SUBH, y1 = -1;
    for (int y = 0; y < SUBH; y++) for (int x = 0; x < SUBW; x++) {
        const uint8_t *p = rgba + (y * SUBW + x) * 4;
        if (p[3] < 128) continue;
        int v = sub_nearest((Col){ p[0], p[1], p[2] }), bit = 7 - (x & 7);
        uint8_t *t = chr + ((y / TS) * (SUBW / TS) + x / TS) * 32;
        int ty = y & 7; any = 1;
        t[ty*2]      |= ((v >> 0) & 1) << bit;
        t[ty*2 + 1]  |= ((v >> 1) & 1) << bit;
        t[16 + ty*2] |= ((v >> 2) & 1) << bit;
        t[17 + ty*2] |= ((v >> 3) & 1) << bit;
        if (x < x0) x0 = x;
        if (x > x1) x1 = x;
        if (y < y0) y0 = y;
        if (y > y1) y1 = y;
    }
    if (any && g_box) {
        x0 = clampi(x0 - g_boxmx, 0, SUBW - 1); x1 = clampi(x1 + g_boxmx, 0, SUBW - 1);
        y0 = clampi(y0 - g_boxmy, 0, SUBH - 1); y1 = clampi(y1 + g_boxmy, 0, SUBH - 1);
        if (y1 - y0 < 3) { y1 = y0 + 3 < SUBH ? y0 + 3 : SUBH - 1; y0 = y1 - 3; }   /* the player's minimum, 4 lines */
        uint8_t *b = chr + SUBBYTES;
        b[0] = (uint8_t)(8 + SUBX + x0);              /* picture x 0 is screen x 8 */
        b[1] = (uint8_t)(8 + SUBX + x1);
        b[2] = (uint8_t)(16 + SUBY + y0);             /* picture row r is line r + 17 */
        b[3] = (uint8_t)(17 + SUBY + y1);
        if (SUBY + y0 < *r0) *r0 = SUBY + y0;
        if (SUBY + y1 > *r1) *r1 = SUBY + y1;
    }
    return any;
}
static void write_audio(FILE *o, FILE *af) {
    static unsigned char buf[ABYTES];
    size_t got = af ? fread(buf, 1, ABYTES, af) : 0;
    if (got < ABYTES) memset(buf + got, 0, ABYTES - got);
    fwrite(buf, 1, ABYTES, o);
}
static int read_frame(FILE *in, Frame *f) {
    static unsigned char buf[W * HMAX * 3];
    size_t n = (size_t)W * (size_t)g_h * 3;
    if (fread(buf, 1, n, in) != n) return 0;
    for (int i = 0; i < W * g_h; i++) f->img[i] = (Col){ buf[i*3], buf[i*3+1], buf[i*3+2] };
    return 1;
}
static double psnr(double mse) { return mse <= 0 ? 99.0 : 10.0 * log10(255.0 * 255.0 / mse); }

int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: hx422_fmv2l_encode <in.rgb|-> <out.fmv3> [audio.pcm|none]\n"
                        "         [--layers 1|2] [--height 192|200] [--dither N] [--gray a,b,c] [--weights r,g,b] [--black N] [--total N] [-n N]\n"
                        "         [--subs subs.rgba]...  (one per subtitle track, up to 8) [--no-box] [--box-margin x,y]\n");
        return 1;
    }
    FILE *af = NULL; FILE *sf[SUBTRACKS] = { NULL }; int nsf = 0, maxf = 1 << 30, total = 0;
    for (int i = 3; i < argc; i++) {
        if (!strcmp(argv[i], "--layers") && i + 1 < argc) g_layers = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--dither") && i + 1 < argc) g_dither = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--black") && i + 1 < argc) g_black = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--gray") && i + 1 < argc) {
            if (sscanf(argv[++i], "%d,%d,%d", &g_gray[1], &g_gray[2], &g_gray[3]) != 3) { fprintf(stderr, "--gray wants a,b,c\n"); return 1; }
        }
        else if (!strcmp(argv[i], "--weights") && i + 1 < argc) {
            if (sscanf(argv[++i], "%ld,%ld,%ld", &g_wt[0], &g_wt[1], &g_wt[2]) != 3 || g_wt[0] < 1 || g_wt[1] < 1 || g_wt[2] < 1 ||
                g_wt[0] > 16 || g_wt[1] > 16 || g_wt[2] > 16) { fprintf(stderr, "--weights wants r,g,b, each 1..16\n"); return 1; }
        }
        else if (!strcmp(argv[i], "--height") && i + 1 < argc) g_h = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--no-box")) g_box = 0;
        else if (!strcmp(argv[i], "--box-margin") && i + 1 < argc) {
            if (sscanf(argv[++i], "%d,%d", &g_boxmx, &g_boxmy) != 2 || g_boxmx < 0 || g_boxmy < 0 || g_boxmx > 32 || g_boxmy > 8) {
                fprintf(stderr, "--box-margin wants x,y (0..32, 0..8)\n"); return 1;
            }
        }
        else if (!strcmp(argv[i], "--total") && i + 1 < argc) total = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-n") && i + 1 < argc) maxf = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--subs") && i + 1 < argc) {
            if (nsf == SUBTRACKS) { fprintf(stderr, "at most %d subtitle tracks\n", SUBTRACKS); return 1; }
            sf[nsf] = fopen(argv[++i], "rb"); if (!sf[nsf]) { perror(argv[i]); return 1; }
            nsf++;
        }
        else if (strcmp(argv[i], "none")) { af = fopen(argv[i], "rb"); if (!af) { perror(argv[i]); return 1; } }
    }
    if (g_layers != 1 && g_layers != 2) { fprintf(stderr, "--layers must be 1 or 2\n"); return 1; }
    if (g_h != 192 && g_h != 200) { fprintf(stderr, "--height must be 192 or 200\n"); return 1; }
    g_ntiles = TW * (g_h / TS);
    for (int j = 1; j < 4; j++) if (g_gray[j] < 0 || g_gray[j] > 31) { fprintf(stderr, "gray levels are 0..31\n"); return 1; }
    g_subslot = g_layers == 2 && g_h == 192;
    if (!g_subslot) g_box = 0;
    if (g_box) g_slot = SUBBYTES + BOXB;
    if (nsf && !g_subslot) { fprintf(stderr, "--subs needs the cart layout: 2 layers at --height 192\n"); return 1; }
    if (nsf) { g_ntracks = nsf; sub_palette(sf, nsf); }

    FILE *in;
    if (!strcmp(argv[1], "-")) {
#ifdef _WIN32
        _setmode(_fileno(stdin), _O_BINARY);
#endif
        in = stdin;
    } else if (!(in = fopen(argv[1], "rb"))) { perror(argv[1]); return 1; }
    FILE *o = fopen(argv[2], "wb"); if (!o) { perror(argv[2]); return 1; }
    header(o, 0);

    Frame *batch = malloc(sizeof(Frame) * BATCH);
    if (!batch) { fprintf(stderr, "out of memory\n"); return 1; }
    int nf = 0, nsubf[SUBTRACKS] = { 0 }, nboxf = 0; long nboxrows = 0; double msesum = 0, worst = 99;
    static uint8_t subchr[BATCH][(SUBBYTES + BOXB) * SUBTRACKS];
    for (;;) {
        int nb = 0;
        while (nb < BATCH && nf + nb < maxf && read_frame(in, &batch[nb])) nb++;
        if (!nb) break;
        /* the subtitles first: their boxes' rows are fitted without gray */
        for (int i = 0; i < nb; i++) {
            int r0 = g_h, r1 = -1;
            for (int s = 0; s < g_ntracks; s++) nsubf[s] += sub_frame(sf[s], subchr[i] + g_slot * s, &r0, &r1);
            for (int y = r0; y <= r1; y++) for (int x = 0; x < W; x++) batch[i].img[y * W + x].ng = 1;
            if (r1 >= r0) { nboxf++; nboxrows += r1 - r0 + 1; }
        }
        #pragma omp parallel for schedule(dynamic, 1)
        for (int i = 0; i < nb; i++) encode_frame(&batch[i]);
        for (int i = 0; i < nb; i++) {
            write_audio(o, af); write_video(o, &batch[i], subchr[i]);
            msesum += batch[i].mse; if (psnr(batch[i].mse) < worst) worst = psnr(batch[i].mse);
        }
        nf += nb;
        if (total > 0) fprintf(stderr, "\rencoding: %d/%d (%d%%)", nf, total, nf * 100 / total);
        else fprintf(stderr, "\rencoding: %d", nf);
    }
    fputc('\n', stderr);
    fseek(o, 12, SEEK_SET); w32(o, (unsigned)nf);
    fclose(o); if (in != stdin) fclose(in); if (af) fclose(af); free(batch);
    for (int s = 0; s < nsf; s++) fclose(sf[s]);

    int dith = g_dither >= 0 ? g_dither : (g_layers == 2 ? 4 : 18);
    printf("encoded %d frames -> %s  (%s, dither %d", nf, argv[2], g_layers == 2 ? "2 layers, 7 pal + gray" : "1 layer, 8 pal", dith);
    if (g_layers == 2) printf(", gray %d,%d,%d", g_gray[1], g_gray[2], g_gray[3]);
    printf(", weights %ld:%ld:%ld", g_wt[0], g_wt[1], g_wt[2]);
    printf(")\n  %u+%u B/frame, %.1f s @ %d fps;  mean PSNR %.2f dB (mean-MSE), worst frame %.2f dB\n",
           (unsigned)ABYTES, video_bytes(), nf / (double)FPS, FPS, nf ? psnr(msesum / nf) : 0.0, nf ? worst : 0.0);
    if (g_subslot && nsf)
        for (int s = 0; s < nsf; s++) printf("  subtitle track %d, %d B: text in %d of %d frames\n", s, g_slot, nsubf[s], nf);
    else if (g_subslot) printf("  subtitle slot %d B: blank (no --subs)\n", g_slot);
    if (g_box && nsf) printf("  box: in %d frames, %.1f rows a frame fitted without gray (margin %d,%d)\n",
                             nboxf, nboxf ? (double)nboxrows / nboxf : 0.0, g_boxmx, g_boxmy);
    return nf ? 0 : 1;
}
