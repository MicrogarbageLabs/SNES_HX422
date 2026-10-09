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
 *  STREAM voices (G3): W0 bit 27 stream, bit 28 lane (0/1); W0 base is the
 *  resident HEAD and W1 its length in frames; W5 = ring base[18:0], W6 =
 *  ring size in frames[18:0], ANY size (lean-audio rev 0.29; it was a power
 *  of two). Frame i comes from the head while i < head_len and the head has
 *  not been left (W8 bit 16, "past head", set the first time it is), else
 *  from ring_base + (rp << sh), where rp (W12, state) is the voice's ring
 *  position: 0 at keyon, +1 after each frame read from the ring, back to 0
 *  at the ring's size. So the ring's slot 0 holds the first frame after the
 *  head (frame 0 for a stream with no head), and the ARM writes frame i at
 *  slot (i - head_len) mod size. The ring is guarded by the lane's write
 *  index wr (20-bit, published by the ARM or the 65816): d = (wr - i) mod
 *  2^20; d == 0 or d > ring size is an UNDERRUN: shift in 0, do NOT advance
 *  i or rp (the voice holds its place), count it (8-bit, saturating, per
 *  lane). Streams never end and never loop: the ARM
 *  writes the loop into the ring. Each lane's read index rd is the stored i
 *  of the last stream voice on that lane.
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
static uint32_t lane_wr[2], lane_rd[2], lane_wlat[2];
static int lane_under[2];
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

/* a stream fetch: the head, else the guarded ring. Returns 0 on underrun. */
static int fetch_stream(uint32_t *c, uint32_t *nf, int *ph, uint32_t *rp, int16_t *smp) {
    uint32_t head_len = c[1] & 0x7FFFF;
    int w16 = (c[0] >> 24) & 1, st2 = (c[0] >> 25) & 1, lane = (c[0] >> 28) & 1;
    if (!*ph && *nf < head_len) { *smp = fetch(c, *nf); return 1; }
    *ph = 1;
    uint32_t ring = c[6] & 0x7FFFF;
    uint32_t d = (lane_wr[lane] - *nf) & 0xFFFFF;
    if (d == 0 || d > ring) {
        if (lane_under[lane] < 255) lane_under[lane]++;
        *smp = 0;
        return 0;
    }
    uint32_t a = ((c[5] & 0x7FFFF) + (*rp << (w16 + st2))) & 0x7FFFF;
    *smp = w16 ? (int16_t)(sram[a] | (sram[(a + 1) & 0x7FFFF] << 8)) : (int16_t)(sram[a] << 8);
    *rp = (*rp + 1 == ring) ? 0 : ((*rp + 1) & 0x7FFFF);
    return 1;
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
        int loop = (c[0] >> 26) & 1, stream = (c[0] >> 27) & 1;
        uint32_t frac = c[8] & 0xFFFF, nf = c[9] & 0xFFFFF;
        int ph = (c[8] >> 16) & 1;
        uint32_t rp = c[12] & 0x7FFFF;
        int16_t p[4] = { (int16_t)c[10], (int16_t)(c[10] >> 16), (int16_t)c[11], (int16_t)(c[11] >> 16) };
        if (keyon) {
            active |= 1u << v;
            frac = 0; nf = 0; ph = 0; rp = 0; memset(p, 0, sizeof p);
            n = 3;
        } else {
            frac += step & 0xFFFF;
            n = (int)(step >> 16) + (int)(frac >> 16);
            frac &= 0xFFFF;
        }
        for (int k = 0; k < n; k++) {
            int16_t smp;
            p[0] = p[1]; p[1] = p[2]; p[2] = p[3];
            if (stream) {
                if (fetch_stream(c, &nf, &ph, &rp, &smp)) nf = (nf + 1) & 0xFFFFF;
                p[3] = smp;
                continue;
            }
            if (loop && nf >= len) nf = ls;
            p[3] = fetch(c, nf);
            nf = (nf + 1) & 0xFFFFF;
        }
        if (!stream && !loop && nf >= len + 3) { active &= ~(1u << v); continue; }
        int t = frac >> 8;
        int64_t w0a = rom_w0[t], w1a = rom_w1[t];
        int64_t w0b = t ? rom_w0[256 - t] : 0, w1b = t ? rom_w1[256 - t] : 0;
        int64_t acc = p[0] * w0a + p[1] * w1a + p[2] * w1b + p[3] * w0b;
        int64_t vv = acc >> 14;
        int64_t gl = c[4] & 0x1FF, gr = (c[4] >> 16) & 0x1FF;
        mixl += (vv * gl) >> 8;
        mixr += (vv * gr) >> 8;
        c[8] = frac | ((uint32_t)ph << 16);
        c[9] = nf;
        c[12] = rp;
        if (stream) lane_rd[(c[0] >> 28) & 1] = nf;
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
    fprintf(cmds, "%d W %02X %02X\n", cur_frame, a, d & 0xFF);
    switch (a) {                      /* the model's side of the same write */
    case 0x10: case 0x18: lane_wlat[(a >> 3) & 1] = (lane_wlat[(a >> 3) & 1] & 0xFF00) | (d & 0xFF); break;
    case 0x11: case 0x19: lane_wlat[(a >> 3) & 1] = (lane_wlat[(a >> 3) & 1] & 0x00FF) | ((d & 0xFF) << 8); break;
    case 0x12: case 0x1A: lane_wr[(a >> 3) & 1] = (lane_wlat[(a >> 3) & 1] & 0xFFFF) | ((uint32_t)(d & 0xF) << 16); break;
    case 0xA: master_tgt = (master_tgt & 0x100) | (d & 0xFF); break;
    case 0xB: master_tgt = (master_tgt & 0xFF) | ((d & 1) << 8); break;
    default: break;
    }
}
static int lat_on, lat_off;
static void keyon(uint16_t m) {
    reg(0x5, m & 0xFF); lat_on = m & 0xFF;
    fprintf(cmds, "%d W %02X %02X\n", cur_frame, 0x6, (m >> 8) & 0xFF);
    pend_on |= m;
}
static void keyoff(uint16_t m) {
    reg(0x7, m & 0xFF); lat_off = m & 0xFF;
    fprintf(cmds, "%d W %02X %02X\n", cur_frame, 0x8, (m >> 8) & 0xFF);
    pend_off |= m;
}
static void cfgw(int v, int w, uint32_t val) {
    fprintf(cmds, "%d W %02X %02X\n", cur_frame, 0x0, (v << 4) | w);
    fprintf(cmds, "%d W %02X %02X\n", cur_frame, 0x1, val & 0xFF);
    fprintf(cmds, "%d W %02X %02X\n", cur_frame, 0x2, (val >> 8) & 0xFF);
    fprintf(cmds, "%d W %02X %02X\n", cur_frame, 0x3, (val >> 16) & 0xFF);
    fprintf(cmds, "%d W %02X %02X\n", cur_frame, 0x4, (val >> 24) & 0xFF);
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
    /* scene 3: lane 0's file at $16000, 800 stereo frames: a 220 Hz sine left,
     * a sawtooth right. Its first 300 frames are also the resident head at
     * $15000. Lane 1's file is the sine table at $00000. Rings: lane 0 at
     * $14000 (500 frames), lane 1 at $1C000 (300 frames) -- not powers of
     * two, so the wrap at the ring's size is exercised. */
    for (int i = 0; i < 800; i++) {
        int16_t l = (int16_t)(sin(i * 2 * M_PI / 213.0) * 22000);
        int16_t r = (int16_t)((i % 61) * 900 - 27000);
        sram[0x16000 + 4 * i] = (uint8_t)l; sram[0x16000 + 4 * i + 1] = (uint8_t)(l >> 8);
        sram[0x16000 + 4 * i + 2] = (uint8_t)r; sram[0x16000 + 4 * i + 3] = (uint8_t)(r >> 8);
    }
    memcpy(&sram[0x15000], &sram[0x16000], 300 * 4);
    memset(&sram[0x14000], 0xA5, 512 * 4);           /* stale ring: must never be heard */
    memset(&sram[0x1C000], 0x5A, 1024 * 2);
    /* the extremes, so saturation and the interpolator's overshoot get exercised */
    for (int i = 0; i < 64; i++) {
        int16_t s = (i & 1) ? 32767 : -32768;
        sram[0x18000 + 2 * i] = (uint8_t)s; sram[0x18000 + 2 * i + 1] = (uint8_t)(s >> 8);
    }
}

/* ---- scene 3's ARM: what the firmware's stream service does, frame by frame.
 * It reads the lane's rd, and while a chunk fits it copies file frames into
 * the ring at slot (wr - start) mod size, wrapping at the file's end to its
 * loop point,
 * then publishes the new wr: lane 0 through the 65816's registers, lane 1
 * through the MCU port, so both paths are covered. */
struct lane_arm { int open, stalled; uint32_t file, frames, loop, fb, ring_base, ring, wr, fpos, chunk, start; };
static struct lane_arm arm[2];

static void blkcopy(uint32_t src, uint32_t dst, uint32_t len) {
    fprintf(cmds, "%d C %05X %05X %X\n", cur_frame, src, dst, len);
    memmove(&sram[dst], &sram[src], len);
}

static void publish(int lane, uint32_t wr) {
    if (lane == 0) {
        reg(0x10, wr & 0xFF); reg(0x11, (wr >> 8) & 0xFF); reg(0x12, (wr >> 16) & 0xF);
    } else {
        fprintf(cmds, "%d M %X %05X\n", cur_frame, lane, wr & 0xFFFFF);
        lane_wr[lane] = wr & 0xFFFFF;
    }
}

static void arm_service(void) {
    for (int ln = 0; ln < 2; ln++) {
        struct lane_arm *a = &arm[ln];
        if (!a->open || a->stalled) continue;
        uint32_t ring = a->ring;
        for (;;) {
            uint32_t used = (a->wr - lane_rd[ln]) & 0xFFFFF;
            if (ring - used < a->chunk) break;
            uint32_t left = a->chunk;
            while (left) {
                uint32_t slot = ((a->wr - a->start) & 0xFFFFF) % ring;
                uint32_t n = left;
                if (n > ring - slot) n = ring - slot;          /* split at the ring's end */
                if (n > a->frames - a->fpos) n = a->frames - a->fpos;   /* and at the file's */
                blkcopy(a->file + a->fpos * a->fb, a->ring_base + slot * a->fb, n * a->fb);
                a->wr = (a->wr + n) & 0xFFFFF;
                a->fpos += n;
                if (a->fpos == a->frames) a->fpos = a->loop;   /* the seam */
                left -= n;
            }
            publish(ln, a->wr);
        }
    }
}

static void scene_writes(int scene, int f) {
    cur_frame = f;
    if (scene == 3) {
        if (f == 0) {
            reg(0xA, 0x00); reg(0xB, 0x01);
            /* lane 0: stereo pair, head 300 frames at $15000, ring $14000 (500) */
            arm[0] = (struct lane_arm){ 1, 0, 0x16000, 800, 500, 4, 0x14000, 500, 300, 300, 128, 300 };
            arm[1] = (struct lane_arm){ 1, 0, 0x00000, 200, 50, 2, 0x1C000, 300, 0, 0, 100, 0 };
            publish(0, 300);                                /* the head is "written" */
            publish(1, 0);
            voice(0, 0x15000, 1, 1, 0, 300, 0, 0x30000, 150, 0);
            cfgw(0, 0, 0x15000 | (1u << 24) | (1u << 25) | (1u << 27));
            cfgw(0, 5, 0x14000); cfgw(0, 6, 500);
            voice(1, 0x15002, 1, 1, 0, 300, 0, 0x30000, 0, 150);
            cfgw(1, 0, 0x15002 | (1u << 24) | (1u << 25) | (1u << 27));
            cfgw(1, 5, 0x14002); cfgw(1, 6, 500);
            /* lane 1: mono, no head (a prepared stream), 0.75x */
            voice(2, 0x00000, 1, 0, 0, 0, 0, 0x0C000, 110, 110);
            cfgw(2, 0, 0x00000 | (1u << 24) | (1u << 27) | (1u << 28));
            cfgw(2, 5, 0x1C000); cfgw(2, 6, 300);
            cfgw(2, 12, 123);                               /* stale ring position: keyon must clear it */
            keyon(0x0003);
        }
        if (f == 6) keyon(0x0004);
        if (f == 150) arm[0].stalled = 1;                  /* the card stalls ... */
        if (f == 330) arm[0].stalled = 0;                  /* ... and comes back */
        arm_service();
        return;
    }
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
    fprintf(exp, "X %02X %02X %05X %05X %X\n", lane_under[0], lane_under[1], lane_rd[0], lane_rd[1],
            (unsigned)((cfg[0][8] >> 16) & 1));
    fclose(cmds); fclose(exp);
    (void)lat_on; (void)lat_off;
    return 0;
}
