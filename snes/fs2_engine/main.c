/* ============================================================
 *  hx422_fs2 -- the two-layer FMV frame loop (hxrt/fmv2.asm) on the cart,
 *  on known data: everything the player does except the ARM and the
 *  soundtrack.
 *
 *  The second bus is filled with the self-test's address hash (as FS1),
 *  so record m's byte i is the hash of $28000 + (m mod 9) * 38,400 + i.
 *  The loop then plays 60 records through the real run table (the
 *  packer's, version 3) in test mode: an ideal ARM one ring ahead, every
 *  flip due, 180 refreshes. Each refresh has the general-DMA burst across
 *  line 0 with HDMA off, the channels primed by hand and HDMA started at
 *  line 35 behind a dummy line, the 4,096-byte siphon with channel 6's
 *  TM lines, and the CPU's TM writes on the refreshes without a siphon.
 *
 *  Then, in forced blank:
 *    VRAM     every run of the last two records (the last one's shared
 *             runs, both parities' own), byte for byte
 *    CGRAM    the last record's palette
 *    POPS     the port moved by exactly 60 x 38,368 bytes, 0 underruns
 *  and what the loop counted: LATE (bursts past line 16), SIPMISS
 *  (siphons dropped), and LINES, the most lines each burst took from
 *  line 209 (V1 and V2 9,648 B, V0 10,880 B; in time up to 69).
 *
 *  While it runs the screen shows the hash as pictures: noise, with the
 *  subtitle band switching on at line 177. That's expected.
 *
 *  Backdrop at the end: green PASS, red FAIL.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "hx_audio.h"
#include "hx_fmv2.h"
#include "build_id.h"

#define R8(a)  (*(volatile u8 *)(a))
#define R16(a) (*(volatile u16 *)(a))

#define REG_INIDISP  R8(0x002100)
#define REG_VMAIN    R8(0x002115)
#define REG_VMADD    R16(0x002116)
#define REG_CGADD    R8(0x002121)
#define REG_CGDATA   R8(0x002122)
#define REG_VMREADL  R8(0x002139)
#define REG_VMREADH  R8(0x00213A)
#define REG_CGREAD   R8(0x00213B)
#define REG_HDMAEN   R8(0x00420C)
#define REG_HVBJOY   R8(0x004212)

#define SR2_CMD      R8(0x003C70)
#define SR2_MODE     R8(0x003C71)
#define SR2_LEN      R8(0x003C72)
#define FS_STATUS    R8(0x003C4E)
#define FS_UND0      R8(0x003C54)
#define FS_UND1      R8(0x003C55)
#define FS_POPS0     R8(0x003C56)
#define FS_POPS1     R8(0x003C57)
#define FS_POPS2     R8(0x003C58)

#define FRAMES   60
#define NRING    9
#define RECDATA  38368u
#define RING     0x28000UL
#define STRIDE   38400u

u16 fails;
u16 bad_rec, bad_run, bad_idx, bad_exp, bad_got, have_bad;
u16 vidx, cur_rec, cur_run;
u16 vbad, cbad;
u8  hdr[256];

/* the packer's run table (tools/hx422_fmv2l_pack.c; dumped from a real
 * .hxv): offset, bytes, phase, target, VRAM even, VRAM odd */
static const u16 runs[12][6] = {
    {     0, 4096, 0, 0, 0x0000, 0x1680 },   /* S0 gray own, first half */
    {  4096, 8640, 1, 0, 0x2680, 0x5380 },   /* V1 4bpp */
    { 12736, 1008, 1, 0, 0x7540, 0x7540 },   /* V1 subtitle */
    { 13744, 4096, 2, 0, 0x0800, 0x1E80 },   /* S1 gray own, second half */
    { 17840, 8640, 3, 0, 0x3760, 0x6460 },   /* V2 4bpp */
    { 26480,  400, 3, 0, 0x7738, 0x7738 },   /* V2 subtitle */
    { 26880,  320, 3, 0, 0x7B60, 0x7B60 },
    { 27200,  288, 3, 0, 0x7F00, 0x7F00 },
    { 27488, 5760, 5, 0, 0x4840, 0x4840 },   /* V0 quarter 3, shared slot */
    { 33248, 1536, 5, 0, 0x7800, 0x7800 },   /* V0 BG1 map */
    { 34784,  256, 5, 1, 0x0000, 0x0000 },   /* V0 CGRAM */
    { 35040, 3328, 5, 0, 0x1000, 0x1000 }    /* V0 gray shared */
};
static const u8 ppu[16] = { 0x62, 0x64, 0x00, 0x01, 0x78, 0x7C, 16, 24,
                            0xF8, 0x03, 0xEF, 0x03, 0xD4, 0x03, 0x0F, 0x00 };

static void put16(u16 at, u16 v) { hdr[at] = (u8)v; hdr[at + 1] = (u8)(v >> 8); }

static void build_header(void) {
    u16 k, j;
    for (k = 0; k < 256; k++) hdr[k] = 0;
    put16(72, 12);
    for (k = 0; k < 12; k++) {
        put16(74 + k * 12, runs[k][0]);
        put16(76 + k * 12, runs[k][1]);
        hdr[78 + k * 12] = (u8)runs[k][2];
        hdr[79 + k * 12] = (u8)runs[k][3];
        put16(80 + k * 12, runs[k][4]);
        put16(82 + k * 12, runs[k][5]);
    }
    for (j = 0; j < 16; j++) hdr[240 + j] = ppu[j];
}

static void backdrop(u16 c) {
    while (REG_HVBJOY & 0x80) ;
    while (!(REG_HVBJOY & 0x80)) ;
    REG_CGADD = 0;
    REG_CGDATA = (u8)c;
    REG_CGDATA = (u8)(c >> 8);
}

/* the first VRAM word after setting VMADD reads back twice: discard one */
u16 vsink;
static void vram_read_at(u16 w) {
    REG_VMAIN = 0x80;
    REG_VMADD = w;
    vsink = REG_VMREADH;
}

/* compare n bytes (VRAM from the read address, or CGRAM from 0) with the
 * hash from second-bus page:lo on */
static u16 check(u16 n, u16 page, u16 lo, u16 cg) {
    u16 i, x, exp, e = 0;
    for (i = 0; i < n; i++) {
        if (cg) x = REG_CGREAD;
        else if (i & 1) x = REG_VMREADH;
        else x = REG_VMREADL;
        exp = (lo ^ page ^ (page >> 8)) & 0xFF;
        if (++lo == 256) { lo = 0; page++; }
        if (x != exp) {
            if (!have_bad) {
                have_bad = 1; bad_rec = cur_rec; bad_run = cur_run;
                bad_idx = i; bad_exp = exp; bad_got = x;
            }
            e++;
        }
    }
    return e;
}

/* run k of record m, wherever that record's parity put it */
static u16 check_run(u16 m, u16 k) {
    u32 a;
    u16 p = m & 1;
    a = (u32)(m % NRING) * STRIDE;
    a += RING;
    a += runs[k][0];
    cur_rec = m; cur_run = k;
    if (runs[k][3]) {
        REG_CGADD = 0;
        return check(runs[k][1], (u16)(a >> 8), (u16)a & 0xFF, 1);
    }
    vram_read_at(runs[k][4 + p]);
    return check(runs[k][1], (u16)(a >> 8), (u16)a & 0xFF, 0);
}

static u16 pops24lo(void) { return (u16)FS_POPS0 | ((u16)FS_POPS1 << 8); }

static void line(u16 r, const char *t, u16 ok) {
    hx_text_print(1, r, t);
    hx_text_print(28, r, ok ? "OK" : "NO");
    if (!ok) fails++;
}

int main(void) {
    u16 st, i, j, k, s, p0lo, p0hi, plo, phi, und;
    u32 want, got;

    hx_text_init();
    hx_text_print(1, 1, "FS2 FMV2 ENGINE");
    hx_text_print(22, 1, HX_BUILD);
    hx_text_screen_on();
    if (!hx_sig_ok || hx_core_rev < 36) {
        REG_INIDISP = 0x8F;
        hx_text_print(1, 3, "NEEDS CORE REV 0.36+   REV");
        hx_text_hex8(28, 3, hx_core_rev);
        REG_INIDISP = 0x0F;
        for (;;) ;
    }

    /* the second bus: the address hash, at the games' access length */
    SR2_LEN = 5;
    SR2_MODE = 0;
    SR2_CMD = 1;
    s = 0;
    for (j = 0; j < 40 && !s; j++)
        for (i = 0; i < 30000; i++)
            if (!(SR2_CMD & 0x01)) { s = 1; break; }
    if (!s || SR2_CMD != 0x04) {
        REG_INIDISP = 0x8F;
        hx_text_print(1, 3, "SELFTEST FAILED");
        REG_INIDISP = 0x0F;
        backdrop(0x001F);
        for (;;) ;
    }

    build_header();
    st = hx_fmv2_runs(hdr);
    hx_fmv2_ppu(hdr);                    /* forced blank from here */
    hx_fmv2_port(RING, NRING, STRIDE, RECDATA);
    hx_fv2_frames = FRAMES;
    hx_fv2_spf = 0;
    hx_fv2_keys = 0;
    hx_fv2_nring = NRING;
    hx_fv2_prefill = NRING;
    hx_fv2_test = 1;
    hx_fv2_ring = RING;
    hx_fv2_stride = STRIDE;
    hx_fv2_tmon = 0x03;                  /* the subtitle band on (BG1 + BG2) */
    p0lo = pops24lo();
    p0hi = FS_POPS2;
    if (st == HX_OK) hx_fv2_run();

    /* ---- check, in forced blank ---- */
    REG_INIDISP = 0x80;
    REG_HDMAEN = 0;
    vbad = 0;
    cbad = 0;
    if (st == HX_OK) {
        for (k = 0; k < 12; k++) {
            if (runs[k][3]) { cbad += check_run(FRAMES - 1, k); continue; }
            vbad += check_run(FRAMES - 1, k);
            if (runs[k][4] != runs[k][5]) vbad += check_run(FRAMES - 2, k);
        }
    }
    plo = pops24lo();
    phi = FS_POPS2;
    und = (u16)FS_UND0 | ((u16)FS_UND1 << 8);
    want = (u32)FRAMES * RECDATA;
    got = ((u32)phi << 16) | plo;
    got -= ((u32)p0hi << 16) | p0lo;
    got &= 0xFFFFFFUL;

    /* ---- back to text ---- */
    R8(0x002125) = 0; R8(0x002130) = 0; R8(0x002131) = 0;
    R8(0x00212D) = 0;
    R8(0x00210D) = 0; R8(0x00210D) = 0;
    R8(0x00210E) = 0xFF; R8(0x00210E) = 0x03;
    hx_text_init();
    hx_text_print(1, 1, "FS2 FMV2 ENGINE");
    hx_text_print(22, 1, HX_BUILD);
    line(3, "RUN TABLE", st == HX_OK);
    hx_text_print(1, 4, "SHOWN"); hx_text_hex16(8, 4, hx_fv2_shown);
    hx_text_print(14, 4, "OF"); hx_text_hex16(17, 4, FRAMES);
    line(4, "", hx_fv2_shown == FRAMES);
    hx_text_print(1, 5, "SKIP");  hx_text_hex16(6, 5, hx_fv2_skipped);
    hx_text_print(12, 5, "STALL"); hx_text_hex16(18, 5, hx_fv2_stalls);
    line(5, "", hx_fv2_skipped == 0 && hx_fv2_stalls == 0);
    hx_text_print(1, 6, "LATE");  hx_text_hex16(6, 6, hx_fv2_late);
    hx_text_print(12, 6, "SIPMISS"); hx_text_hex16(20, 6, hx_fv2_sipmiss);
    line(6, "", hx_fv2_late == 0 && hx_fv2_sipmiss == 0);
    hx_text_print(1, 7, "LINES V1"); hx_text_dec2(10, 7, hx_fv2_vmax[0]);
    hx_text_print(13, 7, "V2"); hx_text_dec2(16, 7, hx_fv2_vmax[1]);
    hx_text_print(19, 7, "V0"); hx_text_dec2(22, 7, hx_fv2_vmax[2]);
    line(7, "", hx_fv2_vmax[2] < 69 && hx_fv2_vmax[0] < 69 && hx_fv2_vmax[1] < 69);
    hx_text_print(1, 9, "VRAM BAD"); hx_text_hex16(10, 9, vbad);
    line(9, "", vbad == 0 && st == HX_OK);
    hx_text_print(1, 10, "CGRAM BAD"); hx_text_hex16(11, 10, cbad);
    line(10, "", cbad == 0 && st == HX_OK);
    hx_text_print(1, 11, "POPS"); hx_text_hex8(6, 11, (u16)(got >> 16)); hx_text_hex16(8, 11, (u16)got);
    hx_text_print(13, 11, "WANT"); hx_text_hex8(18, 11, (u16)(want >> 16)); hx_text_hex16(20, 11, (u16)want);
    line(11, "", got == want);
    hx_text_print(1, 12, "UNDERRUNS"); hx_text_hex16(11, 12, und);
    line(12, "", und == 0);
    if (have_bad) {
        hx_text_print(1, 14, "FIRST BAD REC"); hx_text_hex8(15, 14, bad_rec);
        hx_text_print(18, 14, "RUN"); hx_text_hex8(22, 14, bad_run);
        hx_text_print(1, 15, "AT"); hx_text_hex16(4, 15, bad_idx);
        hx_text_print(9, 15, "EXP"); hx_text_hex8(13, 15, bad_exp);
        hx_text_print(16, 15, "GOT"); hx_text_hex8(20, 15, bad_got);
    }
    hx_text_print(1, 17, "V0 10880 B IN THE LINES ABOVE");
    if (fails == 0) hx_text_print(1, 19, "FS2 PASS");
    else { hx_text_print(1, 19, "FS2 FAIL"); hx_text_hex16(10, 19, fails); }
    hx_text_screen_on();
    backdrop(fails ? 0x001F : 0x03E0);
    for (;;) ;
    return 0;
}
