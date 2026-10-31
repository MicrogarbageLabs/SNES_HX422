/* ============================================================
 *  hx_stream.c -- music on lane 0 (voices 0-1), voice lines on lane 1
 *  (voice 2).
 *
 *  Music: the voices read the head from the second bus, then the ring,
 *  which the ARM fills from the frame just past the head. The open is
 *  submitted and the voices keyed on in the same call: the head is 464 ms
 *  of audio, far longer than the ARM takes to open and fill.
 *
 *  Voice lines: SOPENAT opens the file at the chosen frame and returns
 *  once the ring is full; the line is READY when that command is done.
 *  The mixer's read index counts from 0 at key-on and is 20 bits, so the
 *  position is kept here as a running total of its moves, read once a
 *  frame by hx_line_update.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx_audio.h"
#include "hx_audio_hw.h"
#include "hx_internal.h"

/* ---- music ---- */
hx_wav hx_mus;
char   hx_mus_path[32];
u32    hx_mus_loop, hx_mus_head_frames;
u32    hx_mus_track;                    /* another soundtrack's file offset; 0 = the WAV's own */
u16    hx_mus_loaded, hx_mus_playing, hx_mus_vol;

static void copy_path(char *to, const char *from) {
    u16 i;
    for (i = 0; i < 31 && from[i]; i++) to[i] = from[i];
    to[i] = 0;
}

static void music_gains(void) {
    if (hx_mus.channels == 2) {
        hx_vw(0, 4, (u32)hx_mus_vol);              /* left voice: left only */
        hx_vw(1, 4, (u32)hx_mus_vol << 16);        /* right voice: right only */
    } else {
        hx_vw(0, 4, hx_gains(hx_mus_vol, 0));
    }
}

u16 hx_music_load(const char *path) {
    return hx_music_load_at(path, HX_LOOP_FILE, 0UL);
}

/* track: the file offset of another soundtrack in the same file, with the
 * WAV's own format and length (an .hxv's language tracks); 0 = the WAV's
 * data chunk. The head comes from there too. */
u16 hx_music_load_at(const char *path, u32 loop_frame, u32 track) {
    u16 st;
    u32 fb, head;
    hx_music_stop();
    hx_mus_loaded = 0;
    st = hx_wav_info(path, &hx_mus);
    if (st) return st;
    hx_mus_track = track;
    if (track) hx_mus.data_off = track;
    if (hx_mus.fmt != HX_WAV_PCM || hx_mus.bits != 16
        || (hx_mus.channels != 1 && hx_mus.channels != 2)) return HX_ST_FORMAT;
    fb = (u32)hx_mus.channels * 2UL;
    head = HX_HEAD_BYTES;
    if (hx_mus.size <= head) return HX_ST_SHORT;   /* a song is longer than its head */
    /* 816-tcc inverts a 32-bit != inside && (it returned RANGE for
     * HX_NO_LOOP): nested ifs */
    if (loop_frame != HX_NO_LOOP) {
        if (loop_frame != HX_LOOP_FILE) {       /* that one's the firmware's to read */
            if (loop_frame >= hx_mus.frames) return HX_ST_RANGE;
        }
    }
    hx_cmd_wait();
    hx_cmd_path(path);
    HX_BLK(20) = 1;                               /* buffered: any file offset */
    hx_cmd_put32(4, hx_mus.data_off);
    hx_cmd_put24(8, HX_HEAD_BASE);
    hx_cmd_put24(11, head);
    hx_cmd_submit(HX_OP_LOAD2);
    st = hx_cmd_wait();
    if (st) return st;
    copy_path(hx_mus_path, path);
    hx_mus_loop = loop_frame;
    hx_mus_head_frames = head / fb;
    if (!hx_mus_vol) hx_mus_vol = 200;
    hx_mus_loaded = 1;
    return HX_OK;
}

/* Everything hx_music_play does but the key-on: the voices are set up and
 * the stream opened, so a caller that has to start the sound on an exact
 * frame (the FMV player, at the flip of frame 0) keys hx_music_keys() on
 * itself. */
u16 hx_music_cue(void) {
    u32 flags, step, ring_frames;
    u16 stereo;
    if (!hx_mus_loaded) return HX_ST_NOTREADY;
    hx_music_stop();
    stereo = (hx_mus.channels == 2);
    /* 816-tcc truncates a ?: of 32-bit constants to 16 bits: plain ifs */
    flags = HX_W0_16 | HX_W0_STREAM;
    if (stereo) flags |= HX_W0_STEREO;
    step = hx_rate_step(hx_mus.rate);
    ring_frames = HX_MRING_BYTES / ((u32)hx_mus.channels * 2UL);
    hx_vw(0, 0, HX_HEAD_BASE | flags);
    hx_vw(0, 1, hx_mus_head_frames);
    hx_vw(0, 3, step);
    hx_vw(0, 5, HX_MRING_BASE);
    hx_vw(0, 6, ring_frames);
    if (stereo) {
        hx_vw(1, 0, (HX_HEAD_BASE + 2UL) | flags);
        hx_vw(1, 1, hx_mus_head_frames);
        hx_vw(1, 3, step);
        hx_vw(1, 5, HX_MRING_BASE + 2UL);
        hx_vw(1, 6, ring_frames);
    }
    music_gains();
    hx_cmd_wait();                                /* hx_music_stop's close */
    hx_cmd_path(hx_mus_path);
    HX_BLK(19) = 0;                               /* lane 0 */
    hx_cmd_put32(4, hx_mus_head_frames);          /* the ring starts after the head */
    hx_cmd_put24(8, HX_MRING_BASE);
    hx_cmd_put24(11, HX_MRING_BYTES);
    HX_BLK(20) = 0;                               /* frame size from the WAV */
    hx_cmd_put32(24, hx_mus_loop);
    if (hx_mus_track) {                           /* another language (firmware 20261022+) */
        hx_cmd_put32(28, hx_mus_track);
        hx_cmd_submit(HX_OP_SOPENTK);
    } else {
        hx_cmd_submit(HX_OP_SOPEN);
    }
    hx_mus_playing = 1;
    return HX_OK;
}

u16 hx_music_keys(void) { return hx_mus.channels == 2 ? 0x0003 : 0x0001; }

u16 hx_music_play(void) {
    u16 st = hx_music_cue();
    if (st) return st;
    hx_keyon(hx_music_keys());                    /* now: the head covers the open */
    return HX_OK;
}

void hx_music_stop(void) {
    hx_keyoff(0x0003);
    hx_mus_playing = 0;
    hx_cmd_wait();
    HX_BLK(19) = 0;
    hx_cmd_put24(11, 0UL);
    hx_cmd_submit(HX_OP_SCLOSE);                  /* runs on; the next call waits */
}

void hx_music_volume(u16 vol) {
    hx_mus_vol = vol;
    if (hx_mus_loaded) music_gains();
}

u16 hx_music_playing(void) { return hx_mus_playing; }
u16 hx_music_underruns(void) { return HX_LN0_UND; }

/* ---- voice lines ---- */
hx_wav hx_lin;
u16    hx_lin_state, hx_lin_seq, hx_lin_err, hx_lin_vol, hx_lin_frame;
s16    hx_lin_pan;
u32    hx_lin_from, hx_lin_heard, hx_lin_rd;

static u32 lane1_rd(void) {
    return (u32)HX_LN1_RD0 | ((u32)HX_LN1_RD1 << 8) | ((u32)(HX_LN1_RD2 & 0x0F) << 16);
}

u16 hx_line_prepare(const char *path, u32 from_frame) {
    u16 st;
    u32 fb, w0;
    hx_line_stop();
    st = hx_wav_info(path, &hx_lin);
    if (st) { hx_lin_err = st; hx_lin_state = HX_LINE_FAILED; return st; }
    if (hx_lin.fmt != HX_WAV_PCM || hx_lin.channels != 1
        || (hx_lin.bits != 8 && hx_lin.bits != 16)) {
        hx_lin_err = HX_ST_FORMAT; hx_lin_state = HX_LINE_FAILED; return HX_ST_FORMAT;
    }
    if (from_frame >= hx_lin.frames) {
        hx_lin_err = HX_ST_RANGE; hx_lin_state = HX_LINE_FAILED; return HX_ST_RANGE;
    }
    fb = hx_lin.bits / 8;
    if (!hx_lin_vol) hx_lin_vol = 230;
    w0 = HX_VRING_BASE | HX_W0_STREAM | HX_W0_LANE1;
    if (hx_lin.bits == 16) w0 |= HX_W0_16;
    hx_vw(HX_V_LINE, 0, w0);
    hx_vw(HX_V_LINE, 1, 0UL);                     /* no head */
    hx_vw(HX_V_LINE, 3, hx_rate_step(hx_lin.rate));
    hx_vw(HX_V_LINE, 4, hx_gains(hx_lin_vol, hx_lin_pan));
    hx_vw(HX_V_LINE, 5, HX_VRING_BASE);
    hx_vw(HX_V_LINE, 6, HX_VRING_BYTES / fb);
    hx_cmd_wait();                                /* hx_line_stop's close */
    hx_cmd_path(path);
    HX_BLK(19) = 1;                               /* lane 1 */
    hx_cmd_put32(4, 0UL);                         /* no head: the ring starts at once */
    hx_cmd_put24(8, HX_VRING_BASE);
    hx_cmd_put24(11, HX_VRING_BYTES);
    HX_BLK(20) = 0;
    hx_cmd_put32(24, HX_NO_LOOP);                 /* a line plays once */
    hx_cmd_put32(28, from_frame);                 /* ...from here */
    hx_lin_seq = hx_cmd_submit(HX_OP_SOPENAT);
    hx_lin_from = from_frame;
    hx_lin_heard = 0;
    hx_lin_err = 0;
    hx_lin_state = HX_LINE_PREPARING;
    return HX_OK;
}

static void line_poll(void) {
    u16 st;
    if (hx_lin_state != HX_LINE_PREPARING) return;
    if (!hx_cmd_done(hx_lin_seq)) return;
    st = hx_cmd_status_of(HX_OP_SOPENAT);
    if (st) { hx_lin_err = st; hx_lin_state = HX_LINE_FAILED; }
    else hx_lin_state = HX_LINE_READY;
}

u16 hx_line_ready(void) {
    line_poll();
    return (u16)(hx_lin_state == HX_LINE_READY);
}

u16 hx_line_play(void) {
    line_poll();
    if (hx_lin_state != HX_LINE_READY) return HX_ST_NOTREADY;
    hx_lin_heard = 0;
    hx_lin_rd = 0;                                /* key-on starts the read index at 0 */
    hx_lin_frame = hx_frames;                     /* and the first update waits a frame */
    hx_keyon(1u << HX_V_LINE);
    hx_lin_state = HX_LINE_PLAYING;
    return HX_OK;
}

u16 hx_line_update(void) {
    u32 rd;
    line_poll();
    if (hx_lin_state != HX_LINE_PLAYING) return hx_lin_state;
    if (hx_frames == hx_lin_frame) return hx_lin_state;
    rd = lane1_rd();
    hx_lin_heard += (rd - hx_lin_rd) & 0xFFFFFUL;
    hx_lin_rd = rd;
    if (hx_lin_from + hx_lin_heard >= hx_lin.frames) {
        hx_keyoff(1u << HX_V_LINE);               /* the ARM fed silence past the end */
        hx_lin_state = HX_LINE_DONE;
    }
    return hx_lin_state;
}

u32 hx_line_pos(void) {
    u32 p = hx_lin_from + hx_lin_heard;
    if (p > hx_lin.frames) p = hx_lin.frames;
    return p;
}

u32 hx_line_frames(void) { return hx_lin.frames; }

void hx_line_stop(void) {
    hx_keyoff(1u << HX_V_LINE);
    hx_lin_state = HX_LINE_IDLE;
    hx_cmd_wait();
    HX_BLK(19) = 1;
    hx_cmd_put24(11, 0UL);
    hx_cmd_submit(HX_OP_SCLOSE);
}

void hx_line_volume(u16 vol, s16 pan) {
    hx_lin_vol = vol;
    hx_lin_pan = pan;
    hx_vw(HX_V_LINE, 4, hx_gains(vol, pan));
}

u16 hx_line_error(void) { return hx_lin_err; }
u16 hx_line_underruns(void) { return HX_LN1_UND; }
