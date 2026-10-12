/* ============================================================
 *  hx422_fmvsync.c — a synthetic FMV2 clip for testing the HX-422 player:
 *  240x200, 20 fps, 44.1 kHz stereo, in the HX-421 encoder's format, so
 *  hx422_fmvpack takes it like any encoded movie.
 *
 *  What's in each frame n:
 *    - the frame number, four big decimal digits, top left: a dropped or
 *      repeated frame shows as a skip or a stall in the count;
 *    - a bar that moves 4 pixels a frame across the full height, through
 *      all three of the player's thirds: a torn flip or a third from the
 *      wrong frame shows as a step in it;
 *    - each tile row uses the next of the 8 palettes (the bar changes
 *      colour every 8 lines): wrong map high bytes show as wrong colours;
 *    - on every 20th frame (once a second) the whole picture flashes white
 *      and both channels beep (1 kHz, the frame's 50 ms): the flash and the
 *      beep land together when the sound is the clock.
 *
 *  Build: gcc -std=c11 -Wall -O2 tools/hx422_fmvsync.c -o build/hx422_fmvsync.exe
 *  Usage: hx422_fmvsync <out.fmv> [frames]      (default 600: 30 s)
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>

#define PI 3.14159265358979323846

#define W      240
#define H      200
#define FPS    20
#define RATE   44100
#define TW     (W / 8)
#define TH     (H / 8)
#define NT     (TW * TH)                      /* 750 */
#define ABYTES (RATE / FPS * 4)               /* 8,820 */

static const uint8_t font[10][7] = {          /* 5x7 digits, bit 4 = left */
    {14,17,19,21,25,17,14}, {4,12,4,4,4,4,14}, {14,17,1,2,4,8,31}, {31,2,4,2,1,17,14},
    {2,6,10,18,31,2,2}, {31,16,30,1,1,17,14}, {6,8,16,30,17,17,14}, {31,1,2,4,8,8,8},
    {14,17,17,14,17,17,14}, {14,17,17,15,1,2,12},
};

static void w16(FILE *o, unsigned v) { fputc(v & 255, o); fputc((v >> 8) & 255, o); }
static void w32(FILE *o, uint32_t v) { w16(o, v & 0xFFFF); w16(o, v >> 16); }
static uint16_t bgr(int r, int g, int b) { return (uint16_t)((r >> 3) | ((g >> 3) << 5) | ((b >> 3) << 10)); }

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: hx422_fmvsync <out.fmv> [frames]\n"); return 2; }
    unsigned nframes = argc > 2 ? (unsigned)atoi(argv[2]) : 600;
    FILE *o = fopen(argv[1], "wb");
    if (!o) { perror(argv[1]); return 1; }

    fwrite("FMV2", 1, 4, o);
    w16(o, W); w16(o, H); w16(o, FPS); w16(o, 2);
    w32(o, nframes); w32(o, RATE); w16(o, 16); w16(o, 0);
    w32(o, ABYTES); w32(o, 0);

    static uint8_t pix[H][W];
    static uint8_t audio[ABYTES];
    static const int hue[8][3] = { {255,64,64}, {255,160,0}, {240,240,0}, {64,255,64},
                                   {0,224,224}, {64,96,255}, {200,64,255}, {255,96,192} };
    for (unsigned n = 0; n < nframes; n++) {
        int flash = (n % FPS) == 0;

        /* audio first: a 1 kHz beep on the flash frames, silence otherwise */
        for (int i = 0; i < RATE / FPS; i++) {
            int16_t s = 0;
            if (flash) {
                double env = 1.0;
                if (i < 100) env = i / 100.0;
                if (i > RATE / FPS - 100) env = (RATE / FPS - i) / 100.0;
                s = (int16_t)(12000 * env * sin(2 * PI * 1000.0 * i / RATE));
            }
            audio[i * 4 + 0] = (uint8_t)s; audio[i * 4 + 1] = (uint8_t)(s >> 8);
            audio[i * 4 + 2] = (uint8_t)s; audio[i * 4 + 3] = (uint8_t)(s >> 8);
        }
        fwrite(audio, 1, ABYTES, o);

        /* picture: 0 background, 1 digits, 2 the bar */
        memset(pix, 0, sizeof pix);
        int bx = (int)(n * 4) % W;
        for (int y = 0; y < H; y++)
            for (int x = bx; x < bx + 8 && x < W; x++) pix[y][x] = 2;
        unsigned v = n;
        for (int d = 3; d >= 0; d--, v /= 10)
            for (int r = 0; r < 7; r++)
                for (int c = 0; c < 5; c++)
                    if (font[v % 10][r] & (16 >> c))
                        for (int yy = 0; yy < 4; yy++)
                            for (int xx = 0; xx < 4; xx++)
                                pix[8 + r * 4 + yy][8 + d * 24 + c * 4 + xx] = 1;

        /* CGRAM: 8 palettes of 16, the bar's hue per palette */
        uint16_t cg[128] = {0};
        for (int p = 0; p < 8; p++) {
            cg[p * 16 + 0] = flash ? bgr(255, 255, 255) : bgr(40, 40, 48);
            cg[p * 16 + 1] = flash ? bgr(0, 0, 0) : bgr(255, 255, 255);
            cg[p * 16 + 2] = bgr(hue[p][0], hue[p][1], hue[p][2]);
        }
        for (int i = 0; i < 128; i++) w16(o, cg[i]);

        /* tilemap: tile t at t, palette = tile row mod 8 */
        for (int t = 0; t < NT; t++) w16(o, (unsigned)t | ((unsigned)((t / TW) % 8) << 10));

        /* CHR: 4bpp planar */
        for (int t = 0; t < NT; t++) {
            uint8_t tile[32] = {0};
            int tx = (t % TW) * 8, ty = (t / TW) * 8;
            for (int r = 0; r < 8; r++)
                for (int c = 0; c < 8; c++) {
                    int px = pix[ty + r][tx + c], bit = 0x80 >> c;
                    if (px & 1) tile[r * 2] |= bit;
                    if (px & 2) tile[r * 2 + 1] |= bit;
                    if (px & 4) tile[16 + r * 2] |= bit;
                    if (px & 8) tile[16 + r * 2 + 1] |= bit;
                }
            fwrite(tile, 1, 32, o);
        }
    }
    fclose(o);
    printf("hx422_fmvsync: %u frames (%.1f s), flash + beep every %d\n", nframes, nframes / (double)FPS, FPS);
    return 0;
}
