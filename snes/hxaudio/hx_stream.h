/* ============================================================
 *  hx_stream.h -- music (lane 0) and voice lines (lane 1), streamed
 *  from WAV files on the card by the ARM into rings on the second bus.
 *
 *  MUSIC: 16-bit PCM, stereo or mono, any rate (44.1 kHz stereo is the
 *  plan). hx_music_load reads the file's first 80 KB into the head, so
 *  hx_music_play starts on the frame it's called; the ARM opens the file
 *  while the head plays.
 *
 *  The loop is in the WAV: the first loop of its smpl chunk (hx-loop writes
 *  one). The song plays its intro, runs to the loop's end, and goes back to
 *  the loop's start, sample-exact (the ARM writes the seam into the ring);
 *  anything after the loop's end isn't played. With no smpl chunk the whole
 *  track loops. A loop must end past the head, about half a second in.
 *  To play once, or to set the loop in code: hx_music_load_at(path, HX_NO_LOOP,
 *  0UL) or hx_music_load_at(path, frame, 0UL), which loops from frame to the end.
 *
 *  VOICE LINES: mono PCM (16- or 8-bit), any rate (22 kHz is the plan),
 *  no head. hx_line_prepare opens the file at any frame and the ring
 *  fills in the background; once hx_line_ready says so, hx_line_play
 *  starts it on that very frame -- the cue for an action, or a text box.
 *  Call hx_line_update once a frame while a line is out: it keeps the
 *  position and stops the voice at the end of the file.
 *
 *  hx_line_pos is the frame of the FILE being heard, wherever the line
 *  started: a mouth, subtitles or an animation can run from it alone.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef HX_STREAM_H
#define HX_STREAM_H

#include "hx_sfx.h"

#define HX_NO_LOOP    0xFFFFFFFFUL
#define HX_LOOP_FILE  0xFFFFFFFEUL   /* the WAV's smpl chunk, else the whole track */

/* ---- music ---- */
u16  hx_music_load(const char *path);   /* the head, looping as the WAV says; blocks */
u16  hx_music_load_at(const char *path, u32 loop_frame, u32 track);  /* a loop in code; track: another soundtrack in the file, at that offset (0 = its own) */
u16  hx_music_play(void);       /* from the head, at once; the open runs on */
u16  hx_music_cue(void);        /* hx_music_play without the key-on */
u16  hx_music_keys(void);       /* the voices to key on after hx_music_cue */
void hx_music_stop(void);
void hx_music_volume(u16 vol);  /* 0-511 */
u16  hx_music_playing(void);
u16  hx_music_underruns(void);  /* saturating at $FF: must stay 0 */

/* ---- voice lines ---- */
#define HX_LINE_IDLE       0
#define HX_LINE_PREPARING  1    /* the ARM is opening and filling */
#define HX_LINE_READY      2    /* hx_line_play starts it this frame */
#define HX_LINE_PLAYING    3
#define HX_LINE_DONE       4    /* played to the end; voice stopped */
#define HX_LINE_FAILED     5    /* the open failed: hx_line_error() says why */

u16  hx_line_prepare(const char *path, u32 from_frame);  /* WAV info blocks; the fill doesn't */
u16  hx_line_ready(void);       /* 1 when hx_line_play would start it */
u16  hx_line_play(void);        /* HX_OK, or HX_ST_NOTREADY */
u16  hx_line_update(void);      /* once a frame: the state */
u32  hx_line_pos(void);         /* the file frame being heard */
u32  hx_line_frames(void);      /* the file's length in frames */
void hx_line_stop(void);
void hx_line_volume(u16 vol, s16 pan);
u16  hx_line_error(void);
u16  hx_line_underruns(void);   /* saturating at $FF: must stay 0 */

#endif
