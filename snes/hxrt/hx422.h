/* ============================================================
 *  hx422.h — HX-422 runtime, the T1/T2 subset.
 *
 *  What exists so far: the signature check, the command window ping,
 *  the clock the ARM publishes, and the bus release with its first
 *  command (LOAD). Everything else in docs/api.md arrives with the task
 *  that builds the hardware under it.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#ifndef HX422_H
#define HX422_H

#include <snes/snestypes.h>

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

/* ---- start-up ---- */
void hx_init(void);            /* run by crt0 before main */

extern u8 hx_sig_ok;           /* 1 when the signature matched */
extern u8 hx_sig[8];           /* the raw bytes, so a failure can be shown */
extern u8 hx_core_rev;         /* signature byte 6: core revision */

/* ---- command window ---- */
u16 hx_ping(u16 payload);      /* returns the ARM's reply */
extern u8 hx_cmd_status;       /* 0 = OK, 1 = timed out, 2 = the ARM reported an error */

/* ---- bus release (T2) ----
 *  hx_load parks the 65816 in WRAM while the ARM copies a file into
 *  PSRAM with the bus-seizing SD DMA, then returns once DONE is posted.
 *  Interrupts are off for the duration: the vectors live in ROM until T4.
 */
u16 hx_load(const char *path, u32 dst, u32 len);   /* 0 = OK */
u16 hx_release_test(void);     /* an empty release: park and return, 0 = OK */
extern u8 hx_rel_timeout;      /* 1 = the ARM never posted DONE */

/* Bring-up: how far the ARM got in the last release (block +18), and
 * the bytes it reported done (+15..17, low 16 bits here). */
#define HX_REL_STAGE  (*(volatile u8 *)0x002B12)
#define HX_REL_DONE   (*(volatile u16 *)0x002B0F)

/* ---- clock, published once a second ---- */
void hx_time_poll(void);

extern u8  hx_time_valid;      /* 0 when the RTC has never been set */
extern u16 hx_time_year;
extern u8  hx_time_month, hx_time_day, hx_time_wday;
extern u8  hx_time_hour, hx_time_min, hx_time_sec;

/* ---- text output (hxrt/text.asm) ---- */
void tm_setup(void);                          /* call in forced blank */
void tm_screen_on(void);
void tm_print(u16 x, u16 y, const char *s);
void tm_hex8(u16 x, u16 y, u16 value);        /* two hex digits */
void tm_hex16(u16 x, u16 y, u16 value);       /* four hex digits */
void tm_dec2(u16 x, u16 y, u16 value);        /* two decimal digits, zero padded */

#endif /* HX422_H */
