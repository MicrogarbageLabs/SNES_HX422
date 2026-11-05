/* ============================================================
 *  hx422.h — the HX-422 runtime: start-up, the vblank handler (pads,
 *  mice, OAM, the game's callback), saves, the actor engine, the
 *  multiplier, the mode 7 unit, the clock and text. Sound, the frame
 *  calls, loads and FMV are hxaudio's (hx_audio.h, hx_fmv.h).
 *
 *  The raw command block, the release tests and the other bring-up
 *  calls are in hx422_int.h: a game doesn't need them.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#ifndef HX422_H
#define HX422_H

#include <snes/snestypes.h>

/* ---- calling a function faster (816-tcc fork) ----
 *    u16 HX_FAST step(u16 x, u16 y);
 *  passes the first 4 parameters of 2 bytes or less (u8, s8, u16, s16) in
 *  direct page slots instead of on the stack: about 4 cycles less an
 *  argument, and no pop after the call. Longer ones (u32, pointers,
 *  structs) and any past the fourth still go on the stack. Put it on the
 *  prototype and the definition alike. A HX_FAST function's parameters
 *  have no address (&x is a compile error: copy x to a local). With
 *  PVSnesLib's own compiler it means nothing, on both sides. */
#define HX_FAST __attribute__((fastcall))

/* ---- where globals live (816-tcc fork, -mcartram) ----
 *  Built with cart RAM (the default: build-rom.ps1 / devkit build.ps1
 *  -CartRam C8), every C global lives in PSRAM bank $C8, which DB points
 *  at: a file's own globals are reached DB-relative at FastROM speed (30
 *  master cycles a 16-bit load, against 34 from WRAM). HX_WRAM keeps one
 *  in WRAM bank $7E instead, zeroed at start-up (no initial value):
 *    u8 HX_WRAM hdma_table[64];
 *  Use it for what must not be in PSRAM: an HDMA table, a DMA source the
 *  hardware reads during a release, anything a release's code touches
 *  (a release takes PSRAM away from the SNES). HX_CARTRAM is the bank
 *  (0 without cart RAM). Externs (the runtime's assembly variables, say)
 *  are reached long, so they may be anywhere. */
#define HX_WRAM __attribute__((section(".wram")))
#ifdef __TCC816_CARTRAM__
#define HX_CARTRAM __TCC816_CARTRAM__
#else
#define HX_CARTRAM 0
#endif

/* ---- start-up ---- */
void hx_init(void);            /* run by crt0 before main */

extern u8 hx_sig_ok;           /* 1 when the signature matched */
extern u8 hx_core_rev;         /* signature byte 6: core revision */

/* the last command's status: 0 = OK, 1 = timed out, 2 = the ARM reported
 * an error (the hx_audio calls return the full code, HX_ST_*) */
extern u8 hx_cmd_status;

/* ---- bus release (T2) ----
 *  A release parks the 65816 in WRAM while the ARM or an engine has
 *  PSRAM: loads into PSRAM (hx_asset_load, hx_cmd.h) and the file calls
 *  below are each one. Interrupts keep running from the core's block.
 */

/* ---- file handles (T3) ----
 *  For SAVES: hx_sd_unlock, hx_open, hx_write, hx_close, hx_sd_lock (and
 *  hx_size). The card is read-only to a game until it unlocks it, and the
 *  firmware holds that: a write while locked is refused with status 08, so
 *  a crashed game can't damage the card. Every ROM load and RESET locks it.
 *  Stay unlocked only for the save itself: hx_sd_lock closes what's open for
 *  writing and returns when that's on the card, so the game is halted
 *  until the save is safe. Show "don't power off" until it returns. Reading is
 *  hx_asset_load_at (hx_cmd.h), one release where open + read + close are
 *  three. Two slots, 0 and 1. Each call is one release, so it blocks. Paths
 *  resolve inside the folder the ROM was loaded from; a leading '/' means
 *  that folder, and "..", ".", "\" and ":" are refused (status 05).
 *  Status: 00 OK, 01 timed out, 02 unknown op, 03 bad slot, 04 slot not
 *  open, 05 bad path, 08 card locked, 20 short (end of file or disk full), 4x FatFs error x
 *  (44 = no such file).
 */
#define HX_READ    1
#define HX_WRITE   2
#define HX_CREATE  4     /* create the file if it's missing */
#define HX_TRUNC   8     /* create it, or empty it if it exists */

u16 hx_open(u16 slot, const char *path, u16 mode);
u16 hx_write(u16 slot, u32 offset, u32 src, u32 len);   /* PSRAM -> file */
u16 hx_close(u16 slot);                                 /* flushes */
u16 hx_sd_unlock(void);        /* the card may be written, until hx_sd_lock */
u16 hx_sd_lock(void);          /* blocks until what was being written is on the card */
u32 hx_size(void);             /* file size after the last file op */
extern u32 hx_file_done;       /* bytes the last file op moved */

/* ---- vblank handler and tick counter (T4) ----
 *  On a rev 0.3+ core, hx_init copies the handler into the core's ISR
 *  block ($3000), arms the vector intercept and turns on NMI and
 *  auto-joypad. The handler then runs every vblank, releases included.
 */
void hx_wait_vblank(void);            /* waits until the next vblank has been handled */
void hx_nmi_set(void (*fn)(void));    /* the game's vblank callback, outside releases; 0 = none */
extern u16 hx_frames, hx_lag_frames;  /* waited frames, and vblanks the game missed */
/* blanks lines at the top and bottom for more vblank, and starts the handler
 * at the first of them: 0 goes back to normal. brightness is $2100's, which
 * this owns meanwhile. It takes DMA channel 1, so turn it on after loading, and off before
 * hx_vram, hx_cgram, anything that loads to them, or FMV. */
void hx_vblank_extend(u16 lines, u16 brightness);
extern u16 hx_pad_held[4], hx_pad_new[4];    /* HX_PAD_*: held now, and pressed since the last frame */
extern s16 hx_mouse_dx[2], hx_mouse_dy[2];
extern u16 hx_mouse_buttons[2], hx_mouse_present[2];   /* HX_MOUSE_* */
extern u8  hx_oam[544];               /* uploaded at every waited vblank */
extern u16 hx_palette[256];            /* CGRAM's shadow, BGR555: see hx_pal_bytes */
extern u16 hx_pal_bytes;               /* sent each frame by a list: 24, a zone's liquids, or 512.
                                          Set 512 before loading: hx_cgram then fills hx_palette */
#define hx_liquid hx_palette           /* BG3's palettes 0-2 are its first 12 colours */

/* the pad's bits, in hx_pad_held and hx_pad_new (ports 1-4: [0]-[3]) */
#define HX_PAD_B       0x8000
#define HX_PAD_Y       0x4000
#define HX_PAD_SELECT  0x2000
#define HX_PAD_START   0x1000
#define HX_PAD_UP      0x0800
#define HX_PAD_DOWN    0x0400
#define HX_PAD_LEFT    0x0200
#define HX_PAD_RIGHT   0x0100
#define HX_PAD_A       0x0080
#define HX_PAD_X       0x0040
#define HX_PAD_L       0x0020
#define HX_PAD_R       0x0010
#define HX_PAD_DPAD    0x0F00
/* a mouse's, in hx_mouse_buttons (ports 1-2), when hx_mouse_present */
#define HX_MOUSE_RIGHT 0x0080
#define HX_MOUSE_LEFT  0x0040

u32  hx_ticks(void);                  /* microseconds: the counter's low 32 bits */
void hx_ticks64(u32 *hi, u32 *lo);        /* core 0.57+: 48 bits counted (8.9 years), hi < 65536 */
extern u32 hx_vblank_ticks;           /* the count at the latest vblank */

/* (The staging copier, F1 -- hx_stage_fetch, hx_stage_setup and
 * hx_stage_upload, cores 0.31-0.36 -- is gone with rev 0.37: both FMV modes
 * read the stream port. The vblank handler's staged upload is still there,
 * from PSRAM or WRAM: the text layer's shadow mode uses it.) */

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
 *    hx_frame_end();               GO: the engine copies the table in 10.7 us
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
/* ---- the PSRAM window (core rev 0.51): which 2 MB the 65816 and DMA see at
 *  $E0-$FF. HX_WIN_OWN is that range's own memory and the value after reset;
 *  A-D are the upper 8 MB. A store is the whole switch: nothing moves, so a
 *  window keeps what was put in it. Switch between frames, never with a vblank
 *  list or a playing stream still pointing into the old one. Anything that
 *  must survive a switch lives below $E0. Text and C globals do. A 2M ROM
 *  fills the banks below $E0, so it gets no window and these aren't defined.
 *
 *    HX_WIN = HX_WIN_B;
 *    hx_asset_load("a.bin", HX_WIN_PSRAM(HX_WIN_B), len);    (any window: loads don't look)
 * ---- */
#if !defined(HX_ROM_BANKS) || HX_ROM_BANKS <= 16
#define HX_WINDOWS
#define HX_WIN         (*(volatile u8 *)0x003CD0)
#define HX_WIN_OWN     1
#define HX_WIN_A       4
#define HX_WIN_B       5
#define HX_WIN_C       6
#define HX_WIN_D       7
#define HX_WIN_PSRAM(w) ((u32) (w) << 21)       /* where that window is in PSRAM */
#endif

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
#define HX_AE_HAS_MODES   0x40   /* core rev 0.52: the shuffle and direct sorts are built in (build-fpga -SortModes) */
#define HX_AE_HAS_COLLIDE 0x80   /* and the collider (-Collide). Without it, the results are the header alone */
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
 *  The builds compile C with -mhx422 (816-tcc fork), so C's own `a * b`
 *  uses it too: a vblank callback written in C mustn't multiply (or build
 *  with -NoHwMul).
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
 *  NOT IN THE RELEASED CORE: a core built with it (tools/build-fpga.ps1 -M7)
 *  lost text writes on the cart. Without it, $3CC0 reads $80. The PPU's own
 *  mode 7 works as on any SNES.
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

/* ---- the PPU's memories (hxrt/gfx.asm) ----
 *  DMA now, on channel 1. Only while the PPU is idle: in forced blank, or in
 *  vblank for as much as it holds (about 6 KB). src is any ROM, PSRAM or WRAM
 *  address: (u32) of a pointer, or hx_psram_ptr's. A file: hx_load_vram.
 */
void hx_vram(u16 vaddr, u32 src, u16 len);        /* to VRAM word address vaddr */
void hx_vram_zero(u16 vaddr, u16 len);            /* len bytes of zero, by DMA, in forced blank */
void hx_cgram(u16 index, u32 src, u16 len);       /* to the palette at colour index */

/* ---- the video queue (hxrt/gfx.asm) ----
 *  DMAs the vblank handler runs at the next waited vblank, straight after
 *  OAM, then the scroll, together. While a release has PSRAM the list waits,
 *  and hx_vq_begin returns 1 until it has gone. Build one list a frame, and
 *  keep it inside vblank: hx_vq_end_line is the scanline it finished on, and
 *  225-261 is vblank. Not under an FMV.
 *
 *  Up to 8 DMAs of 256 bytes or more go first, then 6 columns, then 80
 *  others, and the order inside each group isn't the order they were added.
 *
 *    if (!hx_vq_begin()) {
 *        hx_vq_add(0x2000, block, 3072, 0x80);
 *        hx_vq_scroll(x, y, x, y);
 *        hx_vq_arm();
 *    }
 *    hx_wait_vblank();
 */
#define HX_VQ_MAX    94
#define HX_VQ_WORDS  0x80    /* vmain: step a word */
#define HX_VQ_COLUMN 0x81    /* vmain: step 32 words, for a tilemap column; under 256 bytes */
u16  hx_vq_begin(void);                              /* 0, or 1: the last list is still waiting */
u16  hx_vq_add(u16 vaddr, u32 src, u16 len, u16 vmain);   /* 0, or 1: its group is full, or len is 0 */
void hx_vq_scroll(u16 bg1h, u16 bg1v, u16 bg2h, u16 bg2v);
void hx_vq_arm(void);                                /* last: the list goes at the next waited vblank */
u16  hx_vq_end_line(void);                           /* the scanline the last list finished on */

/* ---- text (hxrt/text.asm) ----
 *  BG1 in mode 0: a 32x28 grid of 8x8 characters, printable ASCII ($20-$7E;
 *  anything else prints as a space). x is the column 0-31, y the row 0-27.
 *  The tilemap is VRAM word $0000, the font word $1000-$12F7, palette 0.
 */
void hx_text_init(void);                          /* mode 0 + the font + a clear map; call in forced blank */
void hx_text_screen_on(void);                     /* BG1 on the main screen, full brightness */
void hx_text_print(u16 x, u16 y, const char *s);
void hx_text_hex8(u16 x, u16 y, u16 value);       /* two hex digits */
void hx_text_hex16(u16 x, u16 y, u16 value);      /* four hex digits */
void hx_text_dec2(u16 x, u16 y, u16 value);       /* two decimal digits, zero padded */
/* Print to a shadow tilemap in PSRAM ($FF:0000), DMA'd to VRAM by the vblank
 * handler: no forced blank needed to print with the screen on. Call after
 * hx_text_init; needs hx_init (the handler) and a lean core. */
void hx_text_shadow_on(void);
/* A fatal error: a plain text screen, whatever the screen was doing, with
 * what (one line) and STATUS and the status in hex
 * (HX_ST_*, or any number of the game's), then a stop. Interrupts and
 * HDMA go off; sound plays on. Works without the HX-422 too. */
void hx_fail(const char *what, u16 status);
#define HX_MUST(call, what) do { u16 hx_st = (call); if (hx_st) hx_fail(what, hx_st); } while (0)
#endif /* HX422_H */
