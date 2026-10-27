/* ============================================================
 *  hx_audio.h -- the HX-422 lean-audio library: include this one.
 *
 *    hx_cmd.h     commands to the ARM, WAV info, asset loads into PSRAM
 *                 and where to put them (hx_psram_alloc)
 *    hx_bank.h    the second bus's layout and its SFX bank (the arena)
 *    hx_sfx.h     sound effects, voices, pitch, volume and pan
 *    hx_stream.h  music (head + ring) and voice lines (from any frame)
 *    hx_frame.h   the frame calls, the data region's loads and copies, collision
 *    hx_fx.h      the echo and the reverb on the mix (core rev 0.49+)
 *
 *  Needs core rev 0.30+ and firmware 20261010105227+ (voice lines from a
 *  frame).
 *
 *  START-UP: hx_boot(0), once, first thing in main (after the text layer,
 *  if the game shows a failure with it). It wakes the console's DSP (the
 *  console keeps cartridge audio muted until its own DSP is up), then sets
 *  up the mixer, the bank, the handles and the effects. Calling it again
 *  does nothing. A game that runs its own SPC-700 driver passes
 *  HX_BOOT_OWN_APU and uploads the driver after: hx_boot's wake program
 *  never hands the APU back, and the driver must bring the DSP up itself.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef HX_AUDIO_H
#define HX_AUDIO_H

#include "hx_stream.h"
#include "hx_frame.h"
#include "hx_fx.h"

#define HX_BOOT_OWN_APU  0x0001  /* the game uploads its own SPC driver: no DSP wake */

u16 hx_boot(u16 flags);         /* HX_OK, or HX_ST_CORE: no HX-422 core, or one older than rev 0.30 */

#endif
