/* ============================================================
 *  hx_fmv.h -- full-motion video from one .hxv file, in either mode
 *  (tools/encode-hxv.ps1 -Mode 200|192hq):
 *
 *    200    240x200, 20 fps, one 4bpp layer, leaving room for sprites
 *           (tools/hx422_fmvpack.c, header version 2; this file's player)
 *    192hq  240x192, 20 fps, 4bpp + a 2bpp gray layer, subtitles
 *           (hx_fmv2.h; header version 3/4)
 *
 *  hx_fmv_play reads the header and plays either. A game needs nothing
 *  else; hx_fmv_info says which mode a file is and what tracks it has.
 *
 *  The 200 player takes over the PPU and plays the clip to its end, or
 *  until START is pressed. It blocks: the frame loop runs from WRAM as one
 *  long release (hxrt/fmv.asm), while the ARM streams the video into a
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
#include "hx_fmv2.h"                  /* the 192hq player, and HX_FMV2_SUBS_OFF */

#define HX_FMV_HDR    0x400000UL      /* PSRAM: the header and maps, read once */
#define HX_FMV_RING   0x28000UL       /* second bus: the ring, to $7AE00 */
#define HX_FMV_RECS   13              /* 0.65 s of video, 339,456 B */

/* Either mode, chosen by the file. sub: the subtitle track (192hq only;
 * 0 the default, HX_FMV2_SUBS_OFF for none); audio: the soundtrack (0 the
 * default). A track past the file's last plays the last. */
u16 hx_fmv_play(const char *path, u16 sub, u16 audio);   /* HX_OK, or why it couldn't play */

/* The file's mode and tracks, without playing it (also set by
 * hx_fmv_play). HX_OK, or why not. */
u16 hx_fmv_info(const char *path);
#define HX_FMV_200    200
#define HX_FMV_192HQ  192
extern u16 hx_fmv_mode;               /* HX_FMV_200 or HX_FMV_192HQ */
extern u16 hx_fmv_nsub;               /* subtitle tracks: 0 in the 200 mode, else 1-8 */
extern u16 hx_fmv_naudio;             /* soundtracks: 1-8 */
extern char hx_fmv_subtag[8][5];      /* language tags, NUL-terminated; "" = untagged */
extern char hx_fmv_audtag[8][5];

/* What the last play did. The 200 mode's counts are below; 192hq's are
 * hx_fv2_* (hx_fmv2.h). */
extern u16 hx_fmv_frames;             /* frames in the clip */
extern u16 hx_fmv_aud;                /* the soundtrack it ended on (Up/Down change it while it plays) */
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

#endif
