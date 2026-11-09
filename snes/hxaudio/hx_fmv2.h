/* ============================================================
 *  hx_fmv2.h -- two-layer full-motion video: 240x192 at 20 fps, a 4bpp
 *  picture plus a 2bpp gray layer added by colour math, subtitles on BG2,
 *  with its soundtrack, from one .hxv file (tools/hx422_fmv2l_pack.c,
 *  header version 3, or 4 with subtitle and language tracks;
 *  docs/fmv-2layer.md).
 *
 *  hx_fmv2_play takes over the PPU and plays the clip to its end, or until
 *  START is pressed. It blocks: the frame loop runs from WRAM as one long
 *  release (hxrt/fmv2.asm) while the ARM streams the records into a ring
 *  on the second bus and the soundtrack into the music lane. Every video
 *  byte reaches VRAM through the stream port (core rev 0.36). The
 *  soundtrack is the clock; frames that fall two behind are skipped.
 *
 *  What it leaves: VRAM, CGRAM and the BG and colour-math registers are
 *  the clip's, the screen is force-blanked (black), NMI is back as it was, and the
 *  music voices are stopped. Set the screen up again afterwards.
 *
 *  As with hx_fmv_play: the music lane is used, the ring goes over the
 *  voice ring and the SFX bank on the second bus ($28000 up), so a voice
 *  line and every sound effect stop and the bank is emptied. The header
 *  and the static block are read into PSRAM at HX_FMV2_HDR first.
 *
 *  Needs core rev 0.36+ and firmware with op 16 (20261013+); a subtitle
 *  track other than 0, or a language soundtrack, needs firmware 20261022+.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef HX_FMV2_H
#define HX_FMV2_H

#include "hx_stream.h"

#define HX_FMV2_HDR    0x400000UL     /* PSRAM: the header and static block, read once */
#define HX_FMV2_RING   0x28000UL      /* second bus: the ring */
#define HX_FMV2_RECS   9              /* 0.45 s of video, 345,600 B, to $7C600 */
#define HX_FMV2_REC    38400UL        /* record bytes in the file: 75 sectors */

/* sub: the subtitle track (0 the default, HX_FMV2_SUBS_OFF for none);
 * audio: the soundtrack (0 the default). A track past the file's last
 * plays the last. */
u16 hx_fmv2_play(const char *path, u16 sub, u16 audio);   /* HX_OK, or why it couldn't play */
#define HX_FMV2_SUBS_OFF 0xFF

/* The subtitle box: a file encoded with one (hx422_fmv2l_encode.c, the
 * default) carries, with each subtitle, a box round the text, which the
 * player darkens to half behind it. 1 here leaves it off, from the next
 * play (or live, through hx_fmv_set_box). SELECT toggles it in
 * hx_fmv2_play's loop. */
extern u16 hx_fmv2_nobox;

/* The file's tracks, without playing it: fills the counts and the language
 * tags below (also done by hx_fmv2_play). HX_OK or why not. */
u16 hx_fmv2_info(const char *path);
extern u16 hx_fmv2_nsub, hx_fmv2_naudio;   /* tracks: 1-8 each */
extern char hx_fmv2_subtag[8][5];           /* e.g. "eng", NUL-terminated; "" = untagged */
extern char hx_fmv2_audtag[8][5];

/* Below: the pieces hx_fmv2_play is made of, for the FS2 engine test. */

/* the header's run table (hd = the 256-byte "HXFV" header) into the
 * frame loop's tables; HX_OK or HX_ST_FORMAT */
u16 hx_fmv2_runs(const u8 *hd);
/* forced blank: VRAM and CGRAM zeroed, mode 1, BG1-3, colour math, the
 * side columns' window masks and the box's colour window, the scrolls from
 * the header */
void hx_fmv2_ppu(const u8 *hd);
/* after a clip: the side columns' window masks off (hx_fmv2_play and
 * hx_fmv_stop do it) */
void hx_fmv2_unmask(void);
/* the stream port: the ring, and a seek to its first record */
void hx_fmv2_port(u32 ring, u16 nring, u16 stride, u16 len);

/* the header to the command block's clip fields: all of hx_fmv2_play but
 * the loop, shared with hx_fmv_start */
u16 hx_fmv2_prep(const char *path, u16 sub, u16 audio);

u16 hx_fv2_run(void);                 /* hxrt/fmv2.asm */
void hx_fv2bg_begin(void);            /* the engine under a game (hx_fmv_start) */
void hx_fv2bg_end(void);
extern u16 hx_fv2_stale;              /* under a game: windows held off past the frame's end */
extern u16 hx_fv2_tmlate;             /* under a game: subtitle-band switches held off (a torn frame) */
extern u16 hx_fv2_wins;               /* under a game: windows run, one a frame (fewer: frames lost) */

/* what the last play did (hxrt/fmv2.asm) */
extern u16 hx_fv2_frames, hx_fv2_spf, hx_fv2_keys, hx_fv2_nring, hx_fv2_prefill;
extern u16 hx_fv2_recs_want;            /* the next prep's ring records, 0: HX_FMV2_RECS */
#define HX_3D_RECS     3                /* the 3D core's ring: $28000-$44200, the bus above it the core's */
#define HX_3D_FREE     0x44800UL        /* the first 2 KB boundary above it (a scene, step 3a) */
extern u16 hx_fv2_test, hx_fv2_stride, hx_fv2_tmon;
extern u16 hx_fv2_box;                /* the box drawn (when the file has one): 1, set from hx_fmv2_nobox; SELECT toggles it */
extern u16 hx_fv2_moon;               /* 1 = a 3D clip's moon on BG2 (tools/r3d_hxv.c); not under a game */
extern u16 hx_fv2_fam;                /* 1 = a 3D clip in colour families (header +221): BG3 subtracted, COLDATA and brightness a record */
extern u16 hx_fv2_math;               /* CGWSEL | CGADSUB << 8 on the picture's lines ($2102, or $A142 for the families) */
extern u16 hx_fv2_grad;               /* 1 = the sky's gradient (header +222): ch5 writes CGRAM 0 each line; the standalone loop only */
extern u16 hx_fv2_sub, hx_fv2_nsub, hx_fv2_aud, hx_fv2_naud;   /* the tracks playing; L/R and Up/Down change them */
extern u32 hx_fv2_aoff[8];
extern u32 hx_fv2_ring;
extern u16 hx_fv2_shown;              /* frames flipped */
extern u16 hx_fv2_skipped;            /* frames skipped to keep up with the sound */
extern u16 hx_fv2_stalls;             /* pictures with no siphon: the record wasn't in yet */
extern u16 hx_fv2_waits;              /* windows held back for the sound */
extern u16 hx_fv2_quit;               /* 1 = START ended it */
extern u16 hx_fv2_timeout;            /* 1 = the ARM never posted DONE */
extern u16 hx_fv2_late;               /* bursts past line 16: the top lines black that frame */
extern u16 hx_fv2_sipmiss;            /* siphons dropped: a burst ran past line 33 */
extern u16 hx_fv2_vmax[3];            /* V1, V2, V0: most lines a burst took from line 209 */
extern u16 hx_fv2_seeks;

#endif
