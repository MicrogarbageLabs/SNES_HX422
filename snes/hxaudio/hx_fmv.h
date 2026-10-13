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
 *  It uses the music lane (hx_music_*), so any song stops. The video ring
 *  is on the second bus, over the voice ring and the SFX bank ($28000 up,
 *  HX_FMV_RECS records of 26,112 B): a playing voice line and every sound
 *  effect stop, the bank is emptied (hx_bank_reset), and the game reloads
 *  its sounds afterwards. During a clip, sound effects come from the SNES's
 *  own APU. The header and maps are read into PSRAM at HX_FMV_HDR first.
 *
 *  Why the second bus: full-rate PSRAM traffic (the SD DMA filling the ring,
 *  the copier reading it) shows on the video as faint bands; the second
 *  bus's doesn't (cart, 2026-10-13).
 *
 *  Needs core rev 0.33+ (the staging copier reading the second bus, two windows)
 *  and firmware with op 16 writing it there (20261013+).
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef HX_FMV_H
#define HX_FMV_H

#include "hx_stream.h"

#define HX_FMV_HDR    0x400000UL      /* PSRAM: the header and maps, read once */
#define HX_FMV_RING   0x28000UL       /* second bus: the ring, to $7AE00 */
#define HX_FMV_RECS   13              /* 0.65 s of video, 339,456 B */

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
extern u16 hx_fmv_ublate;             /* unblanks after line 12: the top lines black that frame */
extern u16 hx_fmv_ubmax;              /* the latest line one came on */
extern u16 hx_fmv_stale;              /* windows skipped: a pass overran line 212 */
extern u16 hx_fmv_stalev;             /* the latest line such a pass ended on */
extern u16 hx_fmv_sd_delay;           /* test: the ARM starts each record's SD read this long (100 us units) after the player frees a slot */

#endif
