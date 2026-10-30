/* ============================================================
 *  hx422_int.h -- the runtime's own calls and the bring-up ROMs': the slow
 *  or raw ways to do what a game does with the fast ones (hx422.h,
 *  hx_audio.h).
 *
 *    hx_load      a raw release LOAD; hx_asset_load / _at wait for a
 *                 running command first (hx_cmd.h)
 *    hx_read      three releases with hx_open/hx_close where
 *                 hx_asset_load_at is one
 *    hx_move      the mover now, the 65816 parked; hx_data_copy queues it
 *                 for hx_frame_begin's budget (hx_frame.h)
 *
 *  And the bring-up tests': the command block's layout, PING, empty and
 *  held releases, what the ARM reports about a release, the intercept's
 *  state, the APU's test tone.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef HX422_INT_H
#define HX422_INT_H

#include "hx422.h"

/* ---- windows in the I/O banks (bank $00, mirrored in $00-$3F) ---- */
#define HX_SIG_ADDR    0x002800   /* 'HX422', 0, rev, $A5 — FPGA fabric, always readable */
#define HX_CMD_ADDR    0x002B00   /* command block, in the firmware's snescmd BRAM */
#define HX_CLOCK_ADDR  0x002B40   /* the clock the ARM publishes once a second */

/* ---- command block ----
 *  +0 seq      the 65816 bumps this to submit
 *  +1 op       1 = PING, 2 = LOAD
 *  +2 ack      the ARM echoes seq when the command is done
 *  +3 status   the ARM: 0 = OK
 *  +4..7   PING: payload in +4..5, reply in +6..7.  LOAD: file offset
 *  +8..10  LOAD: PSRAM destination
 *  +11..13 LOAD: length
 *  +14 sentinel  BUSY while the 65816 is parked, DONE when the ARM is finished
 *  +15..17 bytes transferred (the ARM)
 *  +32..95 path, NUL terminated
 */
#define HX_OP_PING  1
#define HX_OP_LOAD  2
#define HX_BUSY     0xA5
#define HX_DONE     0x5A

extern u8 hx_sig[8];           /* the signature's raw bytes, so a failure can be shown */

/* ---- command window ---- */
u16 hx_ping(u16 payload);      /* returns the ARM's reply */

/* ---- release tests ---- */
u16 hx_release_test(void);     /* an empty release: park and return, 0 = OK */
extern u8 hx_rel_timeout;      /* 1 = the ARM never posted DONE */
extern u8 hx_rel_show;         /* 1 = releases paint the backdrop blue while parked (bring-up tests); 0 at boot */

/* Bring-up: how far the ARM got in the last release (block +18), and
 * the bytes it reported done (+15..17, low 16 bits here). */
/* After OPEN or LOAD the ARM echoes the path it actually resolved here,
 * NUL terminated: the game's name with its own folder in front, the last
 * 37 characters of a longer one. Its own field ($2B4A-$2B6F, between the
 * clock and the lane statistics), not the name's at $2B20: firmware
 * 2026-10-19+. Earlier firmware wrote it over the name. */
#define HX_REL_PATH   ((const char *)0x002B4A)
#define HX_REL_STAGE  (*(volatile u8 *)0x002B12)
#define HX_REL_DONE   (*(volatile u16 *)0x002B0F)

/* ---- the vblank intercept ---- */
extern u8  hx_boot_armed;             /* 1 if the intercept was armed when the CPU last reset */
#define HX_REG_ARMED  (*(volatile u8 *)0x003C00)

u16 hx_release_hold(u16 ms);          /* bring-up: a release the ARM holds for ms */

/* ---- the APU wake (from main's T7) ----
 *  The console keeps its audio output muted, cartridge audio included,
 *  until the APU's DSP is brought up. hx_apu_init uploads a tiny SPC
 *  program that unmutes it and then idles. A real game initialises the APU
 *  anyway; test ROMs that only use cart audio need this. Blocks until the
 *  APU answers, so call it once at start-up. hx_boot does (hx_audio.h).
 */
void hx_apu_init(void);
void hx_apu_tone(void);     /* G4: key on the APU's own 220 Hz test tone (after hx_apu_init) */

/* hx_load parks the 65816 in WRAM while the ARM copies a file into PSRAM
 * with the bus-seizing SD DMA, from file offset hx_load_off (then set back
 * to 0), and returns once DONE is posted. */
u16 hx_load(const char *path, u32 dst, u32 len);   /* 0 = OK */
/* Replaces the running ROM with another from its folder and starts it, as a
 * reset would, but with the APU as it was. Never returns (release.asm). */
void hx_chain(const char *path, u32 len);

/* file -> PSRAM through an open slot (a game uses hx_asset_load_at: one release, not three) */
u16 hx_read(u16 slot, u32 offset, u32 dst, u32 len);    /* file -> PSRAM, SD DMA */

/* ---- the mover (core rev 0.38; docs/sram-collision-sfx.md) ----
 *  Copies PSRAM into the cart SRAM (the second bus), parked in a WRAM
 *  routine for the few hundred microseconds it takes: a short release with
 *  no ARM round trip. A PSRAM byte address is the SNES's ($40:0000 is
 *  0x400000, $C0:0000 is 0x000000); the length rounds down to even and the
 *  source's bit 0 is ignored. The game's own IRQ handler must not run from
 *  PSRAM during a move (the vblank handler is kept off it).
 */
void hx_move(u32 psram_src, u32 sram_dst, u16 len);
extern u8 hx_move_stuck;       /* 1 = the last move never reported finished */
#define HX_MV_BUSY     (*(volatile u8 *)0x003C18)   /* bit 0 */
#define HX_MV_RETRIES  (*(volatile u8 *)0x003C19)   /* PSRAM reads the SD DMA interrupted, wraps */
#define HX_MV_MOVED    (*(volatile u16 *)0x003C1A)  /* bytes the last move wrote */
#define HX_MV_CLOCKS   ((volatile u8 *)0x003C1C)    /* 4 bytes: 96 MHz clocks the last move took */

extern u32 hx_load_off;        /* hx_load's file offset, used once then 0 */

#endif
