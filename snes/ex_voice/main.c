/* ============================================================
 *  ex_voice -- voice lines through the hxaudio library.
 *
 *  Shows: opening a line at any frame of its WAV, waiting for it to be
 *  ready without holding up the frame, starting it on a cue, and a mouth
 *  driven only by the line's position in the file.
 *
 *  g4voice.wav is 16 "syllables", 5,513 frames apart (22 kHz mono): 3,308
 *  frames voiced, then 2,205 silent.
 *
 *    UP/DOWN  the syllable to start from
 *    A        prepare the line there (the ARM opens and fills; the frame
 *             carries on)
 *    B        the cue: play it, once READY
 *    START    prepare and play as soon as it's ready
 *    X        stop
 *
 *  MOUTH must open exactly when a syllable is heard, from any start:
 *  POS is the file's frame, not the time since the cue.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "hx_audio.h"
#include "hx_internal.h"
#include "build_id.h"

#define K_UP     0x0800
#define K_DOWN   0x0400
#define K_A      0x0080
#define K_X      0x0040
#define K_B      0x8000
#define K_START  0x1000

#define SYL_PERIOD  5513UL
#define SYL_ON      3308UL

u16 syl, auto_play;

static u32 syllable_frame(u16 n) {
    u32 f = 0;
    while (n--) f += SYL_PERIOD;
    return f;
}

static const char *state_name(u16 s) {
    switch (s) {
    case HX_LINE_PREPARING: return "PREPARING";
    case HX_LINE_READY:     return "READY    ";
    case HX_LINE_PLAYING:   return "PLAYING  ";
    case HX_LINE_DONE:      return "DONE     ";
    case HX_LINE_FAILED:    return "FAILED   ";
    }
    return "IDLE     ";
}

int main(void) {
    u16 st, nw, state, mouth, frame;
    u32 pos, k;

    hx_text_init();
    if (hx_sig_ok) hx_text_shadow_on();
    hx_text_print(1, 1, "EX VOICE");
    hx_text_print(10, 1, HX_BUILD);
    hx_text_screen_on();

    hx_apu_init();
    st = hx_audio_init();
    if (st) { hx_text_print(1, 3, "NEEDS LEAN CORE 0 30"); for (;;) ; }
    hx_text_print(1, 3, "READY");

    hx_text_print(1, 5,  "FROM SYLLABLE");
    hx_text_print(1, 6,  "STATE");
    hx_text_print(1, 7,  "POS");
    hx_text_print(1, 8,  "MOUTH");
    hx_text_print(1, 9,  "UND        ERR");
    hx_text_print(1, 14, "UP DOWN SYLLABLE");
    hx_text_print(1, 15, "A PREPARE  B PLAY");
    hx_text_print(1, 16, "START BOTH  X STOP");

    frame = 0;
    for (;;) {
        hx_wait_vblank();
        nw = hx_pad_new[0];

        if ((nw & K_UP) && syl < 15) syl++;
        if ((nw & K_DOWN) && syl > 0) syl--;
        if (nw & (K_A | K_START)) {
            hx_line_prepare("g4voice.wav", syllable_frame(syl));
            auto_play = (nw & K_START) ? 1 : 0;
        }
        if ((nw & K_B) || (auto_play && hx_line_ready())) {
            if (hx_line_play() == HX_OK) auto_play = 0;
        }
        if (nw & K_X) hx_line_stop();

        state = hx_line_update();         /* once a frame: position, and the end */

        mouth = 0;
        pos = hx_line_pos();
        if (state == HX_LINE_PLAYING) {
            k = pos;
            while (k >= SYL_PERIOD) k -= SYL_PERIOD;
            mouth = (k < SYL_ON);
        }
        hx_text_print(12, 8, mouth ? "OOOOO" : "     ");

        frame++;
        if ((frame & 3) == 0) {
            hx_text_dec2(16, 5, syl);
            hx_text_print(12, 6, state_name(state));
            hx_text_hex8(12, 7, (u16)(pos >> 16));
            hx_text_hex16(14, 7, (u16)pos);
            hx_text_hex8(12, 9, hx_line_underruns());
            hx_text_hex8(19, 9, hx_line_error());
        }
    }
    return 0;
}
