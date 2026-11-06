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
 *  Releases (hx_asset_load and the save calls, hx_open/write/close in
 *  hx422.h) park the 65816 and use the same block: the asset loads wait
 *  for a running command themselves; call the save calls after
 *  hx_cmd_wait().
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
#define HX_ST_LOCKED     0x08   /* a write with the card locked: hx_sd_unlock first */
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

/* A core swap (firmware op 20): the ARM reloads the FPGA from a core file,
 * the game's folder's ("" reloads its own, /sd2snes/fpga_hx422.bi3), while
 * the 65816 waits in WRAM. Everything in the FPGA starts over; SRAM and
 * PSRAM keep their contents. hx_init runs after it (the signature, the
 * release stub, the ISR, NMI); the engines (the mixer, the actors, the
 * windows, the SRAM's access length) are the game's to set up again.
 * *ms gets how long the reload took, in 10 ms steps. Blocks. */
u16  hx_core_swap(const char *name, u16 *ms);

/* ---- assets into PSRAM: a release (the 65816 parks in WRAM), with the
 *      ARM topping up the stream rings every 32 KB, so music and voice
 *      lines keep playing through it ---- */
u16  hx_asset_load(const char *path, u32 psram, u32 len);   /* the file's start; blocks */
u16  hx_asset_load_at(const char *path, u32 file_off, u32 psram, u32 len);   /* from any offset (a pack file); blocks */

/* ---- a whole graphics file straight into the PPU, 64 KB at most: read
 *      through the fast PSRAM arena's free space. Screen off (or the DMA
 *      misses): loading a scene, not during play. 0, or HX_ST_* ---- */
u16  hx_load_vram(const char *path, u16 vaddr);         /* to VRAM word address vaddr */
u16  hx_load_cgram(const char *path, u16 index);        /* to the palette at colour index */

/* ---- PSRAM placement: where to put what the game loads ----
 *  Addresses here are PSRAM byte addresses, what hx_asset_load,
 *  hx_sfx_load_kept and hx_data_copy take. Two stacks:
 *
 *    HX_PSRAM_FAST  $C9:0000-$DF:F7FF  1.4 MB  the 65816 reads it at FastROM
 *                   speed: tables and maps the game walks itself
 *    HX_PSRAM_BULK  $41:0000-$7D:FFFF  3.8 MB  2.68 MHz like any DMA: kept
 *                   sounds, graphics to DMA, pack files, data to copy
 *
 *  The rest is taken: $C0-$C7 is the ROM (the 65816 can't write it),
 *  $DF:F800 the shadow text, $40:0000 the FMV header, and $E0-$FF the
 *  window (hx422.h): a game places what goes there itself, and it isn't
 *  in the stack, which has to stay put when the window moves. With a 2M
 *  ROM, which has no window, the stack is $E1-$FE. hx_psram_alloc
 *  rounds to 4 bytes, and a block of 64 KB or less never crosses a bank
 *  (DMA and C pointers can't), so a bank's tail may be skipped. Marks
 *  work as hx_bank_mark's: take one before a scene's loads, release it
 *  after. The stacks only keep count: nothing is cleared or checked.
 *  hx_psram_ptr turns an address into a C pointer (the fast stack's are
 *  $C0 up; the bulk stack's are as they are; one in the upper 8 MB is
 *  $E0 up, and is only right with its window selected). With cart RAM (hx422.h,
 *  HX_CARTRAM: the C globals in bank $C8), the fast stack starts at the
 *  bank after it. */
#define HX_PSRAM_FAST       0
#define HX_PSRAM_BULK       1
#ifdef __TCC816_CARTRAM__
#define HX_PSRAM_FAST_BASE  ((u32) (__TCC816_CARTRAM__ - 0xBF) << 16)
#else
#ifdef HX_ROM_BANKS
#define HX_PSRAM_FAST_BASE  ((u32) HX_ROM_BANKS << 16)  /* build.ps1 -RomSize past 512 KB */
#else
#define HX_PSRAM_FAST_BASE  0x080000UL
#endif
#endif
#ifdef HX_WINDOWS
#define HX_PSRAM_FAST_END   0x1FF800UL
#else
#define HX_PSRAM_FAST_END   0x3F0000UL
#endif
#define HX_PSRAM_BULK_BASE  0x410000UL
#define HX_PSRAM_BULK_END   0x7E0000UL
u32  hx_psram_alloc(u16 arena, u32 len);     /* 0 when it doesn't fit */
u32  hx_psram_free(u16 arena);               /* bytes left (a bank skip may take some) */
u32  hx_psram_mark(u16 arena);               /* the top, to release back to */
void hx_psram_release(u16 arena, u32 mark);
void hx_psram_reset(void);                   /* both stacks empty */
u8  *hx_psram_ptr(u32 psram);                /* the 65816's address for it */
u32  hx_psram_addr(const void *p);          /* and back, through the selected window: for hx_write of a C global in cart RAM */

#endif
