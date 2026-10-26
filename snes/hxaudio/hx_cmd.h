/* ============================================================
 *  hx_cmd.h -- commands to the ARM, WAV info, and asset loads.
 *
 *  The command block holds one command at a time. Commands that don't
 *  need a release (WAV info, loads onto the second bus, opening and
 *  closing streams) can be left running: submit, carry on with the frame,
 *  and check hx_cmd_busy() later. Every call that fills the block waits
 *  for the one before it first, so nothing here overwrites a command the
 *  ARM hasn't finished.
 *
 *  Releases (hx_load, hx_open/read/write/close in hx422.h) park the 65816
 *  and use the same block: call them through hx_asset_load, or after
 *  hx_cmd_wait(), never while a command is still running.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef HX_CMD_H
#define HX_CMD_H

#include "hx422.h"

/* ---- status: the ARM's codes, then the library's own ---- */
#define HX_OK            0x00
#define HX_ST_TIMEOUT    0x01   /* the ARM never answered (10 s) */
#define HX_ST_BADOP      0x02   /* the firmware doesn't know the op: too old */
#define HX_ST_BADPATH    0x05   /* path refused ("..", ":", over 31 characters) */
#define HX_ST_RANGE      0x06   /* a load would run past the end of the second bus */
#define HX_ST_BADSTRM    0x07   /* a stream's ring, frames or offsets don't fit */
#define HX_ST_SHORT      0x20   /* fewer bytes than asked */
#define HX_ST_FAT        0x40   /* | FatFs error: $44 is "no such file" */
#define HX_ST_FORMAT     0x10   /* the WAV's format isn't one this call plays */
#define HX_ST_NOSPACE    0x11   /* the SFX bank is full */
#define HX_ST_NOTREADY   0x12   /* nothing loaded or prepared to play */
#define HX_ST_CORE       0x13   /* not a lean-audio core (rev 0.30+) */

/* ---- the command block ---- */
u16  hx_cmd_busy(void);         /* 1 while the last command runs; 0 once it's done */
u16  hx_cmd_wait(void);         /* wait for it; its status (HX_OK if none ran) */

/* ---- what a WAV holds (WAVINFO): no data is moved ---- */
typedef struct {
    u32 data_off;               /* the data chunk's offset in the file */
    u32 size;                   /* its size in bytes */
    u32 frames;                 /* samples per channel */
    u32 rate;                   /* Hz */
    u16 fmt;                    /* HX_WAV_PCM or HX_WAV_IMA */
    u16 block_align;            /* IMA: bytes per block */
    u16 channels;               /* 1 or 2 */
    u16 bits;                   /* 8 or 16 (PCM), 4 (IMA) */
} hx_wav;

#define HX_WAV_PCM   0x01
#define HX_WAV_IMA   0x11

u16  hx_wav_info(const char *path, hx_wav *w);          /* blocks */

/* ---- assets into PSRAM: a release (the 65816 parks in WRAM), with the
 *      ARM topping up the stream rings every 32 KB, so music and voice
 *      lines keep playing through it ---- */
u16  hx_asset_load(const char *path, u32 psram, u32 len);   /* the file's start; blocks */
u16  hx_asset_load_at(const char *path, u32 file_off, u32 psram, u32 len);   /* from any offset (a pack file); blocks */

/* ---- the library's own (hx_bank.c, hx_stream.c) ---- */
void hx_cmd_path(const char *path);
void hx_cmd_put24(u16 at, u32 v);
void hx_cmd_put32(u16 at, u32 v);
u32  hx_cmd_get32(u16 at);
u16  hx_cmd_submit(u16 op);     /* after hx_cmd_wait and the fields; its sequence number */
u16  hx_cmd_done(u16 seq);      /* has command seq finished? */
u16  hx_cmd_status_of(u16 op);  /* the status the last command of this op returned */

#endif
