/* ============================================================
 *  hx422emu.h -- the HX-422 cart on a PC: the lean core's devices and the
 *  ARM firmware's HX-422 service, as a DLL any SNES emulator can host.
 *
 *  The host (emu/bsnes-plus/hx422.cpp for bsnes-plus) routes these SNES
 *  addresses here, and nothing else:
 *
 *    $C0-$FF:0000-FFFF, $40-$7D:0000-FFFF,
 *    $00-$3F/$80-$BF:8000-FFFF          PSRAM (HiROM, as the lean core maps it)
 *    $00-$3F/$80-$BF:2800-3FFF          signature, command block, ISR block,
 *                                       the table at $3400, the register page
 *    $30-$3F/$B0-$BF:6000-7FFF          stream port ($33), engine images
 *
 *  hx422emu_read returns 0 when the cart doesn't drive the bus there (open
 *  bus: the host supplies the byte), 1 with *data set when it does.
 *
 *  Time: the host calls hx422emu_tick once per mixer pass, 46,875 a second
 *  (96 MHz / 2048), from its coprocessor thread. Each tick returns one
 *  output frame. The mixer itself runs on a worker thread the DLL owns, so
 *  the host's emulation loop never does the audio work; ticks return
 *  frames HX422EMU_LATENCY passes old, which is the worker's slack.
 *
 *  The SD card is a folder: a game's paths resolve in its ROM's folder,
 *  exactly as the firmware's sandbox does (no "..", no drive letters).
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef HX422EMU_H
#define HX422EMU_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(_WIN32) && !defined(HX422EMU_STATIC)
#  ifdef HX422EMU_BUILD
#    define HX422EMU_API __declspec(dllexport)
#  else
#    define HX422EMU_API __declspec(dllimport)
#  endif
#else
#  define HX422EMU_API
#endif

#define HX422EMU_ABI_MAJOR 1
#define HX422EMU_ABI_MINOR 0
#define HX422EMU_ABI ((HX422EMU_ABI_MAJOR << 16) | HX422EMU_ABI_MINOR)

#define HX422EMU_RATE    46875     /* mixer passes (and output frames) a second */
#define HX422EMU_LATENCY 512       /* passes between a pass and its frame coming out */

/* flags */
#define HX422EMU_F_BRINGUP   0x01  /* the core built with -BringUp: its read-backs and instruments */
#define HX422EMU_F_NOTHREAD  0x02  /* mix on the caller's thread (for comparing, or a debugger) */
#define HX422EMU_F_INSTANT   0x04  /* SD operations take no emulated time */
#define HX422EMU_F_LOOSE     0x08  /* don't poison PSRAM reads while the bus is released */

typedef struct {
    uint32_t abi;              /* HX422EMU_ABI */
    const uint8_t *rom;        /* the image the menu loaded (the .sfc, no copier header) */
    uint32_t rom_size;
    const char *rom_path;      /* its file: its folder is the game's SD folder */
    const char *card_root;     /* the card's root, where /sd2snes/fpga_hx422*.bi3 would be;
                                  NULL: the ROM's folder */
    uint32_t flags;
    void (*log)(const char *line);   /* NULL: stderr */
} Hx422Config;

HX422EMU_API uint32_t hx422emu_abi(void);
HX422EMU_API int      hx422emu_init(const Hx422Config *cfg);   /* 0 = OK */
HX422EMU_API void     hx422emu_shutdown(void);

/* The console's power-on and reset buttons. Power is a fresh cart; reset
 * is what the RESET line does to the core (the vector intercept disarms on
 * the RESET fetch anyway). */
HX422EMU_API void     hx422emu_power(void);
HX422EMU_API void     hx422emu_reset(void);

/* The SNES bus. read pops the stream port and latches the tick counter, as
 * the hardware's does; peek never has a side effect (a debugger's view). */
HX422EMU_API int      hx422emu_read(uint32_t addr, uint8_t *data);
HX422EMU_API int      hx422emu_peek(uint32_t addr, uint8_t *data);
HX422EMU_API void     hx422emu_write(uint32_t addr, uint8_t data);

/* One mixer pass of time. Returns the output frame (silence until the
 * mixer is enabled, as the DAC stage is). */
HX422EMU_API void     hx422emu_tick(int16_t *left, int16_t *right);

/* Once a video frame, for the title bar or a log: a short status line. */
HX422EMU_API const char *hx422emu_status(void);

#ifdef __cplusplus
}
#endif
#endif
