/* ============================================================
 *  hx_audio.h -- the HX-422 lean-audio library: include this one.
 *
 *    hx_cmd.h     commands to the ARM, WAV info, asset loads into PSRAM
 *    hx_bank.h    the second bus's layout and its SFX bank (the arena)
 *    hx_sfx.h     sound effects, voices, pitch, volume and pan
 *    hx_stream.h  music (head + ring) and voice lines (from any frame)
 *    hx_frame.h   the frame calls, the data region's loads and copies, collision
 *    hx_psfx.h    sound effects from PSRAM: a head in the data region, fed rings
 *
 *  Needs core rev 0.30+ and firmware 20261010105227+ (voice lines from a
 *  frame). Call hx_audio_init once, after hx_apu_init: the console keeps
 *  cartridge audio muted until its own DSP is up.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef HX_AUDIO_H
#define HX_AUDIO_H

#include "hx_stream.h"
#include "hx_frame.h"
#include "hx_audio_hw.h"         /* (the HX_PSFX_* macros use its registers) */
#include "hx_psfx.h"

u16 hx_audio_init(void);        /* HX_OK, or HX_ST_CORE on the wrong core */

#endif
