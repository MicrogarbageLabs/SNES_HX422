/* ============================================================
 *  hx422_t7_tone — T7 gate ROM: sound out of the cart.
 *
 *  The core's DAC stage drives the board's DAC directly; a tone generator
 *  feeds it. The catch the HX-421 work found is on the console side: the
 *  SNES keeps its audio muted, cartridge audio included, until the APU's
 *  DSP is brought up, so this boots the APU first and does nothing else
 *  with it.
 *
 *  It is a listening test, so it is interactive:
 *
 *    A            tone on / off
 *    B            square / triangle
 *    Left/Right   note: 220, 440, 880, 1760 Hz
 *    Up/Down      volume
 *    L / R        left channel only / right channel only
 *    Start        both channels
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "build_id.h"

#define PAD_B      0x8000
#define PAD_START  0x1000
#define PAD_UP     0x0800
#define PAD_DOWN   0x0400
#define PAD_LEFT   0x0200
#define PAD_RIGHT  0x0100
#define PAD_A      0x0080
#define PAD_L      0x0020
#define PAD_R      0x0010

#define REG_INIDISP (*(volatile u8 *)0x002100)

u16 frame_count;

static void blanked_print(u16 x, u16 y, const char *t) {
    REG_INIDISP = 0x8F; tm_print(x, y, t); REG_INIDISP = 0x0F;
}
static void blanked_hex16(u16 x, u16 y, u16 v) {
    REG_INIDISP = 0x8F; tm_hex16(x, y, v); REG_INIDISP = 0x0F;
}
static void blanked_hex8(u16 x, u16 y, u16 v) {
    REG_INIDISP = 0x8F; tm_hex8(x, y, v); REG_INIDISP = 0x0F;
}

/* 220, 440, 880, 1760 Hz as increments: f * 65536 / 187500 */
static u16 note_inc(u16 n) {
    if (n == 0) return 77;
    if (n == 1) return 154;
    if (n == 2) return 308;
    return 615;
}

static const char *note_name(u16 n) {
    if (n == 0) return "0220 HZ";
    if (n == 1) return "0440 HZ";
    if (n == 2) return "0880 HZ";
    return "1760 HZ";
}

int main(void) {
    u16 note = 1, vol = 0x40, on = 1, tri = 0, chan = 3;
    u16 pressed, redraw = 1;

    tm_setup();
    tm_print(1, 1, "T7 BUILD");
    tm_print(10, 1, HX_BUILD);
    if (!hx_sig_ok || hx_core_rev < 11) {
        tm_print(1, 3, "NEEDS LEAN CORE 0 11 STOPPED");
        tm_print(1, 4, "CORE REV");
        tm_dec2(10, 4, hx_core_rev);
        tm_screen_on();
        for (;;) ;
    }
    tm_print(1, 3, "CORE REV");
    tm_dec2(10, 3, hx_core_rev);
    tm_print(1, 5, "WAKING THE APU");
    tm_screen_on();

    /* Without this the console mutes the cart's audio along with its own. */
    hx_apu_init();
    blanked_print(1, 5, "APU AWAKE     ");

    blanked_print(1, 7,  "TONE");
    blanked_print(1, 8,  "WAVE");
    blanked_print(1, 9,  "NOTE");
    blanked_print(1, 10, "VOLUME");
    blanked_print(1, 11, "CHANNELS");
    blanked_print(1, 13, "A TONE   B WAVE");
    blanked_print(1, 14, "LEFT RIGHT NOTE");
    blanked_print(1, 15, "UP DOWN VOLUME");
    blanked_print(1, 16, "L R ONE SIDE   START BOTH");
    blanked_print(1, 18, "FRAMES");

    HX_DAC_VOL   = (u8)vol;
    HX_DAC_INC_L = note_inc(note);
    HX_DAC_INC_R = 0;                 /* same note both sides */
    HX_DAC_CHAN  = (u8)chan;
    HX_DAC_CTRL  = (u8)(on | (tri << 1));

    for (;;) {
        hx_wait_vblank();
        frame_count++;
        if ((frame_count & 15) == 0) blanked_hex16(10, 18, frame_count);

        pressed = hx_pad_new[0];
        if (pressed & PAD_A)     { on ^= 1;  redraw = 1; }
        if (pressed & PAD_B)     { tri ^= 1; redraw = 1; }
        if ((pressed & PAD_RIGHT) && note < 3) { note++; redraw = 1; }
        if ((pressed & PAD_LEFT)  && note > 0) { note--; redraw = 1; }
        if ((pressed & PAD_UP)    && vol < 0xF0) { vol += 0x10; redraw = 1; }
        if ((pressed & PAD_DOWN)  && vol > 0x10) { vol -= 0x10; redraw = 1; }
        if (pressed & PAD_L)     { chan = 1; redraw = 1; }
        if (pressed & PAD_R)     { chan = 2; redraw = 1; }
        if (pressed & PAD_START) { chan = 3; redraw = 1; }

        if (redraw) {
            redraw = 0;
            HX_DAC_VOL   = (u8)vol;
            HX_DAC_INC_L = note_inc(note);
            HX_DAC_CHAN  = (u8)chan;
            HX_DAC_CTRL  = (u8)(on | (tri << 1));

            blanked_print(10, 7, on ? "ON " : "OFF");
            blanked_print(10, 8, tri ? "TRIANGLE" : "SQUARE  ");
            blanked_print(10, 9, note_name(note));
            blanked_hex8(10, 10, vol);
            blanked_print(10, 11, chan == 1 ? "LEFT " : chan == 2 ? "RIGHT" : "BOTH ");
            /* read the registers back: they are in the core, not RAM */
            blanked_hex16(20, 9, HX_DAC_INC_L);
            blanked_hex8(20, 7, HX_DAC_CTRL);
        }
    }
    return 0;
}
