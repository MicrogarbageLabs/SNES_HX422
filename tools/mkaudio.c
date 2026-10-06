/* ============================================================
 *  mkaudio.c -- bake audio for the HX-422.
 *
 *  The cart reads raw signed 16-bit mono and nothing else: a voice reads a
 *  contiguous run of samples at addr + n*2, with no stride, no interleave
 *  and no header. So every format question is settled here, on a PC, and
 *  nothing on the cart parses anything.
 *
 *  It also enforces the constraints the hardware imposes, because
 *  discovering them on the cart is expensive: ring sizes are powers of two
 *  (the core wraps by mask), stereo is BLOCK-interleaved rather than
 *  sample-interleaved (each lane reads its own blocks, so a normal
 *  interleaved WAV cannot be played by two voices at all), and lengths are
 *  even (PSRAM is 16 bits wide).
 *
 *  Build:  gcc -Wall -Wextra -O2 -o mkaudio mkaudio.c -lm
 *
 *  Usage:
 *    mkaudio -o out.raw [-r 44100] [-b 4096] [-loop SAMPLE] in.wav
 *    mkaudio -o out.raw -tone 440,660 -secs 30 [-r 44100] [-b 4096]
 *
 *  A mono input gives a mono file. A stereo input, or two tone
 *  frequencies, gives block-interleaved stereo: a block of left, a block
 *  of right, repeating. The index line it prints is what the game passes
 *  to hx_music -- span and stride included, so the numbers never have to
 *  be worked out by hand.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

static int rd16(const unsigned char *p) { return p[0] | (p[1] << 8); }
static long rd32(const unsigned char *p) {
    return (long)p[0] | ((long)p[1] << 8) | ((long)p[2] << 16) | ((long)p[3] << 24);
}

/*  A deliberately small WAV reader: PCM 16-bit only, and it walks the
 *  chunks rather than assuming the data starts at byte 44, because plenty
 *  of encoders put a LIST chunk in front of it and the naive version then
 *  bakes metadata as audio.  */
static short *read_wav(const char *path, int *chans, long *rate, long *frames) {
    unsigned char hdr[12], ch[8];
    FILE *f = fopen(path, "rb");
    long n;
    short *d;
    int bits = 0;

    if (!f) { fprintf(stderr, "mkaudio: cannot open %s\n", path); return NULL; }
    if (fread(hdr, 1, 12, f) != 12 || memcmp(hdr, "RIFF", 4) || memcmp(hdr + 8, "WAVE", 4)) {
        fprintf(stderr, "mkaudio: %s is not a WAV\n", path); fclose(f); return NULL;
    }
    *chans = 0;
    for (;;) {
        if (fread(ch, 1, 8, f) != 8) {
            fprintf(stderr, "mkaudio: %s has no data chunk\n", path); fclose(f); return NULL;
        }
        n = rd32(ch + 4);
        if (!memcmp(ch, "fmt ", 4)) {
            unsigned char fmt[16];
            if (fread(fmt, 1, 16, f) != 16) { fclose(f); return NULL; }
            if (rd16(fmt) != 1) {
                fprintf(stderr, "mkaudio: %s is not PCM (format %d)\n", path, rd16(fmt));
                fclose(f); return NULL;
            }
            *chans = rd16(fmt + 2);
            *rate  = rd32(fmt + 4);
            bits   = rd16(fmt + 14);
            if (n > 16) fseek(f, n - 16, SEEK_CUR);
        } else if (!memcmp(ch, "data", 4)) {
            break;
        } else {
            fseek(f, n + (n & 1), SEEK_CUR);   /* chunks are word aligned */
        }
    }
    if (bits != 16) {
        fprintf(stderr, "mkaudio: %s is %d-bit; only 16 is supported\n", path, bits);
        fclose(f); return NULL;
    }
    *frames = n / (2 * *chans);
    d = malloc((size_t)n);
    if (!d || fread(d, 1, (size_t)n, f) != (size_t)n) {
        fprintf(stderr, "mkaudio: short read on %s\n", path);
        free(d); fclose(f); return NULL;
    }
    fclose(f);
    return d;
}

/*  Linear resampling. Good enough on purpose: the mixer interpolates again
 *  on playback, and a windowed-sinc pass here would be inaudible against
 *  that and against 16-bit output.  */
static short *resample(const short *in, long in_frames, int chans, int ch,
                       long from, long to, long *out_frames) {
    long i, n = (long)((double)in_frames * (double)to / (double)from);
    short *out = malloc((size_t)n * 2);
    if (!out) return NULL;
    for (i = 0; i < n; i++) {
        double sp = (double)i * (double)from / (double)to;
        long   s0 = (long)sp;
        double fr = sp - (double)s0;
        long   s1 = (s0 + 1 < in_frames) ? s0 + 1 : s0;
        double a = in[s0 * chans + ch], b = in[s1 * chans + ch];
        out[i] = (short)(a + (b - a) * fr);
    }
    *out_frames = n;
    return out;
}

int main(int argc, char **argv) {
    const char *out_path = NULL, *in_path = NULL;
    long rate = 44100, block = 4096, secs = 0, loop_sample = -1;
    double tone_l = 0, tone_r = 0;
    long split_at = 0; double split_hz = 0;
    int i, chans = 1;
    long frames = 0, in_rate = 0;
    short *left = NULL, *right = NULL;
    FILE *o;

    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-o") && i + 1 < argc)        out_path = argv[++i];
        else if (!strcmp(argv[i], "-r") && i + 1 < argc)   rate = atol(argv[++i]);
        else if (!strcmp(argv[i], "-b") && i + 1 < argc)   block = atol(argv[++i]);
        else if (!strcmp(argv[i], "-secs") && i + 1 < argc) secs = atol(argv[++i]);
        else if (!strcmp(argv[i], "-loop") && i + 1 < argc) loop_sample = atol(argv[++i]);
        else if (!strcmp(argv[i], "-split") && i + 1 < argc) {
            char *c = strchr(argv[++i], ',');
            split_at = atol(argv[i]);
            split_hz = c ? atof(c + 1) : 0;
        }
        else if (!strcmp(argv[i], "-tone") && i + 1 < argc) {
            char *c = strchr(argv[++i], ',');
            tone_l = atof(argv[i]);
            tone_r = c ? atof(c + 1) : 0;
        }
        else if (argv[i][0] != '-') in_path = argv[i];
        else { fprintf(stderr, "mkaudio: unknown option %s\n", argv[i]); return 1; }
    }
    if (!out_path || (!in_path && tone_l == 0)) {
        fprintf(stderr,
          "usage: mkaudio -o out.raw [-r rate] [-b block] [-loop sample] in.wav\n"
          "       mkaudio -o out.raw -tone L[,R] -secs N [-r rate] [-b block]\n"
          "       mkaudio -o out.raw -tone A -split N,B -secs S [-r rate]\n"
          "         mono: frequency A for the first N samples, then B --\n"
          "         an intro and a loop body that differ BY EAR\n");
        return 1;
    }
    if (block & 1) { fprintf(stderr, "mkaudio: block must be even\n"); return 1; }

    if (in_path) {
        short *raw = read_wav(in_path, &chans, &in_rate, &frames);
        if (!raw) return 1;
        if (chans > 2) { fprintf(stderr, "mkaudio: %d channels\n", chans); return 1; }
        left = resample(raw, frames, chans, 0, in_rate, rate, &frames);
        if (chans == 2) {
            long rf;
            right = resample(raw, frames * in_rate / rate, chans, 1, in_rate, rate, &rf);
        }
        free(raw);
        if (!left) return 1;
    } else {
        /*  A tone per lane, which makes a cart failure legible: two
         *  DIFFERENT frequencies mean a mis-split block sounds wrong rather
         *  than merely odd, and a lane aliased onto the other gives the
         *  same pitch in both ears instead of two.  */
        long n = rate * (secs ? secs : 10), k;
        frames = n;
        left = malloc((size_t)n * 2);
        if (!left) return 1;
        for (k = 0; k < n; k++)
            left[k] = (short)(12000.0 * sin(2.0 * 3.14159265358979 * tone_l * (double)k / (double)rate));

        /*  -split: one frequency for the first N samples, another after.
         *
         *  For testing hx_music_loop's intro-to-body handover, where the
         *  two halves have to be distinguishable BY EAR -- otherwise the
         *  test cannot tell a played intro from a skipped one, which is
         *  exactly the bug it exists to catch.
         *
         *  The phase restarts at the split rather than carrying through, so
         *  each half begins at zero. That matters more than it looks: the
         *  ASSET must be seam-clean, or a click in the file is
         *  indistinguishable from one the core introduced and the test
         *  proves nothing either way. For that, each half must also be a
         *  whole number of cycles -- use frequencies that divide the rate
         *  (441 and 630 both divide 44,100, at 100 and 70 samples a cycle)
         *  and lengths that are whole multiples of those. The warnings
         *  below fire when they are not, because that click would otherwise
         *  be blamed on hardware.  */
        if (split_hz > 0 && split_at > 0 && split_at < n) {
            const double spc_a = (double)rate / tone_l;
            const double spc_b = (double)rate / split_hz;
            if (fmod((double)split_at, spc_a) > 1e-9)
                fprintf(stderr, "mkaudio: WARNING intro of %ld samples is not a whole "
                                "number of %.4f-sample cycles; the join will click\n",
                        split_at, spc_a);
            if (fmod((double)(n - split_at), spc_b) > 1e-9)
                fprintf(stderr, "mkaudio: WARNING body of %ld samples is not a whole "
                                "number of %.4f-sample cycles; the loop will click\n",
                        n - split_at, spc_b);
            for (k = split_at; k < n; k++)
                left[k] = (short)(12000.0 * sin(2.0 * 3.14159265358979 * split_hz
                                                * (double)(k - split_at) / (double)rate));
            printf("mkaudio: split at %ld: %.1f Hz intro, %.1f Hz body of %ld samples\n",
                   split_at, tone_l, split_hz, n - split_at);
        }
        if (tone_r > 0) {
            right = malloc((size_t)n * 2);
            if (!right) return 1;
            for (k = 0; k < n; k++)
                right[k] = (short)(12000.0 * sin(2.0 * 3.14159265358979 * tone_r * (double)k / (double)rate));
            chans = 2;
        } else chans = 1;
    }

    o = fopen(out_path, "wb");
    if (!o) { fprintf(stderr, "mkaudio: cannot write %s\n", out_path); return 1; }

    if (chans == 1) {
        fwrite(left, 2, (size_t)frames, o);
    } else {
        /*  Block-interleaved: a block of left, a block of right. Each lane
         *  then reads only its own blocks, which is what lets two ordinary
         *  mono voices play a stereo file with no stereo support anywhere
         *  in the core or the arbiter.  */
        long bs = block / 2, at = 0;        /* block size in samples */
        while (at < frames) {
            long n = (frames - at < bs) ? frames - at : bs;
            fwrite(left + at,  2, (size_t)n, o);
            if (n < bs) {                   /* pad so the stride stays exact */
                static const short z[1] = { 0 };
                long pad;
                for (pad = n; pad < bs; pad++) fwrite(z, 2, 1, o);
            }
            fwrite(right + at, 2, (size_t)n, o);
            if (n < bs) {
                static const short z[1] = { 0 };
                long pad;
                for (pad = n; pad < bs; pad++) fwrite(z, 2, 1, o);
            }
            at += bs;
        }
    }
    fclose(o);

    printf("%s: %ld samples per lane, %ld Hz, %s\n",
           out_path, frames, rate, chans == 2 ? "block-interleaved stereo" : "mono");
    if (chans == 2) {
        printf("  hx_music lane 0:  data_off 0        span %ld  stride %ld\n", block, block * 2);
        printf("  hx_music lane 1:  data_off %ld  span %ld  stride %ld\n", block, block, block * 2);
        printf("  bytes per lane:   %ld\n", frames * 2);
    } else {
        printf("  hx_music:         data_off 0  span 0  stride 0  (contiguous)\n");
        printf("  bytes:            %ld\n", frames * 2);
    }
    if (loop_sample >= 0)
        printf("  loop_bytes:       %ld\n", loop_sample * 2);
    printf("  NOTE ring_samples must be a power of two; the core wraps by mask.\n");
    return 0;
}
