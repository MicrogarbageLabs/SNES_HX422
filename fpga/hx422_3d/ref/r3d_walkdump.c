/* r3d_walkdump.c -- one frame's tree walk as the specification has it (emu/r3d_front.h: r3f_vismap), written for
 * the core's walk (fpga/hx422_lean/hx_3d_walk.v): the frame's inputs and constants, the window, the tree's offsets,
 * the tree's bytes (for the bench's image memory) and the map the walk must leave.
 *
 *   r3d_walkdump <world.r3w> <dir> <frame> <out.vec> <tree.hex>
 *   gcc -O2 -o r3d_walkdump r3d_walkdump.c -lm
 *
 * out.vec (decimal; one item per line, a letter first):
 *   S alt8 R0 R1 R2 W0 W1 W2 ux8 uz8   the frame's inputs to the setup unit (hx_3d_setup.v)
 *   C c0 .. c23      the 24 constants at the sphere program's constant words (emu/r3d_ge2.h: cCX .. cTWO, in that order)
 *   W gx gz far cx cz loop16 d16 h1     the window's inputs (cells; cx, cz the ring's centre in cells)
 *   N nt rel0 .. rel4                   the tree's size and the offsets of levels 0..4, from the image's start
 *   O vx0 vz0 gw gh                    the window the map covers
 *   M v                                 the map, tile by tile (row by row: index (tz - vz0) gw + (tx - vx0)): state | 4 pieces | 8 body
 * tree.hex: the tree's bytes from its start (one per line, hex), for $readmemh.
 * Public domain (CC0). No warranty. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define R3F_BRK 0
#include "../../../emu/r3d_front.h"

static uint8_t *slurp(const char *p, uint32_t *n) {
    FILE *f = fopen(p, "rb");
    uint8_t *b;
    long l;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); l = ftell(f); fseek(f, 0, SEEK_SET);
    b = (uint8_t *)malloc((size_t)l + 1);
    if (fread(b, 1, (size_t)l, f) != (size_t)l) { fclose(f); free(b); return NULL; }
    fclose(f);
    *n = (uint32_t)l;
    return b;
}

int main(int argc, char **argv) {
    uint32_t wl, fl, tl;
    uint8_t *wb, *fb, *tb;
    r3f_world W;
    r3f_frame F;
    char p[600];
    FILE *o, *h;
    int f, i, k, vx0, vz0, vw, vh, nt;
    int64_t c[24], fc;
    if (argc < 6) { fprintf(stderr, "r3d_walkdump <world.r3w> <dir> <frame> <out.vec> <tree.hex>\n"); return 2; }
    wb = slurp(argv[1], &wl);
    if (!wb || r3f_world_open(wb, wl, &W)) { fprintf(stderr, "%s: not a world's image\n", argv[1]); return 2; }
    f = atoi(argv[3]);
    snprintf(p, sizeof p, "%s/f%03d.fin", argv[2], f);
    fb = slurp(p, &fl);
    if (!fb || fl < R3F_HDR || r3f_frame_read(fb, &F) < 0) { fprintf(stderr, "%s: not a frame\n", p); return 2; }
    F.cull = 2; F.y0 = 0; F.y1 = 192;
    r3f_sin_init();
    r3f_vismap(&W, &F);
    vx0 = F.vx0; vz0 = F.vz0; vw = F.vw; vh = F.vh;
    fc = F.focal;
    c[0] = F.cx; c[1] = F.cz; c[2] = F.cy; c[3] = F.hs;
    c[4] = r3f_sinq(F.yaw, F.yf); c[5] = r3f_sinq(F.yaw + 256, F.yf);
    c[6] = r3f_sinq(F.pitch, F.pf); c[7] = r3f_sinq(F.pitch + 256, F.pf);
    c[8] = F.curv; c[9] = F.fall; c[10] = (int64_t)F.fall_r0 * F.fall_r0 * 65536;
    c[11] = fc; c[12] = 121; c[13] = 97;
    c[14] = F.s121; c[15] = F.s97;
    c[16] = 2 * 64 * (fc + 121); c[17] = -2 * 64 * (fc + 121);
    c[18] = 2 * 64 * (fc + 97); c[19] = -2 * 64 * (fc + 97);
    c[20] = 2 * (F.znear - 64); c[21] = 92682; c[22] = 27146; c[23] = 2;
    o = fopen(argv[4], "w");
    if (!o) { fprintf(stderr, "can't write %s\n", argv[4]); return 2; }
    fprintf(o, "C");
    for (i = 0; i < 24; i++) fprintf(o, " %lld", (long long)c[i]);
    fprintf(o, "\n");
    fprintf(o, "S %d %d %d %d %d %d %d %lld %lld\n", F.alt8, F.R[0], F.R[1], F.R[2], F.W[0], F.W[1], F.W[2],
            (long long)F.ux8, (long long)F.uz8);
    fprintf(o, "W %lld %lld %lld %lld %lld %d %d %d\n", (long long)F.gx, (long long)F.gz, (long long)F.far_,
            (long long)(F.ux8 >> 8), (long long)(F.uz8 >> 8), F.LOOP16, F.D16 ? 1 : 0, F.H[1]);
    nt = W.nt;
    fprintf(o, "N %d", nt);
    for (k = 0; k < 5; k++) fprintf(o, " %u", W.tlev[k] - W.tlev[0]);
    fprintf(o, "\n");
    fprintf(o, "O %d %d %d %d\n", vx0, vz0, vw, vh);
    for (i = 0; i < vw * vh; i++) fprintf(o, "M %d\n", F.vis[i]);
    fclose(o);
    /* the tree's bytes: from its first level to the end of the image's tree (its levels in order) */
    tl = 0;
    for (k = 0; k < W.tk; k++) tl += 4u * (uint32_t)(W.nt >> k) * (uint32_t)(W.nt >> k);
    tb = wb + W.tlev[0];
    h = fopen(argv[5], "w");
    if (!h) { fprintf(stderr, "can't write %s\n", argv[5]); return 2; }
    for (i = 0; i < (int)tl; i++) fprintf(h, "%02x\n", tb[i]);
    fclose(h);
    fprintf(stderr, "walkdump: frame %d: window %d x %d tiles at (%d, %d), the tree %u bytes at %u\n", f, vw, vh, vx0, vz0, tl, W.tlev[0]);
    return 0;
}
