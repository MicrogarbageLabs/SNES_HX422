/* ============================================================
 *  hx422_g2 -- G2 gate ROM: the serial mixer and the lean DAC stage.
 *
 *  Loads g2sfx.bin (built beside this ROM) onto the second bus with LOAD2,
 *  then plays it through the cart's mixer, alongside the console's APU. A
 *  sound board, so it is judged by ear as well as by the readouts:
 *
 *    A       pluck: 16-bit, 22.05 kHz, 440 Hz             (voice 0)
 *    B       blip: 8-bit, 11.025 kHz, 880 Hz square        (voice 1)
 *    X       noise burst: 8-bit, 8 kHz                     (voice 4)
 *    Y       stereo pair on/off: 44.1 kHz, 330 Hz LEFT,
 *            440 Hz RIGHT -- one note in each speaker      (voices 2+3)
 *    L / R   hold: a looping 440 Hz tone that bends down / up, about an
 *            octave a second (voice 5). BEND shows the step written and
 *            the step the mixer holds, read back from its RAM.
 *    SELECT  ten plucks at once, at ten pitches            (voices 6-15)
 *    START   master volume 256 <-> 64: hear it ramp, not step
 *
 *  Readouts (refreshed every 8 frames):
 *    PASS CLK   clocks the last mixer pass took, of 2,048
 *    PEAK CLK   the longest seen
 *    OVERRUNS   passes that ran out of time (must stay 00)
 *    ACTIVE     the active-voice mask
 *    PASSES     the mixer's pass counter (must keep moving)
 *    SD FIFO    $3C87: bit 7 overflow (must be 0), low bits deepest
 *    V0 POS     voice 0's next frame index: what lip sync will read
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "hx422_int.h"
#include "build_id.h"

#define REG_INIDISP   (*(volatile u8 *)0x002100)

#define SR2_LEN       (*(volatile u8 *)0x003C72)
#define SD_BYTES0     (*(volatile u8 *)0x003C80)
#define SD_FIFO       (*(volatile u8 *)0x003C87)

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
#define MX_PASSES     (*(volatile u8 *)0x003C9F)

#define OP_LOAD2      9

/* pads: $4218 low, $4219 high */
#define K_A      0x0080
#define K_X      0x0040
#define K_L      0x0020
#define K_R      0x0010
#define K_B      0x8000
#define K_Y      0x4000
#define K_SELECT 0x2000
#define K_START  0x1000

/* g2sfx.bin layout (build-rom.ps1 writes it) */
#define S_PLUCK   0x00000UL   /* 16-bit 22,050 Hz, 22,050 frames */
#define S_BLIP    0x0B000UL   /* 8-bit 11,025 Hz, 2,756 frames */
#define S_STEREO  0x0C000UL   /* 16-bit stereo 44,100 Hz, 22,050 frames, loops */
#define S_NOISE   0x22000UL   /* 8-bit 8,000 Hz, 2,400 frames */
#define S_SINE    0x23000UL   /* 16-bit, one 64-sample cycle, loops */
#define SFX_LEN   0x23080UL

/* steps: source rate / 46,875 Hz, 4.16 fixed */
#define STEP_22K  30826UL
#define STEP_11K  15413UL
#define STEP_44K  61656UL
#define STEP_8K   11185UL
#define STEP_440  39370UL     /* 64-sample cycle at 440 Hz */

#define W16    (1UL << 24)
#define STEREO (1UL << 25)
#define LOOP   (1UL << 26)

static volatile u8 *blk;
u16 master_low, stereo_on, tone_on, peak;
u32 tone_step;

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
    MX_D0 = (u8)val;
    MX_D1 = (u8)(val >> 8);
    MX_D2 = (u8)(val >> 16);
    MX_D3 = (u8)(val >> 24);                /* writes the word */
}

static void voice(u16 v, u32 base, u32 flags, u32 len, u32 ls, u32 step, u16 gl, u16 gr) {
    vw(v, 0, base | flags);
    vw(v, 1, len);
    vw(v, 2, ls);
    vw(v, 3, step);
    vw(v, 4, (u32)gl | ((u32)gr << 16));
}

static void keyon(u16 m)  { MX_ON_LO = (u8)m;  MX_ON_HI = (u8)(m >> 8); }
static void keyoff(u16 m) { MX_OFF_LO = (u8)m; MX_OFF_HI = (u8)(m >> 8); }

static void put_path(const char *s) {
    u16 i;
    for (i = 0; i < 63 && s[i]; i++) blk[32 + i] = (u8)s[i];
    for (; i < 64; i++) blk[32 + i] = 0;
}

/* LOAD2 (G1): file -> the second bus, no release. Returns the status. */
static u16 load2(const char *path, u32 dst, u32 len) {
    u8 seq;
    u32 t0;
    put_path(path);
    blk[4] = 0; blk[5] = 0; blk[6] = 0; blk[7] = 0;
    blk[8] = (u8)dst; blk[9] = (u8)(dst >> 8); blk[10] = (u8)(dst >> 16);
    blk[11] = (u8)len; blk[12] = (u8)(len >> 8); blk[13] = (u8)(len >> 16);
    blk[3] = 0;
    blk[1] = OP_LOAD2;
    seq = (u8)(blk[0] + 1);
    t0 = hx_ticks();
    blk[0] = seq;
    while (blk[2] != seq) if (hx_ticks() - t0 > 10000000UL) return 0xFF;
    return blk[3];
}

int main(void) {
    u16 s, held, nw, k, frame, pl, pos;

    blk = (volatile u8 *)0x002B00UL;

    hx_text_init();
    hx_text_print(1, 1, "G2 BUILD");
    hx_text_print(10, 1, HX_BUILD);
    if (!hx_sig_ok || hx_core_rev < 22) {
        hx_text_print(1, 3, "NEEDS LEAN CORE 0 22 STOPPED");
        hx_text_print(1, 4, "CORE REV");
        hx_text_dec2(10, 4, hx_core_rev);
        hx_text_screen_on();
        for (;;) ;
    }
    hx_text_print(1, 3, "CORE REV");
    hx_text_dec2(10, 3, hx_core_rev);
    hx_text_print(1, 5, "LOAD G2SFX");
    hx_text_print(1, 7,  "A PLUCK  B BLIP  X NOISE");
    hx_text_print(1, 8,  "Y STEREO L R HOLD BEND");
    hx_text_print(1, 9,  "SELECT TEN  START VOLUME");
    hx_text_print(1, 11, "PASS CLK");
    hx_text_print(1, 12, "PEAK CLK");
    hx_text_print(1, 13, "OVERRUNS");
    hx_text_print(1, 14, "ACTIVE");
    hx_text_print(1, 15, "PASSES");
    hx_text_print(1, 16, "SD FIFO");
    hx_text_print(1, 17, "V0 POS");
    hx_text_print(1, 18, "BEND");
    hx_text_screen_on();

    hx_apu_init();                      /* or the console mutes cart audio */
    SR2_LEN = 5;                        /* G0: clean at 4, run at 5 */

    SD_BYTES0 = 0;
    s = load2("g2sfx.bin", 0UL, SFX_LEN);
    blanked_print(13, 5, s == 0 ? "OK" : "NO");
    blanked_hex8(16, 5, s);
    if (s != 0) for (;;) hx_wait_vblank();

    /* the voices that don't change */
    voice(0, S_PLUCK, W16, 22050, 0, STEP_22K, 256, 256);
    voice(1, S_BLIP, 0, 2756, 0, STEP_11K, 200, 200);
    voice(2, S_STEREO, W16 | STEREO | LOOP, 22050, 0, STEP_44K, 220, 0);      /* left */
    voice(3, S_STEREO + 2, W16 | STEREO | LOOP, 22050, 0, STEP_44K, 0, 220);  /* right */
    voice(4, S_NOISE, 0, 2400, 0, STEP_8K, 256, 256);
    tone_step = STEP_440;
    voice(5, S_SINE, W16 | LOOP, 64, 0, tone_step, 160, 160);
    for (k = 0; k < 10; k++)            /* ten plucks, a semitone-ish apart */
        voice(6 + k, S_PLUCK, W16, 22050, 0, STEP_22K + (u32)k * 1900UL,
              60, 60);

    MX_MASTER_LO = 0; MX_MASTER_HI = 1; /* 256 = unity */
    MX_CTRL = 1;                        /* the DAC starts, the master ramps up */

    frame = 0;
    for (;;) {
        hx_wait_vblank();
        held = hx_pad_held[0];
        nw = hx_pad_new[0];

        if (nw & K_A) keyon(0x0001);
        if (nw & K_B) keyon(0x0002);
        if (nw & K_X) keyon(0x0010);
        if (nw & K_Y) {
            stereo_on ^= 1;
            if (stereo_on) keyon(0x000C); else keyoff(0x000C);
        }
        if (nw & K_SELECT) keyon(0xFFC0);
        if (nw & K_START) {
            master_low ^= 1;
            if (master_low) { MX_MASTER_LO = 64; MX_MASTER_HI = 0; }
            else            { MX_MASTER_LO = 0;  MX_MASTER_HI = 1; }
        }

        /* the bend: hold L or R. A step write is all a bend is. */
        if (held & (K_L | K_R)) {
            if (!tone_on) { tone_step = STEP_440; vw(5, 3, tone_step); keyon(0x0020); tone_on = 1; }
            /* 1/64 a frame: ~1.6% x 60 = an octave a second, either way */
            if ((held & K_R) && tone_step < 200000UL) tone_step += tone_step >> 6;
            if ((held & K_L) && tone_step > 4000UL)   tone_step -= tone_step >> 6;
            vw(5, 3, tone_step);
        } else if (tone_on) {
            keyoff(0x0020);
            tone_on = 0;
        }

        pl = (u16)MX_PASSLEN_LO | ((u16)MX_PASSLEN_HI << 8);
        if (pl > peak) peak = pl;
        frame++;
        if ((frame & 7) == 0) {
            MX_VA = 0x09;                   /* voice 0, word 9: next frame index */
            pos = (u16)MX_D0 | ((u16)MX_D1 << 8);
            blanked_hex16(12, 11, pl);
            blanked_hex16(12, 12, peak);
            blanked_hex8(12, 13, MX_OVERRUNS);
            blanked_hex8(12, 14, MX_ON_HI);
            blanked_hex8(14, 14, MX_ON_LO);
            blanked_hex8(12, 15, MX_PASSES);
            blanked_hex8(12, 16, SD_FIFO);
            blanked_hex16(12, 17, pos);
            MX_VA = 0x53;                   /* voice 5, word 3: its step */
            blanked_hex8(12, 18, (u16)(tone_step >> 16));
            blanked_hex16(14, 18, (u16)tone_step);
            blanked_hex8(20, 18, MX_D2);
            blanked_hex8(22, 18, MX_D1);
            blanked_hex8(24, 18, MX_D0);
        }
    }
    return 0;
}
