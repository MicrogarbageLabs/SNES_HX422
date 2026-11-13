/* r3d_treecheck.c -- the front end's walk as a tree (emu/r3d_front.h: r3f_ground_tree: one walk a frame down a
 * tree of tiles, a sphere a node, the tiles' states in a map the parts read; docs/3d-core.md, "Once a frame, not
 * once a band") against the frame's own calls. From the model's .fin (r3d_ref -tinpack -frontdump: the frame's
 * list with every tile in reach, which r3d_frontcheck holds the front end to) and the world's image:
 *
 *   its calls must be some of the frame's list, the same bytes in the same order (so what draws is drawn in the
 *     order it was: a tie in depth goes the way it did);
 *   every call of the list it leaves out must draw nothing: run through the second geometry engine's simulator
 *     (emu/r3d_ge2.h, the whole screen as its band), none may reach the raster. So the picture is the list's.
 *
 * And what the walk costs, beside the boxes' (the same walk with r3f_box_out, the whole screen as one band):
 * spheres tested, directory entries, boxes, fields, bytes, points, calls.
 *
 *   r3d_treecheck <world.r3w> <dir> N [-break K]
 *     -break 11   a planted fault, which must then fail (the forest's walk): a sphere's radius less a quarter
 *                 of its side's part
 *   gcc -O2 -o r3d_treecheck r3d_treecheck.c -lm
 * Public domain (CC0). No warranty. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static int brk;
#define R3F_BRK brk
#include "../../../emu/r3d_ge2.h"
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
static long ndraw;
static void count_draw(const g_mach *m, void *ctx) { (void)m; (void)ctx; ndraw++; }

/* k calls (41 B each) through the engine, the whole screen its band: how many of them reach the raster */
static long drawn_of(g_mach *m, const uint8_t *recs, long k) {
    long done = 0, calls = 0;
    while (done < k) {
        long n = k - done > 16000 ? 16000 : k - done, i, before;
        uint8_t *sc = (uint8_t *)calloc(1, R3B_HDR + R3F_LEN + (size_t)n * R3V_REC + 1), *v2;
        uint32_t vl;
        memcpy(sc, "R3F1", 4);
        memcpy(sc + R3B_HDR + R3F_LEN, recs + (size_t)done * R3V_REC, (size_t)n * R3V_REC);
        sc[4] = (uint8_t)n; sc[5] = (uint8_t)(n >> 8);
        if (r3v_to_v2(sc, R3B_HDR + R3F_LEN + (uint32_t)n * R3V_REC, &v2, &vl)) { fprintf(stderr, "r3d_treecheck: a scene's vertices past 65,535\n"); exit(2); }
        for (i = 0; i < n; i++) {
            before = ndraw;
            g_load_call(m, v2, r3v2_call(v2, (uint32_t)i));
            if (e_run(m, count_draw, NULL)) { fprintf(stderr, "r3d_treecheck: a call the engine's program doesn't run\n"); exit(2); }
            calls += ndraw > before;
        }
        free(sc); free(v2);
        done += n;
    }
    return calls;
}

int main(int argc, char **argv) {
    static g_mach m;
    static const char *nm[3] = { "the ground and the rest", "the trees' triangles", "the stamps" };
    uint32_t wl, fl;
    uint8_t *wb, *fb;
    r3f_world W;
    int n, f, k, bad = 0;
    double tU[3] = { 0, 0, 0 }, tT[3] = { 0, 0, 0 }, tB = 0, tdraw = 0, tlost = 0, st[3] = { 0, 0, 0 };
    double cT[8] = { 0, 0, 0, 0, 0, 0, 0, 0 }, cB[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
    if (argc < 4) { fprintf(stderr, "r3d_treecheck <world.r3w> <dir> N [-break K]\n"); return 2; }
    if (argc >= 6 && !strcmp(argv[4], "-break")) brk = atoi(argv[5]);
    wb = slurp(argv[1], &wl);
    if (!wb || r3f_world_open(wb, wl, &W)) { fprintf(stderr, "%s: not a world's image\n", argv[1]); return 2; }
    n = atoi(argv[3]);
    e_real = 1; e_pad_program();
    for (f = 0; f < n; f++) {
        char p[600];
        r3f_frame F;
        r3f_out oT = { NULL, 0, 0 }, oB = { NULL, 0, 0 };
        const uint8_t *U;
        uint8_t *skip;
        long nU, i, q, ns = 0, lost, dT;
        snprintf(p, sizeof p, "%s/f%03d.fin", argv[2], f);
        fb = slurp(p, &fl);
        if (!fb || fl < R3F_HDR || (nU = r3f_frame_read(fb, &F)) < 0) { fprintf(stderr, "%s: not a frame\n", p); return 2; }
        U = fb + R3F_HDR;
#define KIND(r) (((r)[1] & 0x80) ? 2 : (((r)[7] >> 4) == fb[348] || ((r)[7] >> 4) == fb[349] || ((r)[7] >> 4) == fb[350]) ? 1 : 0)
        /* the boxes' walk, the whole screen as one band: what the tree's is measured against */
        memset(&r3f_n, 0, sizeof r3f_n);
        F.cull = 1; F.y0 = 0; F.y1 = 192;
        r3f_ground(&W, &F, &oB);
        cB[0] += r3f_n.node; cB[1] += r3f_n.dir; cB[2] += r3f_n.box; cB[3] += r3f_n.fields; cB[4] += r3f_n.bits; cB[5] += r3f_n.bytes; cB[6] += r3f_n.xf; cB[7] += r3f_n.peek;
        tB += oB.n;
        /* the tree's */
        memset(&r3f_n, 0, sizeof r3f_n);
        F.cull = 0;
        r3f_ground_tree(&W, &F, &oT);
        cT[0] += r3f_n.node; cT[1] += r3f_n.dir; cT[2] += r3f_n.box; cT[3] += r3f_n.fields; cT[4] += r3f_n.bits; cT[5] += r3f_n.bytes; cT[6] += r3f_n.xf; cT[7] += r3f_n.peek;
        {   /* (the tiles' states, counted from the map again) */
            r3f_frame G = F;
            int x;
            G.cull = 2; G.y0 = 0; G.y1 = 192;
            r3f_vismap(&W, &G);
            for (x = 0; x < G.vw * G.vh; x++) st[G.vis[x] & 3]++;
            free((void *)G.vis);
        }
        /* its calls: some of the list, in the list's order */
        skip = (uint8_t *)calloc((size_t)nU + 1, 1);
        for (q = 0, i = 0; q < (long)oT.n; q++) {
            while (i < nU && memcmp(U + (size_t)i * R3F_CALL, oT.p + (size_t)q * R3F_CALL, R3F_CALL)) skip[i++] = 1;
            if (i == nU) { printf("f%03d: the tree's call %ld of %u isn't the list's next (or isn't in it)\n", f, q, oT.n); bad++; break; }
            i++;
        }
        for (; i < nU; i++) skip[i] = 1;
        for (i = 0; i < nU; i++) tU[KIND(U + (size_t)i * R3F_CALL)]++;
        for (q = 0; q < (long)oT.n; q++) tT[KIND(oT.p + (size_t)q * R3F_CALL)]++;
        /* what it leaves out draws nothing */
        {
            uint8_t *left = (uint8_t *)malloc((size_t)(nU + 1) * R3F_CALL);
            for (i = 0; i < nU; i++) if (skip[i]) memcpy(left + (size_t)ns++ * R3F_CALL, U + (size_t)i * R3F_CALL, R3F_CALL);
            e_init(&m);
            g_load_frame(&m, (int)r3f_le(fb + 172, 4) * 16, 0);
            g_load_band(&m, 0, 191);
            lost = drawn_of(&m, left, ns);
            dT = drawn_of(&m, oT.p, (long)oT.n);
            free(left);
        }
        if (lost) { printf("f%03d: %ld of the %ld calls the tree leaves out reach the raster\n", f, lost, ns); bad++; }
        tlost += lost; tdraw += dT;
        free(skip); free(oT.p); free(oB.p); free(fb);
    }
    if (!n) return 2;
    printf("r3d_treecheck: %s, %d frames: %s\n", argv[2], n, bad ? "FAIL" : "the tree's calls are the list's own, in its order, and what it leaves out draws nothing");
    printf("  a frame: the list (every tile in reach) %.0f calls; the boxes' walk %.0f; the tree's %.0f, of them %.0f reach the raster; left out and drawn: %.0f\n",
           (tU[0] + tU[1] + tU[2]) / n, tB / n, (tT[0] + tT[1] + tT[2]) / n, tdraw / n, tlost / n);
    for (k = 0; k < 3; k++) printf("    %-24s the list %7.0f, the tree's %6.0f\n", nm[k], tU[k] / n, tT[k] / n);
    printf("  the tiles the tree looks at: %.0f off the screen, %.0f across its edge, %.0f wholly on it\n", st[0] / n, st[1] / n, st[2] / n);
    printf("  the walk's work a frame        spheres  directory   boxes   fields (KB)   whole KB   points   tiles' heights\n");
    printf("    the boxes' (as specified)    %7.0f  %9.0f  %6.0f  %7.0f (%3.0f)  %8.1f  %7.0f  %7.0f\n", cB[0] / n, cB[1] / n, cB[2] / n, cB[3] / n, cB[4] / n / 8192, cB[5] / n / 1024, cB[6] / n, cB[7] / n);
    printf("    the tree's                   %7.0f  %9.0f  %6.0f  %7.0f (%3.0f)  %8.1f  %7.0f  %7.0f\n", cT[0] / n, cT[1] / n, cT[2] / n, cT[3] / n, cT[4] / n / 8192, cT[5] / n / 1024, cT[6] / n, cT[7] / n);
    return bad != 0;
}
