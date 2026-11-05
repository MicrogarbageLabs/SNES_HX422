/* ============================================================
 *  hx422_g2b -- sound effects straight from WAV files (core rev 0.30+,
 *  firmware 20261009161320+): IMA ADPCM and 8-bit PCM.
 *
 *  Each file is asked about with WAVINFO (op 13: data chunk, format, rate,
 *  block align, sample count) and its data chunk is copied onto the second
 *  bus with LOAD2's buffered mode -- nothing about a file is aligned or
 *  repacked. The files are laid end to end from $2D000 (the default
 *  layout's SFX bank) using only the sizes WAVINFO reports: the arena is
 *  the game's bookkeeping, and it never reads the memory.
 *
 *    A       g2bone.wav: IMA 22 kHz one-shot, a falling arpeggio  (voice 0)
 *    B       g2bloop.wav on/off: IMA 22 kHz; a pluck, then a steady tone
 *            that loops from frame 3,333, the middle of a block. The seam
 *            must be SILENT: a click or a burst there means the decoder's
 *            loop-start state was not restored                     (voice 1)
 *    L / R   hold: bend the loop down / up
 *    X       g2b8k.wav: IMA 8 kHz zap                             (voice 2)
 *    Y       g2bpcm8.wav: 8-bit unsigned PCM, 11 kHz blip         (voice 3)
 *    SELECT  twelve g2bone.wavs at once, twelve pitches: the mixer's
 *            worst ADPCM load                                     (4-15)
 *
 *  Rows 5-8, one per file: ST (WAVINFO's status, then LOAD2's), FMT (01 PCM,
 *  11 IMA), RATE, BA (block align), N (samples), AT (where it went).
 *  Below: PASS / PEAK clocks of 2,048, OVERRUNS (must stay 00), ACTIVE, and
 *  the loop voice's sample index and place in its block.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "hx422_int.h"
#include "build_id.h"

#define REG_INIDISP   (*(volatile u8 *)0x002100)
#define SR2_LEN       (*(volatile u8 *)0x003C72)

#define MX_VA         (*(volatile u8 *)0x003C90)
#define MX_D0         (*(volatile u8 *)0x003C91)
#define MX_D1         (*(volatile u8 *)0x003C92)
#define MX_D2         (*(volatile u8 *)0x003C93)
#define MX_D3         (*(volatile u8 *)0x003C94)
#define MX_ON_LO      (*(volatile u8 *)0x003C95)
#define MX_ON_HI      (*(volatile u8 *)0x003C96)
#define MX_OFF_LO     (*(volatile u8 *)0x003C97)
#define MX_OFF_HI     (*(volatile u8 *)0x003C98)
#define MX_CTRL       (*(volatile u8 *)0x003C99)
#define MX_MASTER_LO  (*(volatile u8 *)0x003C9A)
#define MX_MASTER_HI  (*(volatile u8 *)0x003C9B)
#define MX_OVERRUNS   (*(volatile u8 *)0x003C9C)
#define MX_PASSLEN_LO (*(volatile u8 *)0x003C9D)
#define MX_PASSLEN_HI (*(volatile u8 *)0x003C9E)

#define OP_LOAD2      9
#define OP_WAVINFO    13

#define K_A      0x0080
#define K_X      0x0040
#define K_L      0x0020
#define K_R      0x0010
#define K_B      0x8000
#define K_Y      0x4000
#define K_SELECT 0x2000

#define LOOP   (1UL << 26)
#define ADPCM  (1UL << 29)

/* steps: source rate / 46,875 Hz, 4.16 fixed (as G2) */
#define STEP_22K  30826UL
#define STEP_11K  15413UL
#define STEP_8K   11185UL

#define SFX_BASE   0x2D000UL
#define LOOP_START 3333UL

static volatile u8 *blk;
u8 cmd_seq;
u16 peak, loop_on;
u32 loop_step;

/* what WAVINFO said about each file */
u32 f_at[4], f_n[4], f_step[4], f_ba[4];
u16 f_fmt[4];

/* are the bring-up tools built in? ($3C73 bit 0, core 0.54+). From core
 * 0.56, voice words read back only then. */
static u16 tools_present(void) {
    return (u16)((*(volatile u8 *)0x003C73) & 1);
}

static void blanked_print(u16 x, u16 y, const char *t) {
    REG_INIDISP = 0x8F; hx_text_print(x, y, t); REG_INIDISP = 0x0F;
}
static void blanked_hex8(u16 x, u16 y, u16 v) {
    REG_INIDISP = 0x8F; hx_text_hex8(x, y, v); REG_INIDISP = 0x0F;
}
static void blanked_hex16(u16 x, u16 y, u16 v) {
    REG_INIDISP = 0x8F; hx_text_hex16(x, y, v); REG_INIDISP = 0x0F;
}

static void vw(u16 v, u16 w, u32 val) {
    MX_VA = (u8)((v << 4) | w);
    MX_D0 = (u8)val; MX_D1 = (u8)(val >> 8); MX_D2 = (u8)(val >> 16);
    MX_D3 = (u8)(val >> 24);
}
static void keyon(u16 m)  { MX_ON_LO = (u8)m;  MX_ON_HI = (u8)(m >> 8); }
static void keyoff(u16 m) { MX_OFF_LO = (u8)m; MX_OFF_HI = (u8)(m >> 8); }

static void put_path(const char *s) {
    u16 i;
    for (i = 0; i < 31 && s[i]; i++) blk[32 + i] = (u8)s[i];
    for (; i < 32; i++) blk[32 + i] = 0;
}
static void put24(u16 at, u32 v) { blk[at] = (u8)v; blk[at + 1] = (u8)(v >> 8); blk[at + 2] = (u8)(v >> 16); }
static void put32(u16 at, u32 v) { put24(at, v); blk[at + 3] = (u8)(v >> 24); }
static u32 get32(u16 at) {
    return (u32)blk[at] | ((u32)blk[at + 1] << 8) | ((u32)blk[at + 2] << 16) | ((u32)blk[at + 3] << 24);
}

static u16 post_wait(u16 op) {
    u32 t0;
    blk[3] = 0;
    blk[1] = (u8)op;
    cmd_seq = (u8)(blk[0] + 1);
    t0 = hx_ticks();
    blk[0] = cmd_seq;
    while (blk[2] != cmd_seq) if (hx_ticks() - t0 > 10000000UL) return 0xFF;
    return blk[3];
}

/* WAVINFO, then the data chunk onto the second bus at *at; *at moves on */
static void load_wav(u16 i, const char *name, u16 row, u32 *at) {
    u16 st, st2;
    u32 off, size, rate;
    put_path(name);
    st = post_wait(OP_WAVINFO);
    off  = get32(4);
    size = get32(24);
    rate = (u32)blk[8] | ((u32)blk[9] << 8) | ((u32)blk[10] << 16);
    f_fmt[i] = blk[23];
    f_ba[i]  = (u32)blk[11] | ((u32)blk[12] << 8);
    f_n[i]   = get32(28);
    f_step[i] = (rate == 22050UL) ? STEP_22K : (rate == 11025UL) ? STEP_11K : STEP_8K;
    f_at[i]  = *at;
    st2 = 0xEE;
    if (st == 0) {
        put_path(name);
        blk[20] = 1;                      /* buffered: f_read + SPI burst, any offset */
        put32(4, off);
        put24(8, *at);
        put24(11, size);
        st2 = post_wait(OP_LOAD2);
        *at += (size + 3UL) & 0xFFFFFFFCUL;
    }
    blanked_hex8(4, row, st); blanked_hex8(6, row, st2);
    blanked_hex8(9, row, f_fmt[i]);
    blanked_hex16(12, row, (u16)rate);
    blanked_hex16(17, row, (u16)f_ba[i]);
    blanked_hex16(22, row, (u16)f_n[i]);
    blanked_hex8(27, row, (u16)(f_at[i] >> 16)); blanked_hex16(29, row, (u16)f_at[i]);
}

/* a one-shot or looping voice on file i */
static void setv(u16 v, u16 i, u32 flags, u32 ls, u32 step, u16 gl, u16 gr) {
    vw(v, 0, f_at[i] | flags | (f_fmt[i] == 0x11 ? ADPCM : 0UL));
    vw(v, 1, f_n[i]);
    vw(v, 2, ls);
    vw(v, 3, step);
    vw(v, 4, (u32)gl | ((u32)gr << 16));
    vw(v, 5, f_ba[i]);
}

int main(void) {
    u16 held, nw, k, frame, pl;
    u32 at;

    blk = (volatile u8 *)0x002B00UL;

    hx_text_init();
    hx_text_print(1, 1, "G2B BUILD");
    hx_text_print(11, 1, HX_BUILD);
    if (!hx_sig_ok || hx_core_rev < 30) {
        hx_text_print(1, 3, "NEEDS LEAN CORE 0 30 STOPPED");
        hx_text_print(1, 4, "CORE REV");
        hx_text_dec2(10, 4, hx_core_rev);
        hx_text_screen_on();
        for (;;) ;
    }
    hx_text_print(1, 3, "SFX FROM WAV  ST FMT RATE BA N AT");
    hx_text_print(1, 5, "1");
    hx_text_print(1, 6, "L");
    hx_text_print(1, 7, "8");
    hx_text_print(1, 8, "P");
    hx_text_print(1, 10, "A ONE B LOOP LR BEND");
    hx_text_print(1, 11, "X 8K ZAP  Y 8BIT  SEL TWELVE");
    hx_text_print(1, 13, "PASS CLK");
    hx_text_print(1, 14, "PEAK CLK");
    hx_text_print(1, 15, "OVERRUNS");
    hx_text_print(1, 16, "ACTIVE");
    hx_text_print(1, 17, "LOOP POS");
    hx_text_print(1, 18, "IN BLOCK");
    hx_text_screen_on();

    hx_apu_init();
    SR2_LEN = 5;

    at = SFX_BASE;
    load_wav(0, "g2bone.wav", 5, &at);
    load_wav(1, "g2bloop.wav", 6, &at);
    load_wav(2, "g2b8k.wav", 7, &at);
    load_wav(3, "g2bpcm8.wav", 8, &at);

    setv(0, 0, 0UL, 0UL, f_step[0], 220, 220);
    loop_step = f_step[1];
    setv(1, 1, LOOP, LOOP_START, loop_step, 200, 200);
    setv(2, 2, 0UL, 0UL, f_step[2], 240, 240);
    setv(3, 3, 0UL, 0UL, f_step[3], 200, 200);
    for (k = 0; k < 12; k++)
        setv(4 + k, 0, 0UL, 0UL, f_step[0] + (u32)k * 2100UL, 50, 50);

    MX_MASTER_LO = 0; MX_MASTER_HI = 1;
    MX_CTRL = 1;

    frame = 0;
    for (;;) {
        hx_wait_vblank();
        held = hx_pad_held[0];
        nw = hx_pad_new[0];

        if (nw & K_A) keyon(0x0001);
        if (nw & K_B) {
            loop_on ^= 1;
            if (loop_on) { loop_step = f_step[1]; vw(1, 3, loop_step); keyon(0x0002); }
            else keyoff(0x0002);
        }
        if (nw & K_X) keyon(0x0004);
        if (nw & K_Y) keyon(0x0008);
        if (nw & K_SELECT) keyon(0xFFF0);
        if (loop_on && (held & (K_L | K_R))) {
            if ((held & K_R) && loop_step < 120000UL) loop_step += loop_step >> 6;
            if ((held & K_L) && loop_step > 4000UL)   loop_step -= loop_step >> 6;
            vw(1, 3, loop_step);
        }

        pl = (u16)MX_PASSLEN_LO | ((u16)MX_PASSLEN_HI << 8);
        if (pl > peak) peak = pl;
        frame++;
        if ((frame & 7) == 0) {
            blanked_hex16(12, 13, pl);
            blanked_hex16(12, 14, peak);
            blanked_hex8(12, 15, MX_OVERRUNS);
            blanked_hex8(12, 16, MX_ON_HI);
            blanked_hex8(14, 16, MX_ON_LO);
            if (tools_present()) {
                MX_VA = 0x19;               /* voice 1, word 9: its sample index */
                blanked_hex8(12, 17, MX_D2);
                blanked_hex16(14, 17, (u16)MX_D0 | ((u16)MX_D1 << 8));
                MX_VA = 0x1E;               /* word 14: {place in block, block address} */
                blanked_hex16(12, 18, (u16)((MX_D2 >> 3) | ((u16)MX_D3 << 5)));
            } else {
                blanked_print(12, 17, "N/A   ");
                blanked_print(12, 18, "N/A ");
            }
        }
    }
    return 0;
}
