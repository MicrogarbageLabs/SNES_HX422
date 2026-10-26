/* ============================================================
 *  hx_internal.h -- the library's own calls and the bring-up ROMs': the
 *  slow or raw ways to do what a game does with the fast ones
 *  (hx_audio.h). A game doesn't need anything here.
 *
 *  VOICES the 65816 drives itself, word by word (music, voice lines, the
 *  bring-up ROMs). A handle does all of it faster (hx_sfx.h).
 *  hx_sfx_play / hx_sfx_loop work out the voice's eight words in C, about
 *  1 ms a call in 816-tcc; HX_SFX_PLAY is one store. The voice calls are
 *  asm on the FPGA's multiplier, 80-90 us each from C, where HX_STEER is
 *  ~22 us; not from an interrupt handler while the game may be using
 *  HX_MUL*. A voice is the caller's to drive only while its sound plays
 *  (hx_voices_active, bit n): these don't check.
 *
 *    hx_voice_mix    volume 0-511 (256 as recorded) and pan, as for a play
 *    hx_voice_pitch  the step itself, 4.16 (hx_sfx.step, or hx_rate_step)
 *    hx_voice_bend   step * ratio (2.14): the sound's own step (hx_sfx.step)
 *                    and the bend; under 4.0 of step at most
 *    hx_semitone_ratio  HX_SEMITONE as a call
 *    hx_voice_send   a voice's echo and reverb sends (hx_music_send and
 *                    hx_line_send, hx_fx.h, are the game's)
 *
 *  And the raw command block (the library fills it for every call), the
 *  effects' raw parameters, the bank's own state and the 200 FMV player's
 *  timing counters.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef HX_INTERNAL_H
#define HX_INTERNAL_H

#include "hx422_int.h"
#include "hx_sfx.h"

u16  hx_sfx_play(const hx_sfx *s, u16 vol, s16 pan);    /* a pool voice, or HX_NO_VOICE */
u16  hx_sfx_loop(const hx_sfx *s, u32 loop_from, u16 vol, s16 pan);  /* until stopped */
void hx_voice_stop(u16 voice);
void hx_voice_mix(u16 voice, u16 vol, s16 pan);
void hx_voice_pitch(u16 voice, u32 step);
void hx_voice_bend(u16 voice, u32 step, u16 ratio);
u16  hx_semitone_ratio(s16 semis);
u32  hx_rate_step(u32 rate);    /* Hz -> step at the mixer's 46,875 Hz */
void hx_voice_send(u16 voice, u16 echo, u16 reverb);    /* a voice's W7, now */

/* BANK: hx_data_alloc + hx_data_load is the game's way (hx_frame.h) */
/* a span of a file onto the top (4-byte aligned); *at gets where it went */
u16  hx_bank_load(const char *path, u32 file_off, u32 len, u32 *at);   /* blocks */
void hx_bank_copy_now(u32 psram_src, u32 sram_dst, u32 len);   /* the library's: one copy, now */
/* START-UP: hx_boot's second half, the mixer's state (hx_audio.h) */
u16  hx_audio_init(void);       /* HX_OK, or HX_ST_CORE on the wrong core */

/* EFFECTS around an FMV: off while its ring is on the second bus, back on
 * as they were after (each line silent until it fills again) */
void hx_fx_suspend(void);
void hx_fx_resume(void);

extern u32 hx_bank_top;                     /* the stack's top */
extern u16 hx_kp_n;                         /* copies kept */

/* COMMAND BLOCK: what every hx_audio call that talks to the ARM does */
void hx_cmd_path(const char *path);
void hx_cmd_put24(u16 at, u32 v);
void hx_cmd_put32(u16 at, u32 v);
u32  hx_cmd_get32(u16 at);
u16  hx_cmd_submit(u16 op);     /* after hx_cmd_wait and the fields; its sequence number */
u16  hx_cmd_done(u16 seq);      /* has command seq finished? */
u16  hx_cmd_status_of(u16 op);  /* the status the last command of this op returned */

/* EFFECTS: one of the core's parameters raw (mix_ref.c); hx_echo_* and
 * hx_reverb_* are the game's */
void hx_fx_param(u16 n, u32 v);     /* one of the core's P0-P9 (mix_ref.c) */

/* FMV, the 200 player's timing (hxrt/fmv.asm); 192hq's are hx_fv2_* (hx_fmv2.h) */
extern u16 hx_fmv_stalls;             /* windows with no part ready to go up */
extern u16 hx_fmv_waits;              /* flip windows held back for the sound */
extern u16 hx_fmv_endv;               /* latest line a window's DMA ended on (0 = all in vblank) */
extern u16 hx_fmv_late;               /* windows whose DMA ran past line 12: top lines lost */
extern u16 hx_fmv_ublate;             /* unblanks after line 12: the top lines black that frame */
extern u16 hx_fmv_ubmax;              /* the latest line one came on */
extern u16 hx_fmv_stale;              /* windows skipped: a pass overran line 212 */
extern u16 hx_fmv_stalev;             /* the latest line such a pass ended on */

#endif
