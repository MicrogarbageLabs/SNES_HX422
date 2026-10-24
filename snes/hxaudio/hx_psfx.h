/* ============================================================
 *  hx_psfx.h -- sound effects from PSRAM (core rev 0.40;
 *  docs/sram-collision-sfx.md, step 3).
 *
 *  A PSRAM sound effect lives in PSRAM, as many as the game wants, with a
 *  short HEAD in the data region (about two frames of it) so a play starts
 *  at once. The mixer plays the head, then the voice's 4 KB ring in the
 *  cart SRAM, which the core tops up from PSRAM in a feed pass that
 *  hx_frame_begin starts every frame (core rev 0.42; hxrt/feeder.asm). A sound no longer than its head is RESIDENT: it
 *  needs no PSRAM and no feeding, and plays as an ordinary sound effect.
 *
 *  The 65816 places everything: hx_psfx_info gives the sizes (no load),
 *  the game picks a PSRAM address for the file (len bytes, even) and a
 *  data-region address for the head (head_len bytes), then loads it there.
 *  The sound plays from psram_dst + its WAV header, so the PSRAM area
 *  holds the file from its start.
 *
 *  HANDLES (core rev 0.41): a loaded sound goes into one of 256 handles
 *  with hx_psfx_set (its record in the FPGA, and the feeder's in WRAM),
 *  with a default volume and pan. A play is then ONE store, HX_PSFX_PLAY(h):
 *  the FPGA takes a free voice, sets it up (its feed state too) and keys it
 *  on (about 0.2 us); the next hx_frame_begin's feed pass starts filling
 *  its ring. To play at
 *  another volume or pan, HX_PSFX_VOL / HX_PSFX_PAN first: each applies to
 *  the next play only. hx_psfx_voice() is the voice the last play got, or
 *  HX_NO_VOICE when every one was busy (counted: hx_psfx_dropped()). A
 *  handle can be set again at any time, to another sound or other defaults.
 *
 *  Voices 4-15 can play fed sounds (each has its ring: voice v's is at
 *  $2D000 + (v - 4) * 4 KB); a resident one takes any pool voice (3-15).
 *  Formats here: mono 8-bit or 16-bit PCM. (IMA ADPCM: step 3b.)
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef HX_PSFX_H
#define HX_PSFX_H

#include "hx_sfx.h"

typedef struct {
    u32 at;                     /* PSRAM: the sound's first byte (0 if resident) */
    u32 bytes;                  /* its length */
    u32 head;                   /* the data region: the head */
    u32 frames;                 /* samples */
    u32 step;                   /* its own rate */
    u32 flags;                  /* voice word 0: the format */
    u16 head_bytes;
    u16 rate;                   /* Hz */
    u16 fsh;                    /* 0: 8-bit, 1: 16-bit */
    u16 resident;               /* 1: the whole sound is the head */
} hx_psfx;

typedef struct {
    u32 len;                    /* PSRAM bytes to give it (the file to the data's end); 0 if resident */
    u16 head_len;               /* data-region bytes for its head */
    u16 rate, fmt, align;
    u16 resident;
} hx_psfx_info_t;

#define HX_V_PSFX_FIRST  4      /* voices 4-15 have rings */

u16  hx_psfx_info(const char *path, hx_psfx_info_t *i);         /* WAVINFO only; blocks */
u16  hx_psfx_head_bytes(u16 fmt, u16 rate, u16 align);          /* the same head size, no card */
u16  hx_psfx_load(const char *path, u32 psram_dst, u32 head_dst, hx_psfx *s);   /* blocks */
void hx_psfx_set(u16 handle, const hx_psfx *s, u16 vol, s16 pan);   /* into a handle, with its defaults */
/* The handle page, $3C60, as a symbol (hxrt/feeder.asm): 816-tcc compiles a
 * store to one of its fields as one sta.l, where a store through a cast
 * address takes about a dozen instructions. So these are as cheap as C gets. */
typedef struct {
    u8 play;                    /* +0 W play this handle; R the voice it got, $FF none */
    u8 vol_lo, vol_hi;          /* +1/+2 the volume override (the high write arms it) */
    u8 pan;                     /* +3 the pan override (arms it) */
} hx_tg_regs;
extern volatile hx_tg_regs hx_tg;

#define HX_PSFX_PLAY(h)   (hx_tg.play = (u8)(h))                        /* one store */
#define HX_PSFX_VOL(v)    (hx_tg.vol_lo = (u8)(v), hx_tg.vol_hi = (u8)((v) >> 8))   /* next play only, 0-511 */
#define HX_PSFX_PAN(p)    (hx_tg.pan = (u8)(p))                         /* next play only, -128..127 */
#define hx_psfx_play_at(h, v, p)  (HX_PSFX_VOL(v), HX_PSFX_PAN(p), HX_PSFX_PLAY(h))   /* four stores */
u16  hx_psfx_voice(void);       /* the voice the last HX_PSFX_PLAY got, or HX_NO_VOICE */
u16  hx_psfx_dropped(void);     /* plays with no voice free (saturating at $FF) */
void hx_psfx_dropped_clear(void);
#define hx_psfx_stop(v)  hx_voice_stop(v)
u16  hx_psfx_underruns(void);   /* fetches the guard refused (saturating at $FF): must stay 0 */
void hx_psfx_underruns_clear(void);   /* back to 0 (core rev 0.40: a write to $3CA7) */

/* the feed pass (the core does it; hxrt/feeder.asm starts it from WRAM) */
void hx_feed(void);             /* hx_frame_begin calls it: a pass, if a voice is fed */
void hx_feed_init(void);        /* hx_init: its WRAM routine */
u16  hx_feed_bytes(void);       /* bytes the last pass moved */
u16  hx_feeding(void);          /* 1 while a voice is being fed */
extern u8 hx_feed_stuck;        /* 1 = the last pass never reported finished */

#endif
