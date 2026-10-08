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
 *      {byte+1, byte}, 8-bit is {byte, $00}, both signed. Shift it in at p3;
 *      nf++.
 *    if not loop and nf >= len + 3: the voice has ended -- inactive, no mix.
 *    t = frac >> 8; wa = ROM[t], wb = (t == 0) ? 0 : ROM[256 - t]
 *    v = (p0*wa.w0 + p1*wa.w1 + p2*wb.w1 + p3*wb.w0) >> 14
 *    mixL += (v * gl) >> 8;  mixR += (v * gr) >> 8   (24 bits; 16 voices at
 *    full scale and gain 511 reach ~1.3 M, so no saturation is needed here)
 *  Then: master steps by 1 toward its target; out = sat16((sat18(mix) *
 *  master) >> 8). Keyon/keyoff masks written during a pass apply to the next.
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
    return (int16_t)(sram[a] << 8);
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
        int loop = (c[0] >> 26) & 1;
        uint32_t frac = c[8] & 0xFFFF, nf = c[9] & 0xFFFFF;
        int16_t p[4] = { (int16_t)c[10], (int16_t)(c[10] >> 16), (int16_t)c[11], (int16_t)(c[11] >> 16) };
        if (keyon) {
            active |= 1u << v;
            frac = 0; nf = 0; memset(p, 0, sizeof p);
            n = 3;
        } else {
            frac += step & 0xFFFF;
            n = (int)(step >> 16) + (int)(frac >> 16);
            frac &= 0xFFFF;
        }
        for (int k = 0; k < n; k++) {
            if (loop && nf >= len) nf = ls;
            p[0] = p[1]; p[1] = p[2]; p[2] = p[3];
            p[3] = fetch(c, nf);
            nf = (nf + 1) & 0xFFFFF;
        }
        if (!loop && nf >= len + 3) { active &= ~(1u << v); continue; }
        int t = frac >> 8;
        int64_t w0a = rom_w0[t], w1a = rom_w1[t];
        int64_t w0b = t ? rom_w0[256 - t] : 0, w1b = t ? rom_w1[256 - t] : 0;
        int64_t acc = p[0] * w0a + p[1] * w1a + p[2] * w1b + p[3] * w0b;
        int64_t vv = acc >> 14;
        int64_t gl = c[4] & 0x1FF, gr = (c[4] >> 16) & 0x1FF;
        mixl += (vv * gl) >> 8;
        mixr += (vv * gr) >> 8;
        c[8] = frac;
        c[9] = nf;
        c[10] = (uint16_t)p[0] | ((uint32_t)(uint16_t)p[1] << 16);
        c[11] = (uint16_t)p[2] | ((uint32_t)(uint16_t)p[3] << 16);
    }
    if (master < master_tgt) master++;
    else if (master > master_tgt) master--;
    *outl = (int16_t)sat((sat(mixl, 18) * master) >> 8, 16);
    *outr = (int16_t)sat((sat(mixr, 18) * master) >> 8, 16);
}

/* ---- scenes: register writes at frame boundaries --------------------------
 * Every write here goes through the same register file the 65816 uses, and
 * cmds.txt replays them into the RTL at the same frame. */
static FILE *cmds;
static int cur_frame;

static void reg(int a, int d) {
    fprintf(cmds, "%d %02X %02X\n", cur_frame, a, d & 0xFF);
    switch (a) {                      /* the model's side of the same write */
    case 0xA: master_tgt = (master_tgt & 0x100) | (d & 0xFF); break;
    case 0xB: master_tgt = (master_tgt & 0xFF) | ((d & 1) << 8); break;
    default: break;
    }
}
static int lat_on, lat_off;
static void keyon(uint16_t m) {
    reg(0x5, m & 0xFF); lat_on = m & 0xFF;
    fprintf(cmds, "%d %02X %02X\n", cur_frame, 0x6, (m >> 8) & 0xFF);
    pend_on |= m;
}
static void keyoff(uint16_t m) {
    reg(0x7, m & 0xFF); lat_off = m & 0xFF;
    fprintf(cmds, "%d %02X %02X\n", cur_frame, 0x8, (m >> 8) & 0xFF);
    pend_off |= m;
}
static void cfgw(int v, int w, uint32_t val) {
    fprintf(cmds, "%d %02X %02X\n", cur_frame, 0x0, (v << 4) | w);
    fprintf(cmds, "%d %02X %02X\n", cur_frame, 0x1, val & 0xFF);
    fprintf(cmds, "%d %02X %02X\n", cur_frame, 0x2, (val >> 8) & 0xFF);
    fprintf(cmds, "%d %02X %02X\n", cur_frame, 0x3, (val >> 16) & 0xFF);
    fprintf(cmds, "%d %02X %02X\n", cur_frame, 0x4, (val >> 24) & 0xFF);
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

static void fill_audio(void) {
    /* $00000: 16-bit sine-ish ramp table; $08000: 8-bit noise-ish;
     * $10000: 16-bit stereo interleaved; the rest pseudo-random */
    for (int i = 0; i < SCENE_SPAN; i++) sram[i] = (uint8_t)rnd();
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
    /* the extremes, so saturation and the interpolator's overshoot get exercised */
    for (int i = 0; i < 64; i++) {
        int16_t s = (i & 1) ? 32767 : -32768;
        sram[0x18000 + 2 * i] = (uint8_t)s; sram[0x18000 + 2 * i + 1] = (uint8_t)(s >> 8);
    }
}

static void scene_writes(int scene, int f) {
    cur_frame = f;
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
    int frames = (scene == 1) ? 200 : 420;
    char p[512];
    fill_audio();
    write_sram_hex(dir);
    snprintf(p, sizeof p, "%s/cmds.txt", dir);  cmds = fopen(p, "w");
    snprintf(p, sizeof p, "%s/expected.txt", dir);
    FILE *exp = fopen(p, "w");
    for (int f = 0; f < frames; f++) {
        int16_t l, r;
        scene_writes(scene, f);
        pass(&l, &r);
        fprintf(exp, "%d %04X %04X\n", f, (uint16_t)l, (uint16_t)r);
    }
    fclose(cmds); fclose(exp);
    (void)lat_on; (void)lat_off;
    return 0;
}
