/* ============================================================
 *  hx_fmv.c -- the FMV player's setup: read the .hxv header, set the
 *  PPU up for the clip, cue the soundtrack, and hand over to the frame
 *  loop in hxrt/fmv.asm.
 *
 *  The header (hx422_fmvpack.c) gives everything the loop needs: where
 *  the records are, the VRAM address of each part for each buffer, the
 *  map bytes per part, and the two flips. Nothing about the VRAM plan is
 *  repeated here.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx_audio.h"
#include "hx_audio_hw.h"
#include "hx_internal.h"
#include "hx_fmv.h"
#include "hx_fmv2.h"

/* hxrt/fmv.asm */
extern u16 hx_fmv_spf, hx_fmv_nring, hx_fmv_prefill, hx_fmv_keys;
extern u16 hx_fmv_aud, hx_fmv_naud;     /* the soundtrack playing (Up/Down change it) */
extern u32 hx_fmv_aoff[8];
extern u32 hx_fmv_ring;
extern u16 hx_fmv_vmt[6], hx_fmv_vmm[6], hx_fmv_mlen[3], hx_fmv_flip[2];
extern u16 hx_fmv_timeout;
u16 hx_fmv_run(void);
void hx_fmvbg_begin(void);                /* the background engine (fmv.asm) */
void hx_fmvbg_end(void);
extern u16 hx_fmvbg_on;
extern u16 hx_fv2_zero;                  /* a zero byte in bank-0 low RAM (fmv2.asm) */

extern hx_wav hx_mus;                    /* hx_stream.c */

#define HD        44u                    /* the header: RIFF 12 + "fmt " 24 + chunk 8 */
#define HD_LOAD   4352UL                 /* header + both maps (maps end at 4268) */
#define REC_BYTES 25088UL                /* a record in the file and the ring: 49 sectors */
#define PAY_BYTES 25056u                 /* what the stream port reads of it */

#define REG(a)    (*(volatile u8 *)(a))
#define REGW(a)   (*(volatile u16 *)(a))

static u8 *hd;

static u16 rd16(u16 at) { return (u16)hd[at] | ((u16)hd[at + 1] << 8); }
static u32 rd32(u16 at) { return (u32)rd16(at) | ((u32)rd16(at + 2) << 16); }

/* one general DMA on channel 7 (A to B): the setup's only DMA user */
static void dma7(u8 mode, u8 breg, u32 src, u16 len) {
    REG(0x004370) = mode;
    REG(0x004371) = breg;
    REGW(0x004372) = (u16)src;
    REG(0x004374) = (u8)(src >> 16);
    REGW(0x004375) = len;
    REG(0x00420B) = 0x80;
}

/* forced blank throughout: VRAM, CGRAM, OAM and the BG registers */
/* bg: under a game (hx_fmv_start). Then VRAM $6000-$7FFF (OBJ tiles), CGRAM
 * 128-255 (OBJ palettes), OBSEL and OAM stay the game's, and TM shows OBJ. */
static void ppu_setup(u16 maps, u16 bg) {
    u16 i;
    u32 zsrc, msrc;
    /* the clears read one zero byte, in bank-0 low RAM: PVSnesLib's 816-tcc
     * builds (u32)& by sign-extending the address instead of taking the bank
     * (a .bss byte came out as $00:2xxx, open bus: the clear filled VRAM with
     * noise). Our fork takes the bank; the byte stays put for either. */
    hx_fv2_zero = 0;
    zsrc = (u32)&hx_fv2_zero;
    /* PVSnesLib's 816-tcc drops the bank of HX_FMV_HDR + maps in one expression */
    msrc = HX_FMV_HDR;
    msrc += maps;

    REG(0x002100) = 0x80;
    REG(0x00420C) = 0;                   /* no HDMA */
    REG(0x002105) = 0x01;                /* mode 1 */
    REG(0x002106) = 0;
    REG(0x002107) = (u8)hx_fmv_flip[0];  /* show the even buffer: black */
    REG(0x00210B) = (u8)(hx_fmv_flip[0] >> 8);
    REG(0x00212C) = bg ? 0x11 : 0x01;    /* BG1, and the game's sprites under a game */
    REG(0x00212D) = 0;
    /* the side columns: a black tile is colour 0, and colour 0 shows the
     * backdrop, which is each frame's own CGRAM 0. The colour window
     * (window 1, x 8-247) forces the main screen black outside it. */
    REG(0x002123) = 0; REG(0x002124) = 0;
    REG(0x002125) = 0x20;                /* colour window: window 1 */
    REG(0x002126) = 8; REG(0x002127) = 247;
    REG(0x00212E) = 0; REG(0x00212F) = 0;
    REG(0x002130) = 0x70;                /* black outside it; no colour math */
    REG(0x002131) = 0; REG(0x002133) = 0;

    REG(0x002115) = 0x80;                /* VRAM: zero (all 64 KB, or the video's 48 KB) */
    REGW(0x002116) = 0;
    dma7(0x09, 0x18, zsrc, bg ? 0xC000 : 0);
    REGW(0x002116) = rd16(HD + 80 + 6);  /* the static maps */
    dma7(0x01, 0x18, msrc, 2048);
    REGW(0x002116) = rd16(HD + 80 + 16 + 6);
    dma7(0x01, 0x18, msrc + 2048UL, 2048);
    REG(0x002121) = 0;                   /* CGRAM: black (the BG half under a game) */
    dma7(0x08, 0x22, zsrc, bg ? 256 : 512);
    if (!bg) {
        REGW(0x002102) = 0;              /* every sprite off screen */
        for (i = 0; i < 128; i++) {
            REG(0x002104) = 0; REG(0x002104) = 0xF0; REG(0x002104) = 0; REG(0x002104) = 0;
        }
        for (i = 0; i < 32; i++) REG(0x002104) = 0;
    }

    i = rd16(HD + 112);                  /* scroll */
    REG(0x00210D) = (u8)i; REG(0x00210D) = (u8)(i >> 8);
    i = rd16(HD + 114);
    REG(0x00210E) = (u8)i; REG(0x00210E) = (u8)(i >> 8);
}

/* ---- which mode, and its tracks ---- */
u16 hx_fmv_mode, hx_fmv_nsub, hx_fmv_naudio;
char hx_fmv_subtag[8][5], hx_fmv_audtag[8][5];

static void clear_tags(void) {
    u16 k, j;
    for (k = 0; k < 8; k++)
        for (j = 0; j < 5; j++) { hx_fmv_subtag[k][j] = 0; hx_fmv_audtag[k][j] = 0; }
}

/* A 200 file's soundtracks: header +116 (0 in files made before them = 1),
 * the table at +118 (tags, then file offsets). Needs the header loaded. */
static u16 tracks200(void) {
    u16 k, j, tbl;
    clear_tags();
    hx_fmv_nsub = 0;                     /* the 200 mode has no subtitle layer */
    hx_fmv_naudio = hd[HD + 116];
    if (!hx_fmv_naudio) { hx_fmv_naudio = 1; return HX_OK; }
    if (hx_fmv_naudio > 8) return HX_ST_FORMAT;
    tbl = (u16)rd32(HD + 118);
    if (tbl + 64 > (u16)HD_LOAD) return HX_ST_FORMAT;
    for (k = 0; k < 8; k++)
        for (j = 0; j < 4; j++) hx_fmv_audtag[k][j] = (char)hd[tbl + k * 4 + j];
    return HX_OK;
}

/* the header's version: 5 = the 200 mode, 3/4 = 192hq (hx_fmv2.c). (2 was
 * the 200 mode for the staging copier, which is gone: re-encode those.) */
static u16 version(const char *path) {
    hd = (u8 *)0x400000UL;               /* = HX_FMV_HDR; assigned here, not in a static */
    if (hx_load(path, HX_FMV_HDR, 512UL)) return 0;
    if (hd[36] != 'h' || hd[37] != 'x' || hd[38] != 'f' || hd[39] != 'v'
        || hd[HD] != 'H' || hd[HD + 1] != 'X' || hd[HD + 2] != 'F' || hd[HD + 3] != 'V') return 1;
    return rd16(HD + 4);
}

u16 hx_fmv_info(const char *path) {
    u16 v, st, k, j;
    hx_fmv_mode = 0; hx_fmv_nsub = 0; hx_fmv_naudio = 0;
    if (!hx_sig_ok || hx_core_rev < 36) return HX_ST_CORE;   /* the stream port, both modes */
    hx_music_stop();
    hx_cmd_wait();
    v = version(path);
    if (v == 0) return hx_cmd_status;
    if (v == 5) {
        if (hx_load(path, HX_FMV_HDR, HD_LOAD)) return hx_cmd_status;
        hx_fmv_mode = HX_FMV_200;
        return tracks200();
    }
    if (v != 3 && v != 4) return HX_ST_FORMAT;
    st = hx_fmv2_info(path);
    if (st) return st;
    hx_fmv_mode = HX_FMV_192HQ;
    hx_fmv_nsub = hx_fmv2_nsub;
    hx_fmv_naudio = hx_fmv2_naudio;
    for (k = 0; k < 8; k++)
        for (j = 0; j < 5; j++) { hx_fmv_subtag[k][j] = hx_fmv2_subtag[k][j]; hx_fmv_audtag[k][j] = hx_fmv2_audtag[k][j]; }
    return HX_OK;
}

/* ---- the 200 mode: one 4bpp layer (tools/hx422_fmvpack.c) ---- */

static u32 p_frames, p_recoff;

/* Everything up to handing the clip to the ARM: the header (hx_fmv_info
 * has just loaded and checked it), the loop's tables, the PPU, and the
 * soundtrack cued. bg: under a game (hx_fmv_start). */
static u16 prep200(const char *path, u16 audio, u16 bg) {
    u16 st, p, v, maps;
    u32 track;

    hx_fmv_frames = 0; hx_fmv_shown = 0; hx_fmv_skipped = 0;
    hx_fmv_stalls = 0; hx_fmv_waits = 0; hx_fmv_quit = 0;
    hd = (u8 *)0x400000UL;               /* = HX_FMV_HDR; assigned here, not in a static */

    if (hd[36] != 'h' || hd[37] != 'x' || hd[38] != 'f' || hd[39] != 'v'
        || hd[HD] != 'H' || hd[HD + 1] != 'X' || hd[HD + 2] != 'F' || hd[HD + 3] != 'V'
        || rd16(HD + 4) != 5 || rd16(HD + 8) != 240 || rd16(HD + 10) != 200
        || rd32(HD + 20) != REC_BYTES || rd16(HD + 74) != PAY_BYTES) return HX_ST_FORMAT;
    p_frames = rd32(HD + 16);
    if (!p_frames || p_frames > 65000UL) return HX_ST_FORMAT;
    p_recoff = rd32(HD + 24);
    maps = (u16)rd32(HD + 28);
    if (maps + 4096 > (u16)HD_LOAD) return HX_ST_FORMAT;

    hx_fmv_frames = (u16)p_frames;
    hx_fmv_spf = (u16)rd32(HD + 36);
    for (p = 0; p < 2; p++) {
        for (v = 0; v < 3; v++) {
            hx_fmv_vmt[p * 3 + v] = rd16(HD + 80 + p * 16 + v * 2);
            hx_fmv_vmm[p * 3 + v] = rd16(HD + 80 + p * 16 + 6) + rd16(HD + 48 + v * 8 + 4);
        }
        hx_fmv_flip[p] = (u16)hd[HD + 88 + p * 16] | ((u16)hd[HD + 89 + p * 16] << 8);
    }
    for (v = 0; v < 3; v++) hx_fmv_mlen[v] = rd16(HD + 48 + v * 8 + 6);

    ppu_setup(maps, bg);                 /* uses the header: before the ring overwrites it */

    /* the ring goes over the voice ring and the SFX bank: everything but the
     * music stops, and the bank's sounds are gone */
    hx_line_stop();
    hx_keyoff(0xFFFC);
    hx_data_reset();                     /* and the copies still queued into it */

    /* the soundtrack: the same file's data chunk, or a language's (a track
     * past the last plays the last), through the music lane */
    if (audio >= hx_fmv_naudio) audio = hx_fmv_naudio - 1;
    track = 0;
    if (audio) track = rd32((u16)rd32(HD + 118) + 32 + audio * 4);
    hx_fmv_aud = audio; hx_fmv_naud = hx_fmv_naudio;      /* for Up/Down, or hx_fmv_set_audio */
    for (p = 0; p < 8; p++) hx_fmv_aoff[p] = 0;
    if (hx_fmv_naudio > 1)
        for (p = 0; p < hx_fmv_naudio; p++) hx_fmv_aoff[p] = rd32((u16)rd32(HD + 118) + 32 + p * 4);
    st = hx_music_load_at(path, HX_NO_LOOP, track);
    if (st) return st;
    if (hx_mus.rate != rd32(HD + 32) || hx_mus.channels != 2) return HX_ST_FORMAT;
    st = hx_music_cue();
    if (st) return st;
    st = hx_cmd_wait();                  /* the open, with its ring filled */
    if (st) { hx_music_stop(); return st; }

    /* the stream port reads the ring for the loop (core rev 0.36), as for
     * 192hq: each record's 25,056 B, the sector pad skipped */
    hx_fmv2_port(HX_FMV_RING, HX_FMV_RECS, (u16)REC_BYTES, PAY_BYTES);
    hx_fmv_ring = HX_FMV_RING;
    hx_fmv_nring = HX_FMV_RECS;
    hx_fmv_prefill = HX_FMV_RECS;        /* a full ring before frame 0 */
    if (hx_fmv_prefill > hx_fmv_frames) hx_fmv_prefill = hx_fmv_frames;
    hx_fmv_keys = hx_music_keys();

    hx_cmd_path(path);
    hx_cmd_put32(4, p_recoff);
    hx_cmd_put24(8, HX_FMV_RING);
    hx_cmd_put24(11, REC_BYTES);
    HX_BLK(19) = HX_FMV_RECS;
    HX_BLK(21) = 0;                      /* the soundtrack switch count */
    hx_cmd_put32(24, p_frames);
    return HX_OK;
}

static u16 play200(const char *path, u16 audio) {
    u16 st, v;
    st = prep200(path, audio, 0);
    if (st) return st;
    st = hx_fmv_run();                   /* one long release, to the end */
    for (v = 0; v < 3; v++) hx_wait_vblank();   /* the last frame's sound */
    hx_music_stop();
    hx_cmd_wait();
    return st;
}

/* Around every clip: the game's vblank callback off (it would write the
 * PPU under the player), the effects off (their lines are on the second
 * bus, under the ring); after it, both back as they were and the kept
 * copies restored (hx_bank_restore): the bank as the game left it. */
extern u8 hx_nmi_cb_on;                  /* isr.asm */
static u8 fmv_cb;                        /* the callback's state before the clip */
static u16 fmv_in;                       /* 1 between enter and leave */

static void fmv_enter(void) {
    if (fmv_in) return;
    fmv_in = 1;
    fmv_cb = hx_nmi_cb_on;
    hx_nmi_cb_on = 0;
    hx_fx_suspend();
}

static void fmv_leave(void) {
    if (!fmv_in) return;
    fmv_in = 0;
    hx_bank_restore();
    hx_fx_resume();
    hx_nmi_cb_on = fmv_cb;
}

/* Both players start by blanking the screen, at a vblank: the header and the
 * soundtrack's open are releases, and a release's stub paints the backdrop
 * (release.asm, COL_PARKED blue) while it's parked, so with the game's
 * screen still up a clip opened with blue flashes and the old picture's VRAM
 * changing under it. Nothing shows from here to the clip's first frame. */
static void blank(void) {
    hx_wait_vblank();
    REG(0x002100) = 0x80;
}

u16 hx_fmv_play(const char *path, u16 sub, u16 audio) {
    u16 st;
    fmv_enter();
    blank();
    st = hx_fmv_info(path);
    if (!st) {
        if (hx_fmv_mode == HX_FMV_192HQ) st = hx_fmv2_play(path, sub, audio);
        else st = play200(path, audio);
    }
    fmv_leave();
    return st;
}

/* ---- under a game: either mode ---- */

#define BG_MBOX(o) (*(volatile u8 *)(0x002BC0 + (o)))   /* op 18's mailbox */

static u16 bg_mode;                      /* the mode playing under the game */
static u16 bg_core;                      /* the 3D core fills the ring, not the ARM (hx_fmv_start_core) */
extern u16 hx_fmv_oamlo, hx_fmv_oamhi;   /* fmv.asm: what the window uploads */
u16 hx_fmv_sprites;                      /* 0 = HX_FMV_SPRITES */

#define D3(o) (*(volatile u8 *)(0x003CF0 + (o)))   /* the 3D core's delivery (hx_3d_if.v): +A on, +B-D the ring, +E its slots */

static u16 start(const char *path, u16 sub, u16 audio, u16 core) {
    u16 st, i;
    if (hx_fmvbg_on) return HX_ST_BADSTRM;        /* one at a time */
    fmv_enter();
    blank();
    st = hx_fmv_info(path);
    if (st) { fmv_leave(); return st; }
    /* consumed 0, no stop, track switches 0. Each by a constant address: a
     * loop's BG_MBOX(i) built the pointer from a 16-bit value, 816-tcc gave
     * it a garbage bank, and the last clip's stop flag stayed set, so a
     * second start closed at once (blank on the cart) */
    BG_MBOX(0) = 0; BG_MBOX(1) = 0; BG_MBOX(2) = 0; BG_MBOX(3) = 0;
    BG_MBOX(4) = 0; BG_MBOX(8) = 0; BG_MBOX(9) = 0; BG_MBOX(10) = 0;
    BG_MBOX(11) = 0; BG_MBOX(12) = 0; BG_MBOX(13) = 0; BG_MBOX(14) = 0;
    BG_MBOX(15) = 0;
    bg_mode = hx_fmv_mode;
    if (bg_mode == HX_FMV_192HQ) {
        hx_fv2_recs_want = core ? HX_3D_RECS : 0;
        st = hx_fmv2_prep(path, sub, audio);
        hx_fv2_recs_want = 0;
        BG_MBOX(3) = (u8)hx_fv2_sub;              /* the ARM swaps in this subtitle track */
        if (!st && hx_fv2_moon) st = HX_ST_FORMAT;   /* a 3D clip's moon takes VRAM a game owns */
        if (!st && hx_fv2_grad) st = HX_ST_FORMAT;   /* the sky's gradient: the standalone loop only (fmv2.asm) */
    } else {
        i = hx_fmv_sprites ? hx_fmv_sprites : HX_FMV_SPRITES;
        if (i > 128) i = 128;
        i = (i + 3) & ~3u;                         /* whole high-table bytes */
        hx_fmv_oamlo = i * 4; hx_fmv_oamhi = i / 4;
        st = prep200(path, audio, 1);
    }
    if (st) { fmv_leave(); return st; }
    bg_core = core;
    if (core) {
        /* the 3D core fills the ring and answers the mailbox's count itself: its ring, the
           player's count 0 (the mailbox above), then on */
        if (bg_mode != HX_FMV_192HQ) { hx_music_stop(); hx_cmd_wait(); fmv_leave(); return HX_ST_FORMAT; }
        D3(0xA) = 0;
        D3(0xB) = (u8)HX_FMV2_RING; D3(0xC) = (u8)(HX_FMV2_RING >> 8); D3(0xD) = (u8)(HX_FMV2_RING >> 16);
        D3(0xE) = HX_3D_RECS;
        D3(0xA) = (u8)core;
    } else {
        hx_cmd_submit(HX_OP_FMVBG);               /* no release: it opens and returns */
        st = hx_cmd_wait();
        if (st) { hx_music_stop(); hx_cmd_wait(); fmv_leave(); return st; }
    }
    if (bg_mode == HX_FMV_192HQ) hx_fv2bg_begin();   /* the IRQs take it from here */
    else hx_fmvbg_begin();
    return HX_OK;
}

u16 hx_fmv_start(const char *path, u16 sub, u16 audio) { return start(path, sub, audio, 0); }

u16 hx_fmv_start_core(const char *path, u16 mode) {
    if (REG(0x002808) != '3' || REG(0x002809) != 'D') return HX_ST_CORE;   /* not a 3D core */
    return start(path, HX_FMV_SUBS_OFF, 0, mode);
}

u16 hx_3d_scene_load(const char *path, u32 at) {
    u16 st;
    if (at & 0x7FF) return HX_ST_RANGE;           /* 2 KB units */
    hx_cmd_wait();
    hx_cmd_path(path);
    HX_BLK(20) = 1;                               /* buffered: any file offset */
    hx_cmd_put32(4, 0);
    hx_cmd_put24(8, at);
    hx_cmd_put24(11, 0x80000UL - at);             /* to the bus's end: the ARM stops at the file's */
    hx_cmd_submit(HX_OP_LOAD2);
    st = hx_cmd_wait();
    if (st && st != HX_ST_SHORT) return st;
    D3(0xF) = (u8)(at >> 11);
    return HX_OK;
}

u16 hx_fmv_running(void) { return hx_fmvbg_on; }

void hx_fmv_stop(void) {
    u16 i;
    if (bg_mode == HX_FMV_192HQ) {
        hx_fv2bg_end();                           /* at the next window, in its blank */
        hx_fmv2_unmask();
        if (bg_core) D3(0xA) = 0;                 /* the 3D core stops; the mailbox is the block's again */
        else BG_MBOX(2) = 1;                      /* the ARM closes the clip */
        REG(0x003C4D) = 0;                        /* the port: GRANT 0 */
    } else {
        hx_fmvbg_end();                           /* at the next window, in its blank: the engine off, NMI back */
        BG_MBOX(2) = 1;
        REG(0x003C4D) = 0;                        /* the port: GRANT 0 */
    }
    for (i = 0; i < 120 && BG_MBOX(15) == 1; i++) hx_wait_vblank();   /* the ARM has closed it: a new start can follow */
    hx_music_stop();
    hx_cmd_wait();
    fmv_leave();
}

void hx_fmv_set_audio(u16 track) {
    u32 off;
    if (bg_mode == HX_FMV_192HQ) {
        if (track >= hx_fv2_naud) track = hx_fv2_naud - 1;
        if (track == hx_fv2_aud) return;
        hx_fv2_aud = track;
        off = hx_fv2_aoff[track];
    } else {
        if (track >= hx_fmv_naud) track = hx_fmv_naud - 1;
        if (track == hx_fmv_aud) return;
        hx_fmv_aud = track;
        off = hx_fmv_aoff[track];
    }
    BG_MBOX(8) = (u8)off;                         /* its file offset, then the count */
    BG_MBOX(9) = (u8)(off >> 8);
    BG_MBOX(10) = (u8)(off >> 16);
    BG_MBOX(11) = (u8)(off >> 24);
    BG_MBOX(4) = BG_MBOX(4) + 1;
}

void hx_fmv_set_sub(u16 track) {
    if (bg_mode != HX_FMV_192HQ) return;
    if (track != HX_FMV2_SUBS_OFF && track >= hx_fv2_nsub) track = hx_fv2_nsub - 1;
    hx_fv2_sub = track;                           /* the engine tells the ARM, at the next window */
}

void hx_fmv_set_box(u16 on) {
    hx_fmv2_nobox = on ? 0 : 1;                   /* for the next play */
    if (hx_fmvbg_on && bg_mode == HX_FMV_192HQ) hx_fv2_box = on ? 1 : 0;   /* the engine takes it at the next frame */
}
