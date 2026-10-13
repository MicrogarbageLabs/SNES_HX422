/* ============================================================
 *  hx_fmv.h -- full-motion video: 240x200 at 20 fps with its soundtrack,
 *  from one .hxv file (tools/hx422_fmvpack.c).
 *
 *  hx_fmv_play takes over the PPU and plays the clip to its end, or until
 *  START is pressed. It blocks: the frame loop runs from WRAM as one long
 *  release (hxrt/fmv.asm), while the ARM streams the video into a PSRAM
 *  ring and the soundtrack into the music lane. The soundtrack is the
 *  clock; frames that fall two behind are skipped.
 *
 *  What it leaves: VRAM, CGRAM and the BG registers are the clip's, the
 *  last frame is on screen, NMI is back as it was, and the music voices
 *  are stopped. Set the screen up again afterwards.
 *
 *  It uses the music lane (hx_music_*), so any song stops, and PSRAM from
 *  HX_FMV_RING for HX_FMV_RECS records (26,112 B each).
 *
 *  Needs core rev 0.31+ (the staging copier) and firmware with op 16.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef HX_FMV_H
#define HX_FMV_H

#include "hx_stream.h"

#define HX_FMV_RING   0x400000UL      /* PSRAM: the slow banks, $40:0000 */
#define HX_FMV_RECS   40              /* 2 s of video, 1,044,480 B */

u16 hx_fmv_play(const char *path);    /* HX_OK, or why it couldn't play */

/* what the last play did */
extern u16 hx_fmv_frames;             /* frames in the clip */
extern u16 hx_fmv_shown;              /* frames flipped */
extern u16 hx_fmv_skipped;            /* frames skipped to keep up with the sound */
extern u16 hx_fmv_stalls;             /* windows with no part ready to go up */
extern u16 hx_fmv_waits;              /* flip windows held back for the sound */
extern u16 hx_fmv_quit;               /* 1 = START ended it */
extern u16 hx_fmv_endv;               /* latest line a window's DMA ended on (0 = all in vblank) */
extern u16 hx_fmv_late;               /* windows whose DMA ran past line 12: top lines lost */
extern u16 hx_fmv_cbusy;              /* unblanks with the copy still running: its burst may show */
extern u16 hx_fmv_tell_v;             /* test: the consumed count reaches the ARM no earlier than this line */

#endif
