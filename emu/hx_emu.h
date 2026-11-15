/* ============================================================
 *  hx_emu.h -- inside the HX-422 emulator DLL: the cart's state, shared by
 *  core.c (the bus and the lean core's small devices), mixer.c (hx_mix and
 *  its control engine and effects, which ARE ref/mix_ref.c), arm.c (the
 *  firmware's HX-422 service) and r3d.c (the 3D core).
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef HX_EMU_H
#define HX_EMU_H

#include <stdint.h>
#include <stdio.h>
#include "hx422emu.h"

#define PSRAM_SIZE   0x1000000u      /* 16 MB: two 8 MB chips */
#define SRAM2_SIZE   0x80000u        /* the second bus, 512 KB */
#define REV_MAJOR    0
#define REV_MINOR    60              /* the lean core this models (main.v) */

/* passes <-> time: a pass is 2048 clocks of 96 MHz */
#define PASS_US_NUM  64              /* us = passes * 64 / 3 */
#define PASS_US_DEN  3
#define MS_PASSES(ms) ((uint64_t)(ms) * HX422EMU_RATE / 1000)

enum { CORE_2D = 0, CORE_3D = 1 };

typedef struct {
    /* config */
    uint32_t flags;
    char rom_dir[1024];              /* the game's SD folder, with a trailing '/' */
    char card_root[1024];
    void (*log)(const char *line);

    /* memories */
    uint8_t *psram;
    uint8_t cmd[1024];               /* snescmd: $2A00-$2FFF, 10 address bits as in main.v */
    uint8_t isr[1024];               /* $3000-$33FF, vectors at $33E0 */
    uint8_t table[0x800];            /* $3400-$3BFF: the actor table, or the 3D core's sprites */

    /* time */
    uint64_t passes;                 /* mixer passes since power-on */
    uint64_t tick_snap;              /* $3C08 latch, us */

    /* the system block */
    int armed, armed_at_reset;

    int core;                        /* CORE_2D, CORE_3D: what op 20 loaded last */

    /* the window ($3CD0) */
    uint8_t win_top;

    /* the multiplier */
    uint16_t mul_a, mul_b;

    /* the mover */
    uint32_t mv_src, mv_dst, mv_len;
    uint64_t mv_until;               /* busy until this pass */

    /* the second bus's register page */
    uint8_t sr2_len;                 /* access length, 3..15 */
    uint32_t ck_start, ck_len, ck_s1, ck_s2;   /* checksum (bring-up) */

    /* the stream port */
    uint32_t fs_base, fs_end, fs_next, fs_seek_lat;
    uint16_t fs_stride, fs_len;
    uint8_t fs_grant, fs_started;
    int fs_in_rec;                   /* a record being fetched */
    uint32_t fs_rec, fs_pos;
    uint8_t fs_fifo[2048];
    uint32_t fs_rd, fs_level, fs_low;
    int fs_under;
    uint16_t fs_unders;
    uint32_t fs_pops;

    /* the bus released: PSRAM reads are garbage until this pass */
    uint64_t psram_seized_until;
    int seize_warned;
} HxEmu;

extern HxEmu E;

void hx_log(const char *fmt, ...);

/* core.c */
uint64_t hx_us(void);

/* mixer.c: the worker owns the mixer's state between syncs; every call here
 * waits for it to reach the present first */
int      mx_init(int threaded);
void     mx_shutdown(void);
void     mx_power(void);             /* the FPGA configured: every register and voice reset, SRAM kept */
uint8_t *mx_sram(void);              /* the second bus (mix_ref's array) */
void     mx_advance(int16_t *l, int16_t *r);   /* one pass of time; the frame LATENCY passes back */
void     mx_sync(void);
uint8_t  mx_read(uint16_t a);        /* $3C60-6F, $3C90-AF, $3CE0-EF */
void     mx_write(uint16_t a, uint8_t d);
uint32_t mx_lane_rd(int lane);       /* the ARM's SPI $C8 */
void     mx_lane_publish(int lane, uint32_t wr);   /* SPI $C4 */
void     mx_status(char *buf, int n);

/* arm.c */
void arm_power(void);                /* a new game: close everything, forget the sequence */
void arm_service(void);              /* one pass of the firmware's main loop */
void arm_shutdown(void);
void arm_status(char *buf, int n);

/* core.c, for arm.c */
void core_fpga_configured(int core);   /* op 20: everything in the FPGA starts over */

/* r3d.c (the 3D core) */
int  r3d_read(uint32_t addr, uint8_t *d);    /* its windows, CORE_3D only */
int  r3d_write(uint32_t addr, uint8_t d);
void r3d_power(void);
void r3d_tick(void);
void r3d_shutdown(void);                          /* stops the render thread: called by hx422emu_shutdown, before the DLL unloads */
void r3d_cmd_write(uint32_t a, uint8_t d);        /* the 3D command block, $3CD1-$3CD6 (r3d.c) */
int  r3d_live_record(uint32_t n, uint8_t *out);   /* a rendered frame's record n (38,400 B): 1 when it's in out */
int  r3d_mbox_read(uint32_t off, uint8_t *v);     /* $2BCC-$2BCF while the core delivers: 1 if it answers */
void r3d_mbox_write(uint32_t off, uint8_t v);     /* the player's count at $2BC0-$2BC1 */
void r3d_status(char *buf, int n);

#endif
