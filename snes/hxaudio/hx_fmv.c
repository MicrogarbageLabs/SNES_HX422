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

extern hx_wav hx_mus;                    /* hx_stream.c */

#define HD        44u                    /* the header: RIFF 12 + "fmt " 24 + chunk 8 */
#define HD_LOAD   4352UL                 /* header + both maps (maps end at 4268) */
#define REC_BYTES 26112UL

#define REG(a)    (*(volatile u8 *)(a))
#define REGW(a)   (*(volatile u16 *)(a))

static u8 *hd;

static u16 rd16(u16 at) { return (u16)hd[at] | ((u16)hd[at + 1] << 8); }
static u32 rd32(u16 at) { return (u32)rd16(at) | ((u32)rd16(at + 2) << 16); }

/* one general DMA on channel 7 (A to B): the setup's only DMA user */
static u8 zero;
static void dma7(u8 mode, u8 breg, u32 src, u16 len) {
    REG(0x004370) = mode;
    REG(0x004371) = breg;
    REGW(0x004372) = (u16)src;
    REG(0x004374) = (u8)(src >> 16);
    REGW(0x004375) = len;
    REG(0x00420B) = 0x80;
}

/* forced blank throughout: VRAM, CGRAM, OAM and the BG registers */
static void ppu_setup(u16 maps) {
    u16 i;
    u32 zsrc, msrc;
    zero = 0;
    zsrc = (u32)&zero;                   /* bank 0 low RAM: 816-tcc keeps it */
    /* 816-tcc drops the bank of HX_FMV_HDR + maps in one expression */
    msrc = HX_FMV_HDR;
    msrc += maps;

    REG(0x002100) = 0x80;
    REG(0x00420C) = 0;                   /* no HDMA */
    REG(0x002105) = 0x01;                /* mode 1 */
    REG(0x002106) = 0;
    REG(0x002107) = (u8)hx_fmv_flip[0];  /* show the even buffer: black */
    REG(0x00210B) = (u8)(hx_fmv_flip[0] >> 8);
    REG(0x00212C) = 0x01;                /* BG1 only (OBJ: subtitles, later) */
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

    REG(0x002115) = 0x80;                /* all 64 KB of VRAM: zero */
    REGW(0x002116) = 0;
    dma7(0x09, 0x18, zsrc, 0);
    REGW(0x002116) = rd16(HD + 80 + 6);  /* the static maps */
    dma7(0x01, 0x18, msrc, 2048);
    REGW(0x002116) = rd16(HD + 80 + 16 + 6);
    dma7(0x01, 0x18, msrc + 2048UL, 2048);
    REG(0x002121) = 0;                   /* CGRAM: black */
    dma7(0x08, 0x22, zsrc, 512);
    REGW(0x002102) = 0;                  /* every sprite off screen */
    for (i = 0; i < 128; i++) {
        REG(0x002104) = 0; REG(0x002104) = 0xF0; REG(0x002104) = 0; REG(0x002104) = 0;
    }
    for (i = 0; i < 32; i++) REG(0x002104) = 0;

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

/* the header's version: 2 = the 200 mode, 3/4 = 192hq (hx_fmv2.c) */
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
    if (!hx_sig_ok || hx_core_rev < 33) return HX_ST_CORE;
    hx_music_stop();
    hx_cmd_wait();
    v = version(path);
    if (v == 0) return hx_cmd_status;
    if (v == 2) {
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

static u16 play200(const char *path, u16 audio);

u16 hx_fmv_play(const char *path, u16 sub, u16 audio) {
    u16 st;
    st = hx_fmv_info(path);
    if (st) return st;
    if (hx_fmv_mode == HX_FMV_192HQ) return hx_fmv2_play(path, sub, audio);
    return play200(path, audio);
}

/* the 200 mode: one 4bpp layer (tools/hx422_fmvpack.c); hx_fmv_info has
 * just loaded and checked the version and the soundtracks */
static u16 play200(const char *path, u16 audio) {
    u16 st, p, v, maps;
    u32 frames, recoff, track;

    hx_fmv_frames = 0; hx_fmv_shown = 0; hx_fmv_skipped = 0;
    hx_fmv_stalls = 0; hx_fmv_waits = 0; hx_fmv_quit = 0;
    hd = (u8 *)0x400000UL;               /* = HX_FMV_HDR; assigned here, not in a static */

    if (hd[36] != 'h' || hd[37] != 'x' || hd[38] != 'f' || hd[39] != 'v'
        || hd[HD] != 'H' || hd[HD + 1] != 'X' || hd[HD + 2] != 'F' || hd[HD + 3] != 'V'
        || rd16(HD + 4) != 2 || rd16(HD + 8) != 240 || rd16(HD + 10) != 200
        || rd32(HD + 20) != REC_BYTES || rd16(HD + 74) != 8704) return HX_ST_FORMAT;
    frames = rd32(HD + 16);
    if (!frames || frames > 65000UL) return HX_ST_FORMAT;
    recoff = rd32(HD + 24);
    maps = (u16)rd32(HD + 28);
    if (maps + 4096 > (u16)HD_LOAD) return HX_ST_FORMAT;

    hx_fmv_frames = (u16)frames;
    hx_fmv_spf = (u16)rd32(HD + 36);
    for (p = 0; p < 2; p++) {
        for (v = 0; v < 3; v++) {
            hx_fmv_vmt[p * 3 + v] = rd16(HD + 80 + p * 16 + v * 2);
            hx_fmv_vmm[p * 3 + v] = rd16(HD + 80 + p * 16 + 6) + rd16(HD + 48 + v * 8 + 4);
        }
        hx_fmv_flip[p] = (u16)hd[HD + 88 + p * 16] | ((u16)hd[HD + 89 + p * 16] << 8);
    }
    for (v = 0; v < 3; v++) hx_fmv_mlen[v] = rd16(HD + 48 + v * 8 + 6);

    ppu_setup(maps);                     /* uses the header: before the ring overwrites it */

    /* the ring goes over the voice ring and the SFX bank: everything but the
     * music stops, and the bank's sounds are gone */
    hx_line_stop();
    hx_keyoff(0xFFFC);
    hx_bank_reset();

    /* the soundtrack: the same file's data chunk, or a language's (a track
     * past the last plays the last), through the music lane */
    if (audio >= hx_fmv_naudio) audio = hx_fmv_naudio - 1;
    track = 0;
    if (audio) track = rd32((u16)rd32(HD + 118) + 32 + audio * 4);
    hx_fmv_aud = audio; hx_fmv_naud = hx_fmv_naudio;      /* for the loop's Up/Down */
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

    hx_fmv_ring = HX_FMV_RING;
    hx_fmv_nring = HX_FMV_RECS;
    hx_fmv_prefill = HX_FMV_RECS;        /* a full ring before frame 0 */
    if (hx_fmv_prefill > hx_fmv_frames) hx_fmv_prefill = hx_fmv_frames;
    hx_fmv_keys = hx_music_keys();

    hx_cmd_path(path);
    hx_cmd_put32(4, recoff);
    hx_cmd_put24(8, HX_FMV_RING);
    hx_cmd_put24(11, REC_BYTES);
    HX_BLK(19) = HX_FMV_RECS;
    HX_BLK(21) = 0;                      /* the soundtrack switch count */
    hx_cmd_put32(24, frames);
    st = hx_fmv_run();

    for (v = 0; v < 3; v++) hx_wait_vblank();   /* the last frame's sound */
    hx_music_stop();
    hx_cmd_wait();
    return st;
}
