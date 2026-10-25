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
extern u8 hx_rel_show;         /* 1 = releases paint the backdrop blue while parked (bring-up tests); 0 at boot */

/* ---- file handles (T3) ----
 *  Two slots, 0 and 1. Each call is one release, so it blocks. Paths
 *  resolve inside the folder the ROM was loaded from; a leading '/' means
 *  that folder, and "..", ".", "\" and ":" are refused (status 05).
 *  Status: 00 OK, 01 timed out, 02 unknown op, 03 bad slot, 04 slot not
 *  open, 05 bad path, 20 short (end of file or disk full), 4x FatFs error x
 *  (44 = no such file).
 */
#define HX_READ    1
#define HX_WRITE   2
#define HX_CREATE  4     /* create the file if it's missing */
#define HX_TRUNC   8     /* create it, or empty it if it exists */

u16 hx_open(u16 slot, const char *path, u16 mode);
u16 hx_read(u16 slot, u32 offset, u32 dst, u32 len);    /* file -> PSRAM, SD DMA */
u16 hx_write(u16 slot, u32 offset, u32 src, u32 len);   /* PSRAM -> file */
u16 hx_close(u16 slot);                                 /* flushes */
u32 hx_size(void);             /* file size after the last file op */
extern u32 hx_file_done;       /* bytes the last file op moved */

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

/* ---- vblank handler and tick counter (T4) ----
 *  On a rev 0.3+ core, hx_init copies the handler into the core's ISR
 *  block ($3000), arms the vector intercept and turns on NMI and
 *  auto-joypad. The handler then runs every vblank, releases included.
 */
void hx_wait_vblank(void);            /* waits until the next vblank has been handled */
void hx_nmi_set(void (*fn)(void));    /* the game's vblank callback, outside releases; 0 = none */
extern u16 hx_frames, hx_lag_frames;  /* waited frames, and vblanks the game missed */
extern u16 hx_pad_held[4], hx_pad_new[4];
extern s16 hx_mouse_dx[2], hx_mouse_dy[2];
extern u16 hx_mouse_buttons[2], hx_mouse_present[2];
extern u8  hx_oam[544];               /* uploaded at every waited vblank */
extern u8  hx_boot_armed;             /* 1 if the intercept was armed when the CPU last reset */

u32  hx_ticks(void);                  /* microseconds: the counter's low 32 bits */
void hx_ticks64(u32 *hi, u32 *lo);
extern u32 hx_vblank_ticks;           /* the count at the latest vblank */

#define HX_REG_ARMED  (*(volatile u8 *)0x003C00)

u16 hx_release_hold(u16 ms);          /* bring-up: a release the ARM holds for ms */

/* (The staging copier, F1 -- hx_stage_fetch, hx_stage_setup and
 * hx_stage_upload, cores 0.31-0.36 -- is gone with rev 0.37: both FMV modes
 * read the stream port. The vblank handler's staged upload is still there,
 * from PSRAM or WRAM: the text layer's shadow mode uses it.) */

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

/* ---- actor engine (T14, core rev 0.34; docs/actor-engine.md) ----
 *  128 actors: depth sort, fair per-line flicker, the 544-byte OAM image,
 *  pixel collision. Masks and frame descriptors live on the second bus.
 *
 *  The table is the array hx_act, pinned at $00:3400 (actor.asm). Write it
 *  directly: with a constant slot, hx_act[PLAYER].x = px is ONE long store
 *  (816-tcc folds the address). In a loop use a global index, hx_act[i]
 *  (four shifts and an add); never walk a pointer, which 816-tcc keeps on
 *  the stack.
 *
 *  A frame:
 *    hx_wait_vblank();             the vblank put up last frame's OAM
 *    ... game logic writes hx_act[...] ...
 *    HX_AE_CMD = HX_AE_GO;         the engine copies the table in 10.7 us
 *  Don't write the table between GO and TAKEN; GO last in the frame and
 *  the wait after it make that automatic. With hx_ae_oam(1), each waited
 *  vblank writes LATCH OAM and DMAs the engine's image: the newest
 *  finished one, so a late frame shows the last good OAM, never a torn one.
 *  Results: HX_AE_CMD = HX_AE_LATCH_RES, then read HX_AE_RES.
 */
typedef struct {
    s16 x, y;           /*  0  world pixels; y is where the actor stands (its feet) */
    u16 frame;          /*  4  frame descriptor on the second bus, address bits 0-15 */
    u8  frame_hi;       /*  6  address bits 16-18 */
    u8  flags;          /*  7  HX_AE_F_* | draw group 0-3 */
    u8  layer;          /*  8  what it is, bits 0-2 */
    u8  mask;           /*  9  layers it collides with; 0 = never collides */
    s16 z;              /* 10  height: drawn at y - z, sorted by y */
    u8  tile;           /* 12  OAM byte 2 */
    u8  attr;           /* 13  OAM byte 3: vhoopppN */
    u8  size;           /* 14  bit 0 large; bits 1-6 flicker group (0 = none) */
    u8  spare;          /* 15  the game's own */
} hx_actor;
extern hx_actor hx_act[128];

#define HX_AE_F_ACTIVE   0x80
#define HX_AE_F_HIDDEN   0x40    /* collides, not drawn */
#define HX_AE_F_PINNED   0x20    /* never left out */
#define HX_AE_F_FIXED    0x10    /* x, y are screen pixels: no camera (HUD) */
#define HX_AE_F_LOCKED   0x04    /* core rev 0.47: OAM entry = its slot (cursors); see the modes */

void hx_ae_init(u16 obsel, u16 opts);  /* every slot inactive, camera 0, then CLEAR */
void hx_ae_oam(u16 on);                /* 1: vblanks upload the engine's OAM; 0: hx_oam */


#define HX_AE_TABLE    ((volatile u8 *)0x003400)     /* $3400-$3BFF: slot s at +16*s */
#define HX_AE_CMD      (*(volatile u8 *)0x003C20)   /* W: GO, CLEAR, LATCH OAM, LATCH RESULTS */
#define HX_AE_STATUS   (*(volatile u8 *)0x003C20)   /* R: BUSY, TAKEN, OAM READY, RESULTS READY */
#define HX_AE_OPTS     (*(volatile u8 *)0x003C21)   /* HX_AE_OPT_* */
#define HX_AE_OBSEL    (*(volatile u8 *)0x003C22)   /* what the game wrote to $2101 */
#define HX_AE_CAM_X    (*(volatile u16 *)0x003C24)
#define HX_AE_CAM_Y    (*(volatile u16 *)0x003C26)
#define HX_AE_DROPS    (*(volatile u16 *)0x003C28)  /* the leave-out counter CLEAR loads */
#define HX_AE_FRAME    (*(volatile u16 *)0x003C2A)  /* R: frames run since CLEAR */
#define HX_AE_OAM      ((volatile u8 *)0x326000)    /* 544 bytes, as at the last LATCH OAM */
#define HX_AE_RES      ((volatile u8 *)0x326800)    /* 1,672 bytes, as at the last LATCH RESULTS */

#define HX_AE_GO         0x01
#define HX_AE_CLEAR      0x02    /* idle only: stamps 0, frame 0, counter = HX_AE_DROPS */
#define HX_AE_LATCH_OAM  0x04
#define HX_AE_LATCH_RES  0x08
#define HX_AE_BUSY       0x01    /* status bits */
#define HX_AE_TAKEN      0x02
#define HX_AE_OAM_READY  0x04
#define HX_AE_RES_READY  0x08
#define HX_AE_OPT_ONSCREEN_SLIVERS 0x01   /* options: count on-screen slivers only */
#define HX_AE_OPT_COARSE           0x02   /* collide on 2x2-pixel cells: masks, w, h in cells */
#define HX_AE_OPT_NO_COLLIDE       0x04   /* core rev 0.39: GO only draws (hx_collide(0)) */
/* The sort mode, options bits 4-3 (core rev 0.47). In every mode a drawn
 * HX_AE_F_LOCKED actor takes the OAM entry numbered by its slot (lower
 * entries are in front), and the others fill the entries left. */
#define HX_AE_OPT_MODE             0x18
#define HX_AE_OPT_DEPTH            0x00   /* lower on screen in front; leave-outs rotate fairly */
#define HX_AE_OPT_SHUFFLE          0x08   /* 2D: a random order and random leave-outs each frame */
#define HX_AE_OPT_DIRECT           0x10   /* slot n = OAM entry n, nothing left out: the game's order */

/* ---- hardware multiplier (core rev 0.35) ----
 *  16 x 16 -> 32, unsigned and signed at once. No start bit, no busy flag:
 *  the products follow the operands within 21 ns, and the 65816's next read
 *  is ~1 us away, so write A and B, then read.
 *
 *    s32 p = HX_MULS(x, y);          s16 q = HX_MUL88(x, y);   (8.8 fixed point)
 *
 *  One user at a time: a vblank handler that multiplies between a game's
 *  write and its read changes the result, so the handler mustn't use it.
 */
#define HX_MUL_A      (*(volatile u16 *)0x003C30)
#define HX_MUL_B      (*(volatile u16 *)0x003C32)
#define HX_MUL_U32    (*(volatile u32 *)0x003C34)   /* A * B unsigned */
#define HX_MUL_S32    (*(volatile s32 *)0x003C38)   /* A * B signed */
#define HX_MUL_U_88   (*(volatile u16 *)0x003C35)   /* (A * B) >> 8, unsigned */
#define HX_MUL_U_HI   (*(volatile u16 *)0x003C36)   /* (A * B) >> 16, unsigned */
#define HX_MUL_S_88   (*(volatile s16 *)0x003C39)   /* (A * B) >> 8, signed */
#define HX_MUL_S_HI   (*(volatile s16 *)0x003C3A)   /* (A * B) >> 16, signed */

#define HX_MULU(a, b)  (HX_MUL_A = (a), HX_MUL_B = (b), HX_MUL_U32)
#define HX_MULS(a, b)  (HX_MUL_A = (a), HX_MUL_B = (b), HX_MUL_S32)
#define HX_MUL88(a, b) (HX_MUL_A = (a), HX_MUL_B = (b), HX_MUL_S_88)

/* ---- mode 7 math unit (core rev 0.48, DSP-1 style) ----
 *  Write the camera, then a command; poll HX_M7_STATUS & HX_M7_BUSY. While
 *  busy, writes are dropped and reads (but the status) mean nothing. Write
 *  16-bit registers whole (a 16-bit store; a low byte alone clears the
 *  high one). Units: positions s12.4 texels (x right, y down the map, z up),
 *  angles 65536 a turn (yaw 0 faces up the map, clockwise; pitch > 0 looks
 *  down), focal length in pixels (256 = a 53-degree view), the floor z = 0.
 *
 *  TABLE builds the next frame's mode 7 matrix for every line, in the
 *  latched image's HDMA layout: point four HDMA channels (mode 2) at
 *  HX_M7_HDMA_A..D in bank HX_M7_BANK once, and each vblank LATCH, then copy
 *  the tail (HX_M7_TAIL_*) to M7X/M7Y ($211F/$2120) and M7HOFS/M7VOFS
 *  ($210D/$210E). Lines above HX_M7_TAIL_FLOOR are sky (matrix 0).
 *  POINT_AT aims the camera at in0-in2; PROJECT turns the point table's
 *  x, y, z into screen x, y, scale; PICK finds the floor under a pixel.
 *  Design and precision: docs/mode7-unit.md.
 */
#define HX_M7_CMD      (*(volatile u8  *)0x003CC0)  /* W: HX_M7_C_* */
#define HX_M7_STATUS   (*(volatile u8  *)0x003CC0)  /* R: HX_M7_BUSY, HX_M7_NEWER */
#define HX_M7_NPTS     (*(volatile u8  *)0x003CC1)  /* PROJECT's points, 0 = 128 */
#define HX_M7_X        (*(volatile s16 *)0x003CC2)
#define HX_M7_Y        (*(volatile s16 *)0x003CC4)
#define HX_M7_Z        (*(volatile s16 *)0x003CC6)
#define HX_M7_YAW      (*(volatile u16 *)0x003CC8)
#define HX_M7_PITCH    (*(volatile u16 *)0x003CCA)
#define HX_M7_FOCAL    (*(volatile u16 *)0x003CCC)  /* 1-1023 */
#define HX_M7_CY       (*(volatile u8  *)0x003CCE)  /* the screen's centre line */
#define HX_M7_FAR      (*(volatile u16 *)0x003CD0)  /* texels */
#define HX_M7_IN0      (*(volatile s16 *)0x003CD2)
#define HX_M7_IN1      (*(volatile s16 *)0x003CD4)
#define HX_M7_IN2      (*(volatile s16 *)0x003CD6)
#define HX_M7_OUT0     (*(volatile s16 *)0x003CD8)
#define HX_M7_OUT1     (*(volatile s16 *)0x003CDA)
#define HX_M7_OUTF     (*(volatile u8  *)0x003CDE)  /* PICK: 1 = floor */

#define HX_M7_C_POINT_AT 0x01    /* in0-in2 = target x, y, z: sets yaw, pitch */
#define HX_M7_C_TABLE    0x02
#define HX_M7_C_PROJECT  0x04    /* the point table, HX_M7_NPTS points */
#define HX_M7_C_PICK     0x08    /* in0, in1 = sx, sy (-512..511) -> out0, out1 = x, y */
#define HX_M7_C_SINCOS   0x10    /* in0 = angle -> out0 = sin, out1 = cos (s2.14) */
#define HX_M7_C_ATAN2    0x20    /* in0 = y, in1 = x -> out0 = angle, out1 = length */
#define HX_M7_C_ROTATE   0x40    /* in0, in1 = x, y; in2 = angle -> out0, out1 */
#define HX_M7_C_LATCH    0x80    /* the newest table becomes the one read (any time) */
#define HX_M7_BUSY       0x01
#define HX_M7_NEWER      0x02    /* a table newer than the latched one is ready */
#define HX_M7_ABSENT     0x80    /* the core was built without the unit (build-fpga -M7 adds it) */

#define HX_M7_BANK     0x34
#define HX_M7_HDMA_A   0x6000    /* the latched image's four HDMA tables, bank $34 */
#define HX_M7_HDMA_B   0x6200
#define HX_M7_HDMA_C   0x6400
#define HX_M7_HDMA_D   0x6600
#define HX_M7_TAIL_FLOOR (*(volatile u16 *)0x3467F4)
#define HX_M7_TAIL_M7X   (*(volatile s16 *)0x3467F6)
#define HX_M7_TAIL_M7Y   (*(volatile s16 *)0x3467F8)
#define HX_M7_TAIL_HOFS  (*(volatile s16 *)0x3467FA)
#define HX_M7_TAIL_VOFS  (*(volatile s16 *)0x3467FC)
/* point k: x, y, z at +16k (write), sx, sy, scale, flags at +16k+8 (read) */
#define HX_M7_POINTS   ((volatile u8 *)0x346800)
#define HX_M7_P_VISIBLE 0x01
#define HX_M7_P_FRONT   0x02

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
/* Print to a shadow tilemap in PSRAM ($FF:0000), DMA'd to VRAM by the vblank
 * handler: no forced blank needed to print with the screen on. Call after
 * tm_setup; needs hx_init (the handler) and a lean core. */
void tm_shadow_on(void);

/* ---- the APU wake (from main's T7) ----
 *  The console keeps its audio output muted, cartridge audio included,
 *  until the APU's DSP is brought up. hx_apu_init uploads a tiny SPC
 *  program that unmutes it and then idles. A real game initialises the APU
 *  anyway; test ROMs that only use cart audio need this. Blocks until the
 *  APU answers, so call it once at start-up.
 */
void hx_apu_init(void);
void hx_apu_tone(void);     /* G4: key on the APU's own 220 Hz test tone (after hx_apu_init) */

#endif /* HX422_H */
