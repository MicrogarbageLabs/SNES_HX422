/* wav-rate.c -- resample a 16-bit PCM WAV to another rate, offline, for the HX-422's music ring: the
 * overworld's music is made at the DAC's rate (46,875 Hz), so the core plays it without converting.
 *
 *   wav-rate in.wav out.wav [rate=46875] [cutoff=21000] [taps=256]
 *
 * Mono or stereo, 16-bit PCM in, the same channels out. The filter is a Kaiser-windowed sinc, one set of taps
 * per output phase (the ratio in/out reduced: 44100 -> 46875 is 588 -> 625, so 625 phases), normalised to unity
 * gain at DC. The cutoff is in Hz (the input's band is 22050; the default leaves the top 1 kHz to the filter's
 * transition, so the band to 20 kHz is flat). Output is rounded to 16 bits and clipped, no dither.
 * A 'smpl' chunk's loops are carried over with their start and end frames scaled to the new rate (the end
 * frame stays the last one played), and its sample period is set to the new rate. Other chunks are dropped.
 *
 * Public domain (CC0). No warranty.
 *   gcc -O2 -o wav-rate wav-rate.c -lm
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdint.h>

static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static void put32(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }
static void put16(uint8_t *p, uint16_t v) { p[0] = v; p[1] = v >> 8; }

static double bessel_i0(double x) {
    double s = 1, t = 1;
    int k;
    for (k = 1; k < 200; k++) {
        t *= (x / (2 * k)) * (x / (2 * k));
        s += t;
        if (t < 1e-14 * s) break;
    }
    return s;
}
static long gcdl(long a, long b) { while (b) { long t = a % b; a = b; b = t; } return a; }

int main(int argc, char **argv) {
    FILE *f;
    uint8_t *buf, *data = NULL, *smpl = NULL, *out;
    long fsz, rate_in, rate_out = 46875, cutoff = 21000, taps = 256, ch, bits, nin, nout, i, j, m, g, L, M, H, pl, nb;
    double beta = 10.0, *h, *x, *y;
    uint32_t dlen = 0, slen = 0, pos = 12, fmtlen = 0;
    const uint8_t *fmt = NULL;
    if (argc < 3) { fprintf(stderr, "wav-rate in.wav out.wav [rate=46875] [cutoff=21000] [taps=256]\n"); return 2; }
    if (argc > 3) rate_out = atol(argv[3]);
    if (argc > 4) cutoff = atol(argv[4]);
    if (argc > 5) taps = atol(argv[5]);
    if (taps < 8 || taps > 2048 || (taps & 1)) { fprintf(stderr, "taps: an even number, 8 to 2048\n"); return 2; }
    f = fopen(argv[1], "rb");
    if (!f) { fprintf(stderr, "wav-rate: %s: can't read\n", argv[1]); return 1; }
    fseek(f, 0, SEEK_END); fsz = ftell(f); fseek(f, 0, SEEK_SET);
    buf = malloc(fsz);
    if (fread(buf, 1, fsz, f) != (size_t)fsz) { fprintf(stderr, "wav-rate: %s: short read\n", argv[1]); return 1; }
    fclose(f);
    if (fsz < 12 || memcmp(buf, "RIFF", 4) || memcmp(buf + 8, "WAVE", 4)) { fprintf(stderr, "wav-rate: %s: not a WAV\n", argv[1]); return 1; }
    while (pos + 8 <= (uint32_t)fsz) {
        uint32_t len = le32(buf + pos + 4);
        if (!memcmp(buf + pos, "fmt ", 4)) { fmt = buf + pos + 8; fmtlen = len; }
        if (!memcmp(buf + pos, "data", 4)) { data = buf + pos + 8; dlen = len; }
        if (!memcmp(buf + pos, "smpl", 4)) { smpl = buf + pos + 8; slen = len; }
        pos += 8 + len + (len & 1);
    }
    if (!fmt || !data || fmtlen < 16) { fprintf(stderr, "wav-rate: %s: no fmt or data chunk\n", argv[1]); return 1; }
    if (le16(fmt) != 1 && le16(fmt) != 0xFFFE) { fprintf(stderr, "wav-rate: %s: not PCM\n", argv[1]); return 1; }
    ch = le16(fmt + 2); rate_in = le32(fmt + 4); bits = le16(fmt + 14);
    if (bits != 16 || (ch != 1 && ch != 2)) { fprintf(stderr, "wav-rate: %s: 16-bit mono or stereo only\n", argv[1]); return 1; }
    if (dlen > (uint32_t)(fsz - (data - buf))) dlen = (uint32_t)(fsz - (data - buf));
    nin = dlen / (2 * ch);
    g = gcdl(rate_in, rate_out); L = rate_out / g; M = rate_in / g;
    H = taps / 2;
    nout = (nin * L) / M + 1;

    /* the filter: one row of taps per phase, the input frames i0 - H + 1 .. i0 + H, the phase p/L past i0 */
    h = malloc(sizeof(double) * L * taps);
    {
        double fc = (double)cutoff / rate_in * 2.0;     /* cutoff as a fraction of the input's Nyquist, x2 */
        double ib = bessel_i0(beta);
        for (pl = 0; pl < L; pl++) {
            double sum = 0;
            for (j = 0; j < taps; j++) {
                double d = (double)(j - H + 1) - (double)pl / L;     /* input frame - the output's place */
                double r = d / H, w, s;
                if (fabs(r) >= 1) { w = 0; } else { w = bessel_i0(beta * sqrt(1 - r * r)) / ib; }
                s = fabs(fc * d) < 1e-12 ? 1.0 : sin(M_PI * fc * d) / (M_PI * fc * d);
                h[pl * taps + j] = fc * s * w;
                sum += h[pl * taps + j];
            }
            for (j = 0; j < taps; j++) h[pl * taps + j] /= sum;
        }
    }
    x = malloc(sizeof(double) * nin * ch);
    for (i = 0; i < nin * ch; i++) x[i] = (int16_t)le16(data + 2 * i);
    y = malloc(sizeof(double) * nout * ch);

    for (m = 0; m < nout; m++) {
        long num = m * M, i0 = num / L;
        long pp = num % L;
        const double *hp = h + pp * taps;
        long c;
        for (c = 0; c < ch; c++) {
            double acc = 0;
            for (j = 0; j < taps; j++) {
                long k = i0 - H + 1 + j;
                if (k >= 0 && k < nin) acc += hp[j] * x[k * ch + c];
            }
            y[m * ch + c] = acc;
        }
    }

    /* the output: fmt, smpl (loops rescaled), data */
    nb = nout * 2 * ch;
    {
        int have_smpl = smpl && slen >= 36;
        long total = 12 + 8 + 16 + (have_smpl ? 8 + 36 + 24 * (long)le32(smpl + 28) : 0) + 8 + nb + (nb & 1);
        FILE *o;
        out = malloc(total);
        memcpy(out, "RIFF", 4); put32(out + 4, total - 8); memcpy(out + 8, "WAVE", 4);
        memcpy(out + 12, "fmt ", 4); put32(out + 16, 16);
        put16(out + 20, 1); put16(out + 22, ch); put32(out + 24, rate_out);
        put32(out + 28, rate_out * ch * 2); put16(out + 32, ch * 2); put16(out + 34, 16);
        pos = 36;
        if (have_smpl) {
            uint32_t nl = le32(smpl + 28), k2;
            long sl = 36 + 24 * (long)nl;
            memcpy(out + pos, "smpl", 4); put32(out + pos + 4, (uint32_t)sl);
            memcpy(out + pos + 8, smpl, 36);
            put32(out + pos + 8 + 8, (uint32_t)(1000000000.0 / rate_out + 0.5));           /* dwSamplePeriod, ns */
            for (k2 = 0; k2 < nl && 36 + 24 * (k2 + 1) <= slen; k2++) {
                const uint8_t *lp = smpl + 36 + 24 * k2;
                uint8_t *op = out + pos + 8 + 36 + 24 * k2;
                uint32_t st = le32(lp + 8), en = le32(lp + 12);
                memcpy(op, lp, 24);
                put32(op + 8, (uint32_t)(((long long)st * rate_out + rate_in / 2) / rate_in));
                put32(op + 12, (uint32_t)((((long long)en + 1) * rate_out + rate_in / 2) / rate_in - 1));
            }
            pos += 8 + sl + (sl & 1);
        }
        memcpy(out + pos, "data", 4); put32(out + pos + 4, nb);
        for (i = 0; i < nout * ch; i++) {
            double v = floor(y[i] + 0.5);
            int16_t s16 = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
            put16(out + pos + 8 + 2 * i, (uint16_t)s16);
        }
        o = fopen(argv[2], "wb");
        if (!o) { fprintf(stderr, "wav-rate: %s: can't write\n", argv[2]); return 1; }
        fwrite(out, 1, total, o);
        fclose(o);
        fprintf(stderr, "wav-rate: %s (%ld Hz, %ld frames, %ld ch) -> %s (%ld Hz, %ld frames): %ld/%ld phases, %d taps, cutoff %ld Hz\n",
                argv[1], rate_in, nin, ch, argv[2], rate_out, nout, L, M, (int)taps, cutoff);
    }
    free(out); free(y); free(x); free(h); free(buf);
    return 0;
}
