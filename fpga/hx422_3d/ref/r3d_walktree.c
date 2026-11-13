/* r3d_walktree.c -- a prototype of the walk as a tree (docs/3d-core.md, "Once a frame, not once a band"): the
 * ground's tiles in reach, the whole screen. The specification tests every tile's box (emu/r3d_front.h:
 * r3f_box_out, eight corners); here a tree of tiles (a node: 2 x 2 of the next size down) is walked from the
 * top with a sphere for a node's bound: its centre into camera space, its radius against the four sides and
 * the near plane (the low side at the farthest point's drop and the high side at the nearest's, as the
 * box's). Counted: the tiles in reach, those the boxes pass, the tree's nodes tested and the tiles it passes
 * (with the radius a root, and by sums: half the side x root 2 + half the height), and any tile a box passes
 * that the tree refused (there must be none: the bound is safe). Floating point here: a count, not a rule.
 *   r3d_walktree <world.r3w> <dir> N       (the image and the .fin of r3d_frontcheck)
 *   gcc -O2 -o r3d_walktree r3d_walktree.c -lm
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

#define GM 256
static int glo[GM][GM], ghi[GM][GM], gbox[GM][GM], gsph[GM][GM], gin[GM][GM], gX0[GM][GM], gX1[GM][GM], gZ0[GM][GM], gZ1[GM][GM];
static int gx0, gz0, gw, gh, T;
static const r3f_frame *FR;
static long nodes, leaves, cheap;       /* cheap: 1 = the radius by sums (half the side x root 2 + half the height), not a root */

/* the sphere round the cells [X0, X1] x [Z0, Z1], heights lo..hi (the low side at the farthest point's drop, the high
   side at the nearest's, as the box's): 1 if surely off the screen */
static int sphere_out(int X0, int X1, int Z0, int Z1, int lo, int hi) {
    const r3f_frame *F = FR;
    int64_t dx0 = (int64_t)X0 * 256 - F->cx, dx1 = (int64_t)X1 * 256 - F->cx, dz0 = (int64_t)Z0 * 256 - F->cz, dz1 = (int64_t)Z1 * 256 - F->cz;
    int64_t nx = dx0 > 0 ? dx0 : dx1 < 0 ? dx1 : 0, nz = dz0 > 0 ? dz0 : dz1 < 0 ? dz1 : 0;
    int64_t fx = -dx0 > dx1 ? dx0 : dx1, fz = -dz0 > dz1 ? dz0 : dz1;
    int64_t d2f = fx * fx + fz * fz, d2n = nx * nx + nz * nz, tf = d2f - (int64_t)F->fall_r0 * F->fall_r0 * 65536, tn = d2n - (int64_t)F->fall_r0 * F->fall_r0 * 65536;
    double ylo = (double)lo * F->hs - (double)((d2f * F->curv) >> 24) - (tf > 0 ? (double)((tf * F->fall) >> 24) : 0);
    double yhi = (double)hi * F->hs - (double)((d2n * F->curv) >> 24) - (tn > 0 ? (double)((tn * F->fall) >> 24) : 0);
    double ex = (dx1 - dx0) / 2.0, ez = (dz1 - dz0) / 2.0, eh = (yhi - ylo) / 2.0, R;
    double dx = (dx0 + dx1) / 2.0, dz = (dz0 + dz1) / 2.0, dy = (ylo + yhi) / 2.0 - F->cy;
    double sy = r3f_sinq(F->yaw, F->yf) / 16384.0, cy = r3f_sinq(F->yaw + 256, F->yf) / 16384.0, sp = r3f_sinq(F->pitch, F->pf) / 16384.0, cp = r3f_sinq(F->pitch + 256, F->pf) / 16384.0;
    double x1 = dx * cy - dz * sy, z1 = dx * sy + dz * cy, vx = x1, vy = dy * cp + z1 * sp, vz = z1 * cp - dy * sp;
    double f = F->focal, M = 64, s1 = sqrt(f * f + 121.0 * 121.0), s2 = sqrt(f * f + 97.0 * 97.0);
    if (eh < 0) eh = -eh;
    R = cheap ? (ex > ez ? ex : ez) * 1.41422 + eh : sqrt(ex * ex + ez * ez + eh * eh);
    R += 4;                              /* (the whole numbers' rounding) */
    nodes++;
    if (vz + R < F->znear - M) return 1;
    if (vx * f - 121 * vz - R * s1 > M * (f + 121)) return 1;
    if (-vx * f - 121 * vz - R * s1 > M * (f + 121)) return 1;
    if (vy * f - 97 * vz - R * s2 > M * (f + 97)) return 1;
    if (-vy * f - 97 * vz - R * s2 > M * (f + 97)) return 1;
    return 0;
}
/* the node of s x s tiles at grid (x, z): its tiles' lowest and highest; tested, then its four quarters */
static void walk(int x, int z, int s) {
    int i, j, lo = 1 << 30, hi = -(1 << 30), any = 0, X0 = 1 << 30, X1 = -(1 << 30), Z0 = 1 << 30, Z1 = -(1 << 30);
    for (j = z; j < z + s && j < gh; j++)
        for (i = x; i < x + s && i < gw; i++)
            if (gin[j][i]) {
                any = 1; if (glo[j][i] < lo) lo = glo[j][i]; if (ghi[j][i] > hi) hi = ghi[j][i];
                if (gX0[j][i] < X0) X0 = gX0[j][i]; if (gX1[j][i] > X1) X1 = gX1[j][i]; if (gZ0[j][i] < Z0) Z0 = gZ0[j][i]; if (gZ1[j][i] > Z1) Z1 = gZ1[j][i];
            }
    if (!any) return;
    if (sphere_out(X0, X1, Z0, Z1, lo, hi)) return;   /* (its tiles' own squares: a large tile's is the whole of it) */
    if (s == 1) { gsph[z][x] = 1; leaves++; return; }
    walk(x, z, s / 2); walk(x + s / 2, z, s / 2); walk(x, z + s / 2, s / 2); walk(x + s / 2, z + s / 2, s / 2);
}

int main(int argc, char **argv) {
    uint32_t wl, fl;
    uint8_t *wb, *fb;
    r3f_world W;
    int n, f, i, c;
    double tin = 0, tbox = 0, tnode[2] = { 0, 0 }, tleaf[2] = { 0, 0 }, tmiss[2] = { 0, 0 };
    if (argc < 4) { fprintf(stderr, "r3d_walktree <world.r3w> <dir> N\n"); return 2; }
    wb = slurp(argv[1], &wl);
    if (!wb || r3f_world_open(wb, wl, &W)) { fprintf(stderr, "%s: not a world's image\n", argv[1]); return 2; }
    n = atoi(argv[3]);
    for (i = 0; i < 1024; i++) r3f_sin[i] = (int16_t)lrint(sin(i * 2 * 3.14159265358979323846 / 1024) * 16384);
    for (f = 0; f < n; f++) {
        char p[600];
        r3f_frame F;
        r3f_lev V;
        int bigf, tx, tz, tx0, tx1, tz0, tz1, top;
        snprintf(p, sizeof p, "%s/f%03d.fin", argv[2], f);
        fb = slurp(p, &fl);
        if (!fb || fl < R3F_HDR || r3f_frame_read(fb, &F) < 0) { fprintf(stderr, "%s: not a frame\n", p); return 2; }
        F.cull = 1; F.y0 = 0; F.y1 = 192;
        FR = &F; T = W.t; bigf = W.tf / W.t;
        tx0 = r3f_fdiv(F.gx - F.far_ - T, T); tx1 = r3f_fdiv(F.gx + F.far_ + T, T); tz0 = r3f_fdiv(F.gz - F.far_, T); tz1 = r3f_fdiv(F.gz + F.far_, T);
        r3f_levels(&F, T, &V);
        if (bigf > 1) {
            tx0 = r3f_fdiv(tx0, bigf) * bigf; tx1 = r3f_fdiv(tx1, bigf) * bigf + bigf - 1;
            tz0 = r3f_fdiv(tz0, bigf) * bigf; tz1 = r3f_fdiv(tz1, bigf) * bigf + bigf - 1;
        }
        gx0 = tx0; gz0 = tz0; gw = tx1 - tx0 + 1; gh = tz1 - tz0 + 1;
        if (gw > GM || gh > GM) { fprintf(stderr, "the reach is past %d tiles a side\n", GM); return 2; }
        memset(gin, 0, sizeof gin); memset(gbox, 0, sizeof gbox);
        for (tz = tz0; tz <= tz1; tz++)
            for (tx = tx0; tx <= tx1; tx++) {
                int L = r3f_level(&F, &V, T, tx, tz), ts, nts, fq, ti, X0c, Z0c;
                const uint8_t *de;
                if (bigf > 1) { if (r3f_bigfar(&F, &V, &W, tx, tz)) L = R3F_NL - 1; else if (L > R3F_NL - 2) L = R3F_NL - 2; }
                ts = L == R3F_NL - 1 ? W.tf : W.t; nts = W.gn / ts; fq = ts / W.t;
                ti = (r3f_fdiv(tz, fq) & (nts - 1)) * nts + (r3f_fdiv(tx, fq) & (nts - 1));
                de = W.im + W.dir[L] + 5u * (uint32_t)ti;
                X0c = r3f_fdiv(tx, fq) * ts; Z0c = r3f_fdiv(tz, fq) * ts;
                gin[tz - tz0][tx - tx0] = 1; glo[tz - tz0][tx - tx0] = de[3]; ghi[tz - tz0][tx - tx0] = de[4];
                gX0[tz - tz0][tx - tx0] = X0c; gX1[tz - tz0][tx - tx0] = X0c + ts; gZ0[tz - tz0][tx - tx0] = Z0c; gZ1[tz - tz0][tx - tx0] = Z0c + ts;
                gbox[tz - tz0][tx - tx0] = !r3f_box_out(&F, X0c, X0c + ts, Z0c, Z0c + ts, de[3], de[4]);
                tin++; tbox += gbox[tz - tz0][tx - tx0];
            }
        for (top = 1; top < gw || top < gh; top *= 2) ;
        for (c = 0; c < 2; c++) {
            int x, z;
            cheap = c; nodes = leaves = 0;
            memset(gsph, 0, sizeof gsph);
            walk(0, 0, top);
            tnode[c] += nodes; tleaf[c] += leaves;
            for (z = 0; z < gh; z++) for (x = 0; x < gw; x++) if (gbox[z][x] && !gsph[z][x]) tmiss[c]++;
        }
        free(fb);
    }
    printf("%s, %d frames, a frame: %.0f tiles in reach; the specification's boxes pass %.0f\n", argv[2], n, tin / n, tbox / n);
    for (c = 0; c < 2; c++)
        printf("  a tree of tiles, a sphere a node (%s): %.0f nodes tested, %.0f tiles passed (%.2f of the boxes'); a box's tile it refused: %.0f\n",
               c ? "its radius by sums" : "its radius a root", tnode[c] / n, tleaf[c] / n, tbox ? tleaf[c] / tbox : 0, tmiss[c] / n);
    return 0;
}
