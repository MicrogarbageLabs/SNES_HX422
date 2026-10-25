/* ============================================================
 *  hx422_fmv2l_play.c — decode an .fmv3 (hx422_fmv2l_encode.c) the way the
 *  SNES would show it, for previews and A/B tests.
 *
 *  Nothing is shared with the encoder: this reads only the file, and renders
 *  through a small model of the PPU:
 *
 *    BG1  Mode 1 4bpp, map entry = tile | palette << 10; color 0 transparent
 *    BG3  2bpp, static map (screen tile t = tile t, palette 0 = CGRAM 0-3)
 *    main BG1 over the backdrop (CGRAM 0); sub BG3 over COLDATA (black)
 *    math additive, BG1 + backdrop: min(31, main + sub) per channel
 *    5 -> 8 bit by bit replication (src/video/ppu.c at brightness 15)
 *    2 layers at 192 (the cart layout): BG2 subtitle bitmap, 21x3 tiles at
 *    x 36, y 160, palette 0, over BG1 and outside color math. PSNR is taken
 *    before it's drawn, so it measures the picture only.
 *    The box (a .fmv3 whose header +22 has $100: 4 bytes after each track's
 *    bitmap, hx422_fmv2l_encode.c): on lines t+1..b, as the cart sets them
 *    (fmv2.asm), no gray is added anywhere on the line, BG1 + backdrop are
 *    halved inside x0..x1 (fixed-colour math, colour window 2), and BG2 shows
 *    only on those lines. --no-box draws the picture as with the box off.
 *
 *  It also checks what the cart would trip over: map entries that aren't
 *  "tile t" or use palette 0 (2 layers) / flip or priority bits, CGRAM words
 *  with bit 15 set, a truncated file. Any of those fails the run.
 *
 *  Build: gcc -std=c11 -Wall -O2 tools/hx422_fmv2l_play.c -o build/hx422_fmv2l_play.exe
 *  Usage: hx422_fmv2l_play <in.fmv3> [--rgb out.rgb|-] [--pcm out.pcm]
 *                          [--src source.rgb] [--ppm N out.ppm]
 *    --rgb  every frame as raw RGB24 240xH (for ffmpeg; "-" = stdout)
 *    --pcm  the soundtrack, s16le stereo
 *    --src  the 240xH RGB24 source the clip was encoded from: prints PSNR
 *    --ppm  one frame as a PPM
 *  With no output options it just checks the file and prints its summary.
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

#define W      240
#define HMAX   200                      /* files are 240x200 or 240x192 */
#define TW     (W / 8)
#define SUBW   168                      /* subtitle bitmap: 21 x 3 tiles at (SUBX, SUBY) */
#define SUBH   24
#define SUBX   36
#define SUBY   160
#define SUBBYTES (SUBW / 8 * SUBH / 8 * 32)
#define BOXB   4                        /* the box after each track's bitmap */

static unsigned rd16(const uint8_t *p) { return p[0] | (unsigned)p[1] << 8; }
static unsigned rd32(const uint8_t *p) { return rd16(p) | rd16(p + 2) << 16; }
static int e8(int v5) { return (v5 << 3) | (v5 >> 2); }

/* color index of pixel (x, y) of a planar tile, bpp 2 or 4 */
static int pix(const uint8_t *tile, int bpp, int x, int y) {
    int bit = 7 - x, v = ((tile[y*2] >> bit) & 1) | ((tile[y*2 + 1] >> bit) & 1) << 1;
    if (bpp == 4) v |= ((tile[16 + y*2] >> bit) & 1) << 2 | ((tile[17 + y*2] >> bit) & 1) << 3;
    return v;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: hx422_fmv2l_play <in.fmv3> [--rgb out.rgb|-] [--pcm out.pcm] [--src src.rgb] [--ppm N out.ppm] [--track N] [--no-box]\n");
        return 1;
    }
    const char *rgbp = NULL, *pcmp = NULL, *srcp = NULL, *ppmp = NULL; int ppmn = -1, track = 0, boxon = 1;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "--rgb") && i + 1 < argc) rgbp = argv[++i];
        else if (!strcmp(argv[i], "--pcm") && i + 1 < argc) pcmp = argv[++i];
        else if (!strcmp(argv[i], "--src") && i + 1 < argc) srcp = argv[++i];
        else if (!strcmp(argv[i], "--ppm") && i + 2 < argc) { ppmn = atoi(argv[++i]); ppmp = argv[++i]; }
        else if (!strcmp(argv[i], "--track") && i + 1 < argc) track = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--no-box")) boxon = 0;
        else { fprintf(stderr, "unknown option %s\n", argv[i]); return 1; }
    }
    FILE *in = fopen(argv[1], "rb"); if (!in) { perror(argv[1]); return 1; }
    uint8_t hdr[32];
    if (fread(hdr, 1, 32, in) != 32 || memcmp(hdr, "FMV3", 4)) { fprintf(stderr, "%s: not an FMV3 file\n", argv[1]); return 1; }
    unsigned w = rd16(hdr + 4), h = rd16(hdr + 6), fps = rd16(hdr + 8), ach = rd16(hdr + 10);
    unsigned nframes = rd32(hdr + 12), rate = rd32(hdr + 16), abits = rd16(hdr + 20), layers = rd16(hdr + 22);
    unsigned abytes = rd32(hdr + 24), vbytes = rd32(hdr + 28);
    int hasbox = (layers & 0x100) != 0;
    layers &= 0xFF;
    unsigned ntiles = TW * (h / 8), want = 256 + ntiles * 2 + ntiles * 32 + (layers == 2 ? ntiles * 16 : 0);
    int subslot = layers == 2 && h == 192;
    unsigned slot = SUBBYTES + (hasbox ? BOXB : 0);
    /* subtitle tracks: 2,016 B each (+ the box), the rest of the frame (the header has no count) */
    unsigned ntracks = subslot && vbytes > want ? (vbytes - want) / slot : 0;
    if (subslot) want += slot * ntracks;
    if (subslot && track >= (int)ntracks) { fprintf(stderr, "--track %d: the file has %u subtitle tracks\n", track, ntracks); return 1; }
    if (w != W || (h != 192 && h != 200) || (layers != 1 && layers != 2) || vbytes != want || (subslot && !ntracks) || (hasbox && !subslot)) {
        fprintf(stderr, "unsupported: %ux%u, %u layers, %u video bytes (want 240x192 or 240x200, 1-2 layers, %u)\n", w, h, layers, vbytes, want);
        return 1;
    }
    FILE *rgb = NULL, *pcm = NULL, *src = NULL;
    if (rgbp) {
        if (!strcmp(rgbp, "-")) {
#ifdef _WIN32
            _setmode(_fileno(stdout), _O_BINARY);
#endif
            rgb = stdout;
        } else if (!(rgb = fopen(rgbp, "wb"))) { perror(rgbp); return 1; }
    }
    if (pcmp && !(pcm = fopen(pcmp, "wb"))) { perror(pcmp); return 1; }
    if (srcp && !(src = fopen(srcp, "rb"))) { perror(srcp); return 1; }
    FILE *log = rgb == stdout ? stderr : stdout;    /* keep stdout clean when it carries video */
    fprintf(log, "%s: %u frames, %ux%u @ %u fps, %u layer%s, audio %u Hz %u ch %u bit\n",
            argv[1], nframes, w, h, fps, layers, layers == 2 ? "s" : "", rate, ach, abits);

    uint8_t *abuf = malloc(abytes), *vbuf = malloc(vbytes);
    static uint8_t out[W * HMAX * 3], sbuf[W * HMAX * 3];
    size_t fbytes = (size_t)W * h * 3;            /* one frame of RGB24 at this height */
    double msesum = 0, worst = 99; unsigned nsrc = 0, bad = 0, nsubf = 0, nboxf = 0, f;
    for (f = 0; f < nframes; f++) {
        if (fread(abuf, 1, abytes, in) != abytes || fread(vbuf, 1, vbytes, in) != vbytes) {
            fprintf(stderr, "frame %u: file truncated\n", f); bad++; break;
        }
        if (pcm) fwrite(abuf, 1, abytes, pcm);
        const uint8_t *cg = vbuf, *map = vbuf + 256, *chr4 = map + ntiles * 2, *chr2 = chr4 + ntiles * 32, *subc = chr2 + ntiles * 16 + (size_t)slot * (unsigned)track;
        int r5[256], g5[256], b5[256];
        for (int i = 0; i < 256; i++) {
            unsigned c = rd16(cg + i * 2);
            if (c & 0x8000) { if (bad++ < 10) fprintf(stderr, "frame %u: CGRAM %d has bit 15 set\n", f, i); }
            r5[i] = c & 31; g5[i] = (c >> 5) & 31; b5[i] = (c >> 10) & 31;
        }
        /* the box: picture rows by0..by1, x bx0..bx1 (none: by1 < by0) */
        int bx0 = 0, bx1 = -1, by0 = 0, by1 = -1;
        if (hasbox) {
            const uint8_t *bb = subc + SUBBYTES;
            if (bb[2]) {
                if (bb[2] < 176 || bb[3] > 200 || bb[3] < bb[2] + 4 || bb[0] < 8 || bb[1] > 247 || bb[1] < bb[0]) {
                    if (bad++ < 10) fprintf(stderr, "frame %u: box %u,%u lines %u-%u out of range\n", f, bb[0], bb[1], bb[2], bb[3]);
                } else { bx0 = bb[0] - 8; bx1 = bb[1] - 8; by0 = bb[2] + 1 - 17; by1 = bb[3] - 17; nboxf++; }
            } else if (bb[0] | bb[1] | bb[3]) { if (bad++ < 10) fprintf(stderr, "frame %u: box with no line\n", f); }
        }
        int boxline[HMAX] = { 0 };               /* the line's math is the box's */
        for (int y = by0; y <= by1 && boxon; y++) boxline[y] = 1;
        for (int t = 0; t < (int)ntiles; t++) {
            unsigned e = rd16(map + t * 2), tile = e & 0x3FF, pal = (e >> 10) & 7;
            if (tile != (unsigned)t || (e & 0xE000) || (layers == 2 && pal == 0)) {
                if (bad++ < 10) fprintf(stderr, "frame %u: map entry %d = %04X\n", f, t, e);
                tile = t;
            }
            int tx = (t % TW) * 8, ty = (t / TW) * 8;
            for (int y = 0; y < 8; y++) for (int x = 0; x < 8; x++) {
                int mi = pix(chr4 + tile * 32, 4, x, y);
                int mc = mi ? (int)pal * 16 + mi : 0;                 /* transparent -> backdrop */
                int r = r5[mc], g = g5[mc], b = b5[mc];
                if (layers == 2 && !boxline[ty + y]) {
                    int si = pix(chr2 + t * 16, 2, x, y);             /* BG3 palette 0; 0 -> COLDATA black */
                    if (si) { r += r5[si]; g += g5[si]; b += b5[si]; }
                    r = r > 31 ? 31 : r; g = g > 31 ? 31 : g; b = b > 31 ? 31 : b;
                }
                uint8_t *o = out + ((ty + y) * W + tx + x) * 3;
                o[0] = (uint8_t)e8(r); o[1] = (uint8_t)e8(g); o[2] = (uint8_t)e8(b);
            }
        }
        if (src && fread(sbuf, 1, fbytes, src) == fbytes) {
            double se = 0;
            for (size_t i = 0; i < fbytes; i++) { double d = (double)out[i] - sbuf[i]; se += d * d; }
            double mse = se / (double)fbytes, p = mse <= 0 ? 99 : 10 * log10(255.0 * 255.0 / mse);
            msesum += mse; nsrc++; if (p < worst) worst = p;
        }
        for (int y = by0; y <= by1 && boxon; y++)      /* the box, after PSNR: (main + fixed black) / 2 */
            for (int x = bx0; x <= bx1; x++) {
                uint8_t *o = out + (y * W + x) * 3;
                for (int c = 0; c < 3; c++) o[c] = (uint8_t)e8((o[c] >> 3) >> 1);
            }
        if (subslot) {                          /* BG2 subtitles, drawn after PSNR */
            int any = 0;
            for (int y = 0; y < SUBH; y++) for (int x = 0; x < SUBW; x++) {
                int ci = pix(subc + ((y / 8) * (SUBW / 8) + x / 8) * 32, 4, x & 7, y & 7);
                if (!ci) continue;
                if (by1 >= by0 && (SUBY + y < by0 || SUBY + y > by1)) {   /* BG2 is on for the box's lines only */
                    if (bad++ < 10) fprintf(stderr, "frame %u: text outside its box's lines\n", f);
                    continue;
                }
                uint8_t *o = out + ((SUBY + y) * W + SUBX + x) * 3;
                o[0] = (uint8_t)e8(r5[ci]); o[1] = (uint8_t)e8(g5[ci]); o[2] = (uint8_t)e8(b5[ci]); any = 1;
            }
            nsubf += any;
        }
        if (rgb) fwrite(out, 1, fbytes, rgb);
        if ((int)f == ppmn) {
            FILE *pp = fopen(ppmp, "wb");
            if (pp) { fprintf(pp, "P6\n%d %u\n255\n", W, h); fwrite(out, 1, fbytes, pp); fclose(pp); }
            else perror(ppmp);
        }
    }
    if (rgb && rgb != stdout) fclose(rgb);
    if (rgb == stdout) fflush(stdout);
    if (pcm) fclose(pcm);
    if (src) fclose(src);
    fclose(in); free(abuf); free(vbuf);

    fprintf(log, "decoded %u frames%s\n", f, bad ? "" : ", file checks clean");
    if (subslot) fprintf(log, "subtitles: text in %u frames\n", nsubf);
    if (hasbox) fprintf(log, "box: in %u frames%s\n", nboxf, boxon ? "" : " (drawn off: --no-box)");
    if (nsrc) fprintf(log, "vs source: mean PSNR %.2f dB (mean-MSE), worst frame %.2f dB\n",
                      10 * log10(255.0 * 255.0 / (msesum / nsrc)), worst);
    if (bad) { fprintf(stderr, "%u problems\n", bad); return 1; }
    return 0;
}
