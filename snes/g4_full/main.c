/* ============================================================
 *  hx422_g4 -- G4 gate ROM: the whole lean-audio core at once.
 *  Core rev 0.30+, firmware 20261010103122+ (round-robin loads; a line
 *  that ends drains into silence, so VOI UND counts only real starves).
 *
 *  The default second-bus layout, everything from plain files:
 *    $00000  music head, 80 KB   g3song.wav's first 464 ms
 *    $14000  music ring, 80 KB   lane 0, voices 0+1 (44.1 kHz stereo)
 *    $28000  voice ring, 20 KB   lane 1, voice 2 (22 kHz mono, no head)
 *    $2D000  SFX bank            g2bone/g2b8k/g2bpcm8.wav, voices 3-14,
 *                                laid end to end from WAVINFO's sizes
 *  and the console's own APU playing a 220 Hz tone underneath.
 *
 *    START   music: restart from the head
 *    A       the voice line: prepared (opened and pre-filled), then
 *            started. The MOUTH is driven only by the voice's position
 *            in the stream; it must open exactly when a syllable is heard
 *    B       one SFX, the next voice and the next of the three files
 *    X       SFX storm on/off: one every 6 frames, all twelve voices busy
 *    Y       load g4asset.bin (256 KB) into PSRAM at $D0:0000 through a
 *            release, while everything plays. The ARM tops the rings up
 *            every 32 KB: the music must not stop (MUS UND unchanged)
 *    SELECT  repeat the load every 2 s on/off
 *    L       APU tone on (it stays on)
 *
 *  Rows:
 *    PASS / PEAK  mixer clocks of 2,048; OVR overruns (must stay 00)
 *    MUS          lane 0: buffered frames, underruns, ARM refills
 *    VOI          lane 1: position, ms, underruns; MOUTH
 *    SFX          the active-voice mask
 *    LOAD         loads done, good, bad (spot-check), the last one's
 *                 time in ms, and music underruns during it (must be 00)
 *    BANK         the SFX bank re-summed every second by the core's
 *                 checksum engine: checks, mismatches (must stay 0000)
 *
 *  Text goes through the shadow tilemap (hx_text_shadow_on): no flicker.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "hx422_int.h"
#include "build_id.h"
#include "b2sum.h"

#define SR2_LEN       (*(volatile u8 *)0x003C72)

#define MX_VA         (*(volatile u8 *)0x003C90)
#define MX_D0         (*(volatile u8 *)0x003C91)
#define MX_D1         (*(volatile u8 *)0x003C92)
#define MX_D2         (*(volatile u8 *)0x003C93)
#define MX_D3         (*(volatile u8 *)0x003C94)
#define MX_ON_LO      (*(volatile u8 *)0x003C95)
#define MX_ON_HI      (*(volatile u8 *)0x003C96)
#define MX_OFF_LO     (*(volatile u8 *)0x003C97)
#define MX_OFF_HI     (*(volatile u8 *)0x003C98)
#define MX_CTRL       (*(volatile u8 *)0x003C99)
#define MX_MASTER_LO  (*(volatile u8 *)0x003C9A)
#define MX_MASTER_HI  (*(volatile u8 *)0x003C9B)
#define MX_OVERRUNS   (*(volatile u8 *)0x003C9C)
#define MX_PASSLEN_LO (*(volatile u8 *)0x003C9D)
#define MX_PASSLEN_HI (*(volatile u8 *)0x003C9E)

#define LN0_WR0  (*(volatile u8 *)0x003CA0)
#define LN0_RD0  (*(volatile u8 *)0x003CA3)
#define LN0_UND  (*(volatile u8 *)0x003CA6)
#define LN1_RD0  (*(volatile u8 *)0x003CAB)
#define LN1_UND  (*(volatile u8 *)0x003CAE)

#define OP_LOAD2      9
#define OP_SOPEN      10
#define OP_SCLOSE     11
#define OP_WAVINFO    13

#define K_A      0x0080
#define K_X      0x0040
#define K_L      0x0020
#define K_B      0x8000
#define K_Y      0x4000
#define K_SELECT 0x2000
#define K_START  0x1000

#define W16    (1UL << 24)
#define STEREO (1UL << 25)
#define LOOP   (1UL << 26)
#define STREAM (1UL << 27)
#define LANE1  (1UL << 28)
#define ADPCM  (1UL << 29)

#define STEP_44K  61656UL
#define STEP_22K  30826UL
#define STEP_11K  15413UL
#define STEP_8K   11185UL

#define HEAD_BASE   0x00000UL
#define HEAD_FRAMES 20480UL
#define HEAD_BYTES  81920UL
#define MRING_BASE  0x14000UL
#define MRING_FR    20480UL
#define MRING_BYTES 81920UL
#define LOOP_FRAMES 88200UL
#define VRING_BASE  0x28000UL
#define VRING_FR    10240UL           /* 20 KB of 22 kHz mono: 464 ms */
#define VRING_BYTES 20480UL
#define SFX_BASE    0x2D000UL

#define SYL_PERIOD  5513UL            /* g4voice.wav: 3,308 voiced + 2,205 silent */
#define SYL_ON      3308UL

static volatile u8 *blk;
u8 cmd_seq;
u16 peak, storm, storm_n, sfx_next, auto_load, auto_n, voice_on;
u16 loads, loads_ok, loads_bad, load_ms, load_und;
u16 bank_checks, bank_bad, bank_s1, bank_s2;
u32 data_off, sfx_end, voice_frames;
u32 f_at[3], f_n[3], f_step[3], f_ba[3];
u16 f_fmt[3];

static void vw(u16 v, u16 w, u32 val) {
    MX_VA = (u8)((v << 4) | w);
    MX_D0 = (u8)val; MX_D1 = (u8)(val >> 8); MX_D2 = (u8)(val >> 16);
    MX_D3 = (u8)(val >> 24);
}
static void keyon(u16 m)  { MX_ON_LO = (u8)m;  MX_ON_HI = (u8)(m >> 8); }
static void keyoff(u16 m) { MX_OFF_LO = (u8)m; MX_OFF_HI = (u8)(m >> 8); }

static void put_path(const char *s) {
    u16 i;
    for (i = 0; i < 31 && s[i]; i++) blk[32 + i] = (u8)s[i];
    for (; i < 32; i++) blk[32 + i] = 0;
}
static void put24(u16 at, u32 v) { blk[at] = (u8)v; blk[at + 1] = (u8)(v >> 8); blk[at + 2] = (u8)(v >> 16); }
static void put32(u16 at, u32 v) { put24(at, v); blk[at + 3] = (u8)(v >> 24); }
static u32 get32(u16 at) {
    return (u32)blk[at] | ((u32)blk[at + 1] << 8) | ((u32)blk[at + 2] << 16) | ((u32)blk[at + 3] << 24);
}
static u32 rd20(volatile u8 *p) { return (u32)p[0] | ((u32)p[1] << 8) | ((u32)(p[2] & 0x0F) << 16); }

static u16 post_wait(u16 op) {
    u32 t0;
    blk[3] = 0;
    blk[1] = (u8)op;
    cmd_seq = (u8)(blk[0] + 1);
    t0 = hx_ticks();
    blk[0] = cmd_seq;
    while (blk[2] != cmd_seq) if (hx_ticks() - t0 > 10000000UL) return 0xFF;
    return blk[3];
}

/* WAVINFO, then the data chunk to *at (buffered LOAD2); *at moves on */
static u16 load_sfx(u16 i, const char *name, u32 *at) {
    u16 st;
    u32 off, size, rate;
    put_path(name);
    st = post_wait(OP_WAVINFO);
    if (st) return st;
    off  = get32(4);
    size = get32(24);
    rate = (u32)blk[8] | ((u32)blk[9] << 8) | ((u32)blk[10] << 16);
    f_fmt[i] = blk[23];
    f_ba[i]  = (u32)blk[11] | ((u32)blk[12] << 8);
    f_n[i]   = get32(28);
    f_step[i] = (rate == 22050UL) ? STEP_22K : (rate == 11025UL) ? STEP_11K : STEP_8K;
    f_at[i]  = *at;
    put_path(name);
    blk[20] = 1;
    put32(4, off);
    put24(8, *at);
    put24(11, size);
    st = post_wait(OP_LOAD2);
    *at += (size + 3UL) & 0xFFFFFFFCUL;
    return st;
}

static void sfx_voice(u16 v, u16 i) {
    vw(v, 0, f_at[i] | (f_fmt[i] == 0x11 ? ADPCM : 0UL));
    vw(v, 1, f_n[i]);
    vw(v, 2, 0UL);
    vw(v, 3, f_step[i]);
    vw(v, 4, 70UL | (70UL << 16));
    vw(v, 5, f_ba[i]);
}

static void fire_sfx(void) {
    u16 v = 3 + sfx_next % 12;
    sfx_voice(v, sfx_next % 3);
    keyon((u16)(1u << v));
    sfx_next++;
}

/* ---- music: lane 0, the head, then the ring ---- */
static u16 music_start(void) {
    u16 st;
    keyoff(0x0003);
    blk[19] = 0; put24(11, 0UL); post_wait(OP_SCLOSE);
    vw(0, 0, HEAD_BASE | W16 | STEREO | STREAM);
    vw(0, 1, HEAD_FRAMES); vw(0, 3, STEP_44K); vw(0, 4, 200UL);
    vw(0, 5, MRING_BASE); vw(0, 6, MRING_FR);
    vw(1, 0, (HEAD_BASE + 2) | W16 | STEREO | STREAM);
    vw(1, 1, HEAD_FRAMES); vw(1, 3, STEP_44K); vw(1, 4, 200UL << 16);
    vw(1, 5, MRING_BASE + 2); vw(1, 6, MRING_FR);
    put_path("g3song.wav");
    blk[19] = 0;
    put32(4, HEAD_FRAMES);
    put24(8, MRING_BASE);
    put24(11, MRING_BYTES);
    blk[20] = 0;
    put32(24, LOOP_FRAMES);
    blk[3] = 0;
    blk[1] = OP_SOPEN;
    cmd_seq = (u8)(blk[0] + 1);
    blk[0] = cmd_seq;
    keyon(0x0003);                         /* at once: the head covers the open */
    {
        u32 t0 = hx_ticks();
        while (blk[2] != cmd_seq) if (hx_ticks() - t0 > 10000000UL) return 0xFF;
    }
    st = blk[3];
    return st;
}

/* ---- the voice line: lane 1, prepared, no head ---- */
static u16 voice_start(void) {
    u16 st;
    keyoff(0x0004);
    blk[19] = 1; put24(11, 0UL); post_wait(OP_SCLOSE);
    vw(2, 0, VRING_BASE | W16 | STREAM | LANE1);
    vw(2, 1, 0UL); vw(2, 3, STEP_22K); vw(2, 4, 230UL | (230UL << 16));
    vw(2, 5, VRING_BASE); vw(2, 6, VRING_FR);
    put_path("g4voice.wav");
    blk[19] = 1;
    put32(4, 0UL);
    put24(8, VRING_BASE);
    put24(11, VRING_BYTES);
    blk[20] = 0;
    put32(24, 0xFFFFFFFFUL);               /* no loop: a line plays once */
    st = post_wait(OP_SOPEN);               /* returns with the ring full */
    if (st == 0) { keyon(0x0004); voice_on = 1; }
    return st;
}

/* ---- the PSRAM asset load, through a release ---- */
static u8 apat(u32 i) { return (u8)(i * 13UL + (i >> 9)); }

static void asset_load(void) {
    u16 st, b, j, bad = 0;
    u8 u0;
    u32 t0, base, idx;
    volatile u8 *p;
    u0 = LN0_UND;
    t0 = hx_ticks();
    st = hx_load("g4asset.bin", 0x100000UL, 262144UL);   /* PSRAM $100000 = $D0:0000 */
    load_ms = (u16)((hx_ticks() - t0) / 1000UL);
    load_und = (u8)(LN0_UND - u0);
    loads++;
    if (st) { loads_bad++; return; }
    for (b = 0; b < 4; b++) {               /* every 257th byte of each bank */
        base = 0xD00000UL;
        base += (u32)b << 16;
        p = (volatile u8 *)base;
        for (j = 0; j < 65000; j += 257) {
            idx = (u32)b << 16;
            idx += j;
            if (p[j] != apat(idx)) bad++;
        }
    }
    if (bad) loads_bad++; else loads_ok++;
}

int main(void) {
    u16 nw, frame, pl, mouth, st;
    u32 at, vpos, ms, k;

    blk = (volatile u8 *)0x002B00UL;

    hx_text_init();
    if (hx_sig_ok) hx_text_shadow_on();
    hx_text_print(1, 1, "G4 BUILD");
    hx_text_print(10, 1, HX_BUILD);
    if (!hx_sig_ok || hx_core_rev < 30) {
        hx_text_print(1, 3, "NEEDS LEAN CORE 0 30 STOPPED");
        hx_text_print(1, 4, "CORE REV");
        hx_text_dec2(10, 4, hx_core_rev);
        hx_text_screen_on();
        for (;;) ;
    }
    hx_text_print(1, 3, "LOADING");
    hx_text_screen_on();

    hx_apu_init();
    SR2_LEN = 5;

    /* the music's data chunk, then its head */
    put_path("g3song.wav");
    st = post_wait(OP_WAVINFO);
    data_off = get32(4);
    put_path("g3song.wav");
    blk[20] = 0;
    put32(4, data_off);
    put24(8, HEAD_BASE);
    put24(11, HEAD_BYTES);
    st |= post_wait(OP_LOAD2);
    put_path("g4voice.wav");
    st |= post_wait(OP_WAVINFO);
    voice_frames = get32(28);

    at = SFX_BASE;
    st |= load_sfx(0, "g2bone.wav", &at);
    st |= load_sfx(1, "g2b8k.wav", &at);
    st |= load_sfx(2, "g2bpcm8.wav", &at);
    sfx_end = at;
    hx_text_print(1, 3, st ? "LOAD FAILED" : "READY      ");
    hx_text_hex8(13, 3, st);

    /* the bank's sums now; re-checked every second while everything runs */
    k = sfx_end - SFX_BASE;
    b2_sum(SFX_BASE, k);
    bank_s1 = b2_s1; bank_s2 = b2_s2;

    hx_text_print(1, 5,  "PASS      PEAK      OVR");
    hx_text_print(1, 6,  "MUS BUF       UND    REF");
    hx_text_print(1, 7,  "VOI POS        MS     UND");
    hx_text_print(1, 8,  "MOUTH");
    hx_text_print(1, 10, "SFX");
    hx_text_print(1, 11, "LOAD N    OK    BAD");
    hx_text_print(1, 12, "     MS        UND");
    if (b2_present()) hx_text_print(1, 13, "BANK CHK      BAD");
    else hx_text_print(1, 13, "BANK CHK N/A: NO CHECKSUM");   /* a core without -BringUp */
    hx_text_print(1, 16, "START MUSIC  A VOICE  L APU");
    hx_text_print(1, 17, "B SFX  X STORM");
    hx_text_print(1, 18, "Y LOAD  SELECT AUTO LOAD");

    MX_MASTER_LO = 0; MX_MASTER_HI = 1;
    MX_CTRL = 1;
    music_start();

    frame = 0;
    for (;;) {
        hx_wait_vblank();
        nw = hx_pad_new[0];
        if (nw & K_START) music_start();
        if (nw & K_A) voice_start();
        if (nw & K_B) fire_sfx();
        if (nw & K_X) storm ^= 1;
        if (nw & K_Y) asset_load();
        if (nw & K_SELECT) { auto_load ^= 1; auto_n = 0; }
        if (nw & K_L) hx_apu_tone();
        if (storm && ++storm_n >= 6) { storm_n = 0; fire_sfx(); }
        if (auto_load && ++auto_n >= 120) { auto_n = 0; asset_load(); }

        /* the voice line: where it is, and the mouth from that alone */
        vpos = rd20(&LN1_RD0);
        mouth = 0;
        if (voice_on) {
            if (vpos >= voice_frames) { keyoff(0x0004); voice_on = 0; }
            else {
                k = vpos;
                while (k >= SYL_PERIOD) k -= SYL_PERIOD;
                mouth = (k < SYL_ON);
            }
        }

        pl = (u16)MX_PASSLEN_LO | ((u16)MX_PASSLEN_HI << 8);
        if (pl > peak) peak = pl;
        frame++;

        if ((frame & 63) == 0 && b2_present()) {   /* the SFX bank, untouched? */
            k = sfx_end - SFX_BASE;
            b2_sum(SFX_BASE, k);
            bank_checks++;
            if (b2_s1 != bank_s1 || b2_s2 != bank_s2) bank_bad++;
        }

        hx_text_print(7, 8, mouth ? "OOOOO" : "-----");
        if ((frame & 7) == 0) {
            u32 wr = rd20(&LN0_WR0), rd = rd20(&LN0_RD0);
            hx_text_hex16(6, 5, pl);
            hx_text_hex16(16, 5, peak);
            hx_text_hex8(25, 5, MX_OVERRUNS);
            if (b2_present()) hx_text_hex16(9, 6, (u16)((wr - rd) & 0xFFFFUL));
            else hx_text_print(9, 6, "N/A ");   /* core 0.56: the write index reads back with -BringUp only */
            hx_text_hex8(19, 6, LN0_UND);
            hx_text_hex16(26, 6, (u16)get32(0x70));
            hx_text_hex8(9, 7, (u16)(vpos >> 16)); hx_text_hex16(11, 7, (u16)vpos);
            ms = vpos;
            ms *= 93UL;
            ms >>= 11;                      /* frames / 22.05 = ms */
            hx_text_hex16(19, 7, (u16)ms);
            hx_text_hex8(28, 7, LN1_UND);
            hx_text_hex8(6, 10, MX_ON_HI); hx_text_hex8(8, 10, MX_ON_LO);
            hx_text_hex16(8, 11, loads); hx_text_hex16(14, 11, loads_ok); hx_text_hex16(21, 11, loads_bad);
            hx_text_hex16(8, 12, load_ms); hx_text_hex8(19, 12, load_und);
            if (b2_present()) { hx_text_hex16(10, 13, bank_checks); hx_text_hex16(19, 13, bank_bad); }
        }
    }
    return 0;
}
