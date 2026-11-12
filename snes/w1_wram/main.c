/* ============================================================
 *  hx422_w1 -- W1: a program running from work RAM while the core reads
 *  PSRAM without a pause.
 *
 *  The 3D world map lives in PSRAM, always there, and the 3D core reads it
 *  all the time; so on the overworld the 65816 never touches PSRAM: its
 *  code and data are in work RAM (docs/3d-core.md, "Back to PSRAM"). What
 *  the cart has shown so far: a core's PSRAM read with the 65816 parked in
 *  a 40-byte loop for a few hundred microseconds (MV1), and that sharing
 *  the bus with a 65816 running from PSRAM kills it (T6). Not this: a
 *  program in work RAM running frames, its vblank handler going, the pads
 *  read, the PPU written, for minutes, while PSRAM is read back to back.
 *
 *  The test: 32 KB of a pattern in PSRAM ($41:0000). A frame loop in work
 *  RAM (extra.asm) runs 18,000 frames (5 minutes; START ends it sooner):
 *  it starts the mover again the moment a move ends (the same 32 KB into
 *  the cart SRAM), waits for the vblank's handler, reads the pad, writes
 *  the backdrop (it flickers while it runs). Then, back in ROM:
 *
 *    FRAMES   the frames the handler counted: 4650 (hex) if it ran its 5
 *             minutes
 *    JOBS     the moves started (a few a frame)
 *    TIME     the core's clock over the run, tenths of a second, and the frames' own: OK if
 *             they agree (the 65816 lost no frames)
 *    PSRAM    the pattern read back by the 65816: OK
 *    SRAM     the last move's copy, by the SRAM's checksum: OK (a core
 *             without the bring-up tools has no checksum: NO CHECK)
 *    STUCK    0: the last move ended
 *
 *  The same numbers go to the card as w1res.bin.
 *
 *  Pass: the text comes back (the 65816 is alive), ALL OK. A frozen or
 *  garbled screen during the run, or one that never comes back, is the
 *  answer too: then the world in PSRAM needs another way.
 *
 *  Runs on the game's own core (0.38 or later); a -BringUp core adds the
 *  SRAM's check.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "hx422_int.h"
#include "build_id.h"

#define REG(a)   (*(volatile u8 *)(a))

#define SRC      0x410000UL              /* PSRAM: $41:0000 */
#define DST      0x39000UL               /* cart SRAM: the data region */
#define NPAT     32768u
#define FRAMES   18000u

#define CK(o)    REG(0x003CB0 + (o))     /* the cart SRAM's checksum engine (bring-up cores) */

extern u8 w1_jobs[4];
extern u16 w1_pad;
extern u8 w1_stuck;
void w1_install(void);
void w1_run(u16 frames);

static u8 pat(u16 i) { return (u8)(i * 7u + (i >> 8) * 3u + 0x5Bu); }

static void halt(void) {
    for (;;) hx_wait_vblank();
}

int main(void) {
    u16 i, f0, f1, bad, s1, s2, w1, w2, ms, want, ok, sck = 0;
    u32 t0, t1;
    u8 *ps;

    hx_text_init();
    hx_text_print(1, 1, "HX422 W1 WORK RAM RUN");
    hx_text_print(23, 1, HX_BUILD);
    if (!hx_sig_ok || hx_core_rev < 38) {
        hx_text_print(1, 3, "NEEDS THE HX-422 CORE 0.38");
        hx_text_screen_on();
        halt();
    }
    hx_text_print(1, 3, "THE 65816 RUNS FROM WORK RAM");
    hx_text_print(1, 4, "WHILE THE MOVER READS PSRAM.");
    hx_text_print(1, 6, "5 MINUTES. START ENDS IT.");
    hx_text_print(1, 7, "THE BACKDROP FLICKERS: RUNNING");
    hx_text_screen_on();

    ps = (u8 *)SRC;
    for (i = 0; i < NPAT; i++) ps[i] = pat(i);
    REG(0x003C72) = 5;                   /* the SRAM's access length, as games set it */

    /* the move: the same one, started again and again by the routine */
    REG(0x003C10) = 0x00; REG(0x003C11) = 0x00; REG(0x003C12) = 0x41;
    REG(0x003C13) = (u8)DST; REG(0x003C14) = (u8)(DST >> 8); REG(0x003C15) = (u8)(DST >> 16);
    REG(0x003C16) = (u8)NPAT; REG(0x003C17) = (u8)(NPAT >> 8);

    w1_install();
    hx_wait_vblank();
    f0 = hx_frames;
    t0 = hx_ticks();
    w1_run(FRAMES);
    t1 = hx_ticks();
    f1 = hx_frames;

    /* back in ROM: the backdrop black again, then what happened */
    REG(0x002121) = 0; REG(0x002122) = 0; REG(0x002122) = 0;
    bad = 0;
    for (i = 0; i < NPAT; i++) if (ps[i] != pat(i)) bad++;
    ms = (u16)((t1 - t0) / 100000UL);                         /* tenths of a second */
    want = (u16)(((u32)(u16)(f1 - f0) * 1664UL) / 10000UL);   /* 16.64 ms a frame (NTSC) */
    ok = 1;

    REG(0x002100) = 0x80;
    hx_text_print(1, 9, "FRAMES");  hx_text_hex16(9, 9, f1 - f0);
    hx_text_print(1, 10, "JOBS");   hx_text_hex16(9, 10, (u16)w1_jobs[2] | ((u16)w1_jobs[3] << 8)); hx_text_hex16(13, 10, (u16)w1_jobs[0] | ((u16)w1_jobs[1] << 8));
    hx_text_print(1, 11, "TIME");   hx_text_hex16(9, 11, ms); hx_text_hex16(14, 11, want);
    if ((ms > want ? ms - want : want - ms) <= want / 50 + 2) hx_text_print(20, 11, "OK"); else { hx_text_print(20, 11, "BAD"); ok = 0; }
    hx_text_print(1, 12, "PSRAM");  hx_text_hex16(9, 12, bad);
    if (!bad) hx_text_print(20, 12, "OK"); else { hx_text_print(20, 12, "BAD"); ok = 0; }
    hx_text_print(1, 13, "SRAM");
    if (REG(0x003C73) & 1) {
        w1 = 0; w2 = 0;
        for (i = 0; i < NPAT; i++) { w1 += pat(i); w2 += w1; }
        CK(0) = (u8)DST; CK(1) = (u8)(DST >> 8); CK(2) = (u8)(DST >> 16);
        CK(3) = (u8)NPAT; CK(4) = (u8)(NPAT >> 8); CK(5) = 0;
        CK(6) = 1;
        while (CK(6) & 1) ;
        s1 = (u16)CK(8) | ((u16)CK(9) << 8);
        s2 = (u16)CK(10) | ((u16)CK(11) << 8);
        hx_text_hex16(9, 13, s1); hx_text_hex16(14, 13, w1);
        if (s1 == w1 && s2 == w2) { hx_text_print(20, 13, "OK"); sck = 1; } else { hx_text_print(20, 13, "BAD"); ok = 0; sck = 2; }
    } else hx_text_print(9, 13, "NO CHECK");
    hx_text_print(1, 14, "STUCK");  hx_text_hex8(9, 14, w1_stuck);
    if (w1_stuck) ok = 0;
    if (!(w1_jobs[0] | w1_jobs[1] | w1_jobs[2] | w1_jobs[3])) ok = 0;
    hx_text_print(1, 16, ok ? "ALL OK" : "FAIL");
    REG(0x002100) = 0x0F;

    /* the same numbers to the card, w1res.bin (16 B): the frames, the moves (4), the time, the frames' time, the
       PSRAM bytes wrong, stuck, ok, the SRAM's check (0 none, 1 right, 2 wrong) */
    {
        u8 *r = (u8 *)0x420000UL;
        u16 d = f1 - f0;
        r[0] = (u8)d; r[1] = (u8)(d >> 8);
        r[2] = w1_jobs[0]; r[3] = w1_jobs[1]; r[4] = w1_jobs[2]; r[5] = w1_jobs[3];
        r[6] = (u8)ms; r[7] = (u8)(ms >> 8); r[8] = (u8)want; r[9] = (u8)(want >> 8);
        r[10] = (u8)bad; r[11] = (u8)(bad >> 8); r[12] = w1_stuck; r[13] = (u8)ok; r[14] = (u8)sck; r[15] = 0x57;
        if (!hx_sd_unlock()) {
            if (!hx_open(0, "w1res.bin", HX_WRITE | HX_CREATE | HX_TRUNC)) { hx_write(0, 0UL, 0x420000UL, 16UL); hx_close(0); }
            hx_sd_lock();
        }
    }
    halt();
    return 0;
}
