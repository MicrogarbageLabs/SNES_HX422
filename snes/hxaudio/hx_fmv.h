/* ============================================================
 *  hx_fmv.h -- full-motion video from one .hxv file, in either mode
 *  (tools/encode-hxv.ps1 -Mode 200|192hq):
 *
 *    200    240x200, 20 fps, one 4bpp layer, leaving room for sprites
 *           (tools/hx422_fmvpack.c, header version 5; this file's player)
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
 *  Both players (and hx_fmv_start) blank the screen first, at a vblank, so
 *  nothing shows from the call to the clip's first frame: the releases
 *  before the PPU setup would otherwise flash the backdrop (release.asm
 *  paints it while parked). A clip that can't start leaves it blanked.
 *
 *  What it leaves: VRAM, CGRAM and the BG registers are the clip's, the
 *  screen is force-blanked (black: unblanked, the letterbox lines showed
 *  garbage), NMI is back as it was, and the music voices
 *  are stopped. Set the screen up again afterwards.
 *
 *  It uses the music lane (hx_music_*), so any song stops. The video ring
 *  is on the second bus, over the voice ring and the SFX bank ($28000 up,
 *  HX_FMV_RECS records of 25,088 B): a playing voice line and every sound
 *  effect stop, the stack goes back to the end of the kept copies, and the
 *  game calls hx_bank_restore afterwards (sounds loaded with
 *  hx_sfx_load_kept come back from PSRAM, hx_bank.h) and reloads anything
 *  it didn't keep. During a clip, sound effects come from the SNES's
 *  own APU. The header and maps are read into PSRAM at HX_FMV_HDR first.
 *
 *  Why the second bus: full-rate PSRAM traffic (the SD DMA filling the ring)
 *  shows on the video as faint bands; the second bus's doesn't (cart,
 *  2026-10-13). Both modes read the ring through the stream port (core rev
 *  0.36, hx_fstream.v); the 200 mode's staging copier is gone.
 *
 *  Needs core rev 0.36+ (the stream port, for both modes)
 *  and firmware with op 16 writing it there (20261013+).
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef HX_FMV_H
#define HX_FMV_H

#include "hx_stream.h"
#include "hx_fmv2.h"                  /* the 192hq player, and HX_FMV2_SUBS_OFF */

#define HX_FMV_HDR    0x400000UL      /* PSRAM: the header and maps, read once */
#define HX_FMV_RING   0x28000UL       /* second bus: the ring, to $77A00 */
#define HX_FMV_RECS   13              /* 0.65 s of video, 326,144 B */

/* Either mode, chosen by the file. sub: the subtitle track (192hq only;
 * 0 the default, HX_FMV2_SUBS_OFF for none); audio: the soundtrack (0 the
 * default). A track past the file's last plays the last. */
u16 hx_fmv_play(const char *path, u16 sub, u16 audio);   /* HX_OK, or why it couldn't play */

/* The file's mode and tracks, without playing it (also set by
 * hx_fmv_play). HX_OK, or why not. */
u16 hx_fmv_info(const char *path);

/* ---- either mode UNDER a game ----
 *
 * hx_fmv_start plays a clip while the game keeps running, and returns at
 * once: no release, the ARM fills the ring in the background (op 18), and
 * timer IRQs do the video, the game's code running in between. The game
 * reads the pad and decides what every button does (hx_fmv_play's own
 * controls are only its loop's): another soundtrack (hx_fmv_set_audio) or
 * subtitle track (hx_fmv_set_sub), a stop, a branch to another clip.
 *
 * Game code carries on as usual: hx_wait_vblank() paces it at 60 Hz (the
 * IRQ does the vblank handler's work while NMI is off: hx_pad_*, the frame
 * and lag counts), and in the 200 mode hx_oam is uploaded every frame.
 *
 *   200    IRQs at lines 212 and 12; the game gets lines 13-212, about
 *          13 ms a frame. Sprites: their tiles at VRAM $6000-$7FFF (OBSEL
 *          base 3) and palettes in CGRAM 128-255, put there BEFORE
 *          hx_fmv_start, which leaves them alone. All 128 are uploaded a
 *          frame (cart, 2026-10-22); hx_fmv_sprites can trim it to the
 *          first n, to give a heavy flip window room (the rest keep what
 *          they had at the start). No DMA on channels 0-5
 *          or 7; no other VRAM, CGRAM or BG register.
 *   192hq  IRQs at line 208 and two lines before each end of the
 *          subtitle band (174 and 198 at the most; the band shrinks to its
 *          text when the file has the box); the game gets about 7 ms a
 *          frame (lines 37-207, less the siphon's HDMA and the band's polls). Nothing on
 *          screen but the clip and its subtitles: no sprites, no PPU
 *          register, no DMA or HDMA at all.
 * Both: no sei (a late IRQ costs a frame: hx_fmv_stale, hx_fv2_stale /
 * hx_fv2_tmlate count them); no releases (no asset loads) until it's
 * stopped; no hx_nmi_set callback, no mice. When hx_fmv_running() drops to
 * 0 the clip is over (the screen blanked, as hx_fmv_play leaves it); call hx_fmv_stop() then,
 * or any time before to cut it short. Then set the screen up again. The
 * counts are hx_fmv_* (200) or hx_fv2_* (192hq), as for hx_fmv_play.
 * Needs firmware 20261022131930+. */
u16  hx_fmv_start(const char *path, u16 sub, u16 audio);   /* HX_OK, or why it couldn't start */
u16  hx_fmv_running(void);                        /* 1 while it plays */
void hx_fmv_stop(void);                           /* after the end, or to cut it short */
void hx_fmv_set_audio(u16 track);                 /* another soundtrack, from the same moment */
void hx_fmv_set_sub(u16 track);                   /* 192hq: another subtitle track, or HX_FMV2_SUBS_OFF */
void hx_fmv_set_box(u16 on);                      /* 192hq: the subtitle box on (the default) or off; live, or for the next play */
extern u16 hx_fmv_sprites;                        /* 200: sprites uploaded a frame, set before the start (0 = all 128) */
#define HX_FMV_SPRITES 128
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
extern u16 hx_fmv_ublate;             /* unblanks after line 12: the top lines black that frame */
extern u16 hx_fmv_ubmax;              /* the latest line one came on */
extern u16 hx_fmv_stale;              /* windows skipped: a pass overran line 212 */
extern u16 hx_fmv_stalev;             /* the latest line such a pass ended on */

#endif
