/* ============================================================
 *  hx422.h — HX-422 runtime, the T1 subset.
 *
 *  What exists at T1: the signature check, the command window ping and
 *  the clock the ARM publishes. Everything else in docs/api.md arrives
 *  with the task that builds the hardware under it.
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

/* ---- command block, T1 ----
 *  +0 seq      SNES bumps this to submit
 *  +1 op       1 = PING
 *  +2 ack      ARM echoes seq when the command is done
 *  +3 status   ARM: 0 = OK
 *  +4..5 payload   SNES
 *  +6..7 reply     ARM (PING returns payload with both bytes swapped and inverted)
 */
#define HX_OP_PING  1

/* ---- start-up ---- */
void hx_init(void);            /* run by crt0 before main */

extern u8 hx_sig_ok;           /* 1 when the signature matched */
extern u8 hx_sig[8];           /* the raw bytes, so a failure can be shown */
extern u8 hx_core_rev;         /* signature byte 6: core revision */

/* ---- command window ---- */
u16 hx_ping(u16 payload);      /* returns the ARM's reply */
extern u8 hx_cmd_status;       /* 0 = OK, 1 = timed out, 2 = the ARM reported an error */

/* ---- clock, published once a second ----
 *  hx_time_poll() copies the block, retrying if it catches an update
 *  midway, and leaves the result in the fields below.
 */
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
