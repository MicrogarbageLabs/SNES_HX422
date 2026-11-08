/* ============================================================
 *  r3d_flight -- a flight recorded from the emulator's 3D core (emu/r3d.c),
 *  frame by frame, as `r3d_ref fly` writes one: <dir>/fNNN.rec (the
 *  model's record) and fNNN.cg (the frame's palette), for tools/r3d_hxv.c
 *  to pack into a clip the cart's 192hq player (snes/r3d_play) shows.
 *
 *    r3d_flight <dir> <frames> [flat]
 *
 *  The airship, in BG1 (the player has no sprite layer), at cruising
 *  height over the r3d-world.bat world, from the volcano: forward at its
 *  normal speed, a gentle turn every 20 s; the follow camera as the live
 *  viewer flies it; the clock a little faster than the game's. `flat`: the
 *  flat ground experiment ($3C2F bit 0).
 *
 *  Build (MSYS2 mingw64, from the repo):
 *    gcc -O2 -DHX422EMU_STATIC -DGN=2048 -Iemu -o build/r3d_flight.exe emu/r3d_flight.c
 *        emu/core.c emu/mixer.c emu/arm.c emu/r3d.c -lm -lwinmm
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "hx_emu.h"

extern int emu_find_start(int32_t *x, int32_t *z, int *yaw);

static void w8(uint32_t a, uint8_t v) { hx422emu_write(a, v); }
static void w16(uint32_t a, int v) { w8(a, (uint8_t)v); w8(a + 1, (uint8_t)(v >> 8)); }
static void w24(uint32_t a, int32_t v) { w8(a, (uint8_t)v); w8(a + 1, (uint8_t)(v >> 8)); w8(a + 2, (uint8_t)(v >> 16)); }
static void bytes(uint32_t a, const uint8_t *b, int n) { for (int i = 0; i < n; i++) w8(a + i, b[i]); }

/* the player's record back into the model's (S0 V1 S1 V2 V0) and the palette */
static void unpack(const uint8_t *r, uint8_t *rec, uint8_t *cg) {
    static const uint32_t src[6] = { 16384, 0, 20480, 8192, 24576, 31232 }, len[6] = { 4096, 8192, 4096, 8192, 6656, 3328 };
    uint32_t at = 0;
    for (int k = 0; k < 6; k++) { memcpy(rec + src[k], r + at, len[k]); at += len[k]; }
    memcpy(cg, r + at, 256);
}

int main(int argc, char **argv) {
    static uint8_t rom[0x20000], rb[38400], rec[34560], cg[256];
    Hx422Config c = {0};
    int32_t sx, sz;
    int syaw, n, flat, f;
    uint16_t tod = 60 * 64;
    int16_t l, r;
    char p[1024];
    if (argc < 3) { fprintf(stderr, "usage: r3d_flight <dir> <frames> [flat]\n"); return 2; }
    n = atoi(argv[2]);
    flat = argc > 3 && !strcmp(argv[3], "flat");
    c.abi = HX422EMU_ABI; c.rom = rom; c.rom_size = sizeof rom; c.rom_path = "x/x.sfc";
    c.flags = HX422EMU_F_INSTANT;
    if (hx422emu_init(&c)) return 1;
    core_fpga_configured(CORE_3D);
    if (!emu_find_start(&sx, &sz, &syaw)) { fprintf(stderr, "no start\n"); return 1; }

    { uint8_t p1[9] = { 2, 128, 4, 4, 64, 20, 1, 2, 32 }; bytes(0x326010, p1, 9); }
    { uint8_t s1[7] = { 0, 26, 10, 0, 10, 0, 0 }, s2[7] = { 0, 45, 16, 21, 43, 0, 0 }; bytes(0x326208, s1, 7); bytes(0x326210, s2, 7); }
    { uint8_t a1[10] = { 0, 1, 1, 0, 0, 0, 5, 8, 4, 240 }; bytes(0x326410, a1, 10); }
    for (int s = 0; s < 64; s++) w8(0x326500 + 4 * s, 0xFF);
    { uint8_t st[4] = { 1, 1, 16, 0 }; bytes(0x326500, st, 4); }   /* its rock; byte 3 = 0: BG1 */
    /* slot 0 the airship, over every mountain (the walls' 255, its clearance 20 and a margin) */
    w24(0x3400, sx); w24(0x3403, sz); w24(0x3406, 300 * 256); w16(0x3409, syaw);
    w8(0x340F, 16); w8(0x3410, 12); w8(0x3411, 0x01 | 0x02 | 0x08 | 0x40 | 0x80); w8(0x3412, 1); w8(0x341D, 1);
    w8(0x3C24, 1); w8(0x3C25, 0); w16(0x3C26, 22 * 256); w16(0x3C28, 9 * 256);
    w16(0x3CF0, 0); w16(0x3CF2, 105); w8(0x3CF6, 0);
    w8(0x3C2F, flat ? 1 : 0);

    CreateDirectoryA(argv[1], NULL);
    for (f = 0; f < n; f++) {
        /* forward; every 20 s a turn to the left for 3 s, then one to the right half-way between */
        uint16_t pad = 0x4000;
        int t = f % 400;
        if (t >= 300 && t < 360) pad |= 0x0200;
        if (t >= 100 && t < 130) pad |= 0x0100;
        w16(0x3CF4, pad);
        for (int k = 0; k < 3; k++) {    /* three TV frames of the game: the clock, FRAME DONE */
            tod = (uint16_t)(tod + 4);
            w16(0x3C22, tod);
            for (int q = 0; q < 781 - (k == 2); q++) hx422emu_tick(&l, &r);
            w8(0x3C20, 1);
        }
        while (!r3d_live_record((uint32_t)f, rb)) Sleep(0);
        unpack(rb, rec, cg);
        snprintf(p, sizeof p, "%s/f%03d.rec", argv[1], f);
        { FILE *o = fopen(p, "wb"); fwrite(rec, 1, sizeof rec, o); fclose(o); }
        snprintf(p, sizeof p, "%s/f%03d.cg", argv[1], f);
        { FILE *o = fopen(p, "wb"); fwrite(cg, 1, 256, o); fclose(o); }
        if (f == 0) { snprintf(p, sizeof p, "%s/cgram.bin", argv[1]); FILE *o = fopen(p, "wb"); fwrite(cg, 1, 256, o); fclose(o); }
        if (f % 600 == 0) { printf("frame %d: %s\n", f, hx422emu_status()); fflush(stdout); }
    }
    printf("%d frames in %s\n", n, argv[1]);
    hx422emu_shutdown();
    return 0;
}
