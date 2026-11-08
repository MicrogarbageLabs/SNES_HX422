/* ============================================================
 *  r3d_live: walk the reference model's world in a window, live (Windows).
 *
 *  The model's own world engine (w3d.c: the pad register, the presets, the
 *  60 Hz step, the follow camera, the snapshot) and its renderer, the
 *  picture as the SNES would show it (preview through the VRAM model), in a
 *  Win32 window. Nothing is written to disk.
 *
 *  Build (MSYS2 mingw64):
 *    gcc -O2 -Wall -o build/r3d_live.exe fpga/hx422_3d/ref/r3d_live.c -lm -lgdi32 -lwinmm
 *  Run (any r3d_ref options first, then `live`, then optionally the walking
 *  and flying curvature k):
 *    build/r3d_live.exe -clouds -worldc 1024 -curvc -flatmap 60 -sunk 0.25 -skyk 0.015625 live
 *    build/r3d_live.exe ... live 50 201
 *    build/r3d_live.exe ... live 50 201 14   (and the camera's least height over the ground, cells:
 *                                             default 16, from the sprite budget: see `live probe`)
 *    build/r3d_live.exe ... live probe       (no window: the moored airship's sprite cost by least height)
 *
 *  Keys:
 *    W S        forward, back          A D     step left, right
 *    Left Right turn (the world turns) Up Down tilt the camera
 *    Shift      run / boost            Space   board the airship / land it
 *    E Q        airship climb, descend T       (held) time runs fast
 *    C          curvature: by height / always flying's / always walking's
 *    L          lanterns               V       to the volcano (with -volcano)
 *    G          the ground's light flat, or lit (-flatground starts it flat)
 *    Esc        quit
 *
 *  Boarding: the airship appears where the hero stands and rises on its own
 *  to cruising height (E and Q still work), and the curvature goes from the
 *  walking k to the flying k with its height. Landing: it sinks until it
 *  can't go lower; on flat dry ground the hero steps off, the ship moored.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#define R3D_LIVE 1
#include "r3d_ref.c"
#include <windows.h>
#include <ctype.h>

#define LV_SCALE   4
#define LV_CRUISE  110                                  /* cruising height over the ground, height units (~10 cells) */
enum { LV_WALK, LV_RISE, LV_FLY, LV_LAND };

static HWND lv_wnd;
static BITMAPINFO lv_bmi;
static uint8_t lv_bgr[SH * SW * 3];
static int lv_quit, lv_space, lv_lights, lv_cmode, lv_tovolcano;
static int lv_ease;                                      /* frames of camera easing left (after a landing) */
static int lv_enter;                                     /* Enter: the game's A button (enter the zone touched) */
#define LV_EASE 12

static void lv_blit(HDC dc) {
    RECT r;
    GetClientRect(lv_wnd, &r);
    SetStretchBltMode(dc, COLORONCOLOR);
    StretchDIBits(dc, 0, 0, r.right, r.bottom, 0, 0, SW, SH, lv_bgr, &lv_bmi, DIB_RGB_COLORS, SRCCOPY);
}

static LRESULT CALLBACK lv_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_CLOSE: lv_quit = 1; return 0;
    case WM_KEYDOWN:
        if (l & (1 << 30)) return 0;                    /* auto-repeat */
        if (w == VK_ESCAPE) lv_quit = 1;
        else if (w == VK_SPACE) lv_space = 1;
        else if (w == 'L') lv_lights ^= 1;
        else if (w == 'G') opt_flatground ^= 1;          /* the ground's light flat, or lit (-flatground) */
        else if (w == 'C') lv_cmode = (lv_cmode + 1) % 3;
        else if (w == 'V') lv_tovolcano = 1;
        else if (w == VK_RETURN) lv_enter = 1;
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        lv_blit(dc);
        EndPaint(h, &ps);
        return 0;
    }
    }
    return DefWindowProcA(h, m, w, l);
}

static int lv_key(int vk) { return GetForegroundWindow() == lv_wnd && (GetAsyncKeyState(vk) & 0x8000); }

/* one frame of the renderer, as `frame` does it, without the files: one pass (the band renderer's
   pictures are the same), then the picture the SNES would show, read back through the VRAM model */
static void lv_render(const camera *c, int parity, int prev, uint8_t *rgb, stats *st) {
    static uint8_t rec[REC_BYTES];
    int i;
    memset(st, 0, sizeof *st);
    band_rows_set(0);
    vset_clear();
    ntri = 0;
    for (i = 0; i < RTX * RTY; i++) nbin[i] = 0;
    gather(c, st);
    raster(st);
    silhouette();
    sky_fill();
    encode();
    record(parity, rec, prev);
    preview(parity, rgb);
}

static double lv_clamp(double v, double a, double b) { return v < a ? a : v > b ? b : v; }

/* the camera's least height: cam_min cells over the higher of the ground under what it follows and the
   ground under itself (a hill behind the hero never swallows it). Raised, it tilts down by the angle it
   rose through, as seen from what it follows, so the hero stays where it was on the screen. */
static void lv_floor(camera *c, int follow, double cam_min, int back_q8) {
    const wpose *q = &wp[follow & 63];
    i64 g1 = ground8(q->x, q->z), g2 = ground8(c->x, c->z), fy = q->h8 * HS / 256;
    i64 floor_y = (g1 > g2 ? g1 : g2) * HS / 256 + (i64)lrint(cam_min * 256);
    double a0, a1;
    if (c->y >= floor_y) return;
    a0 = atan2((double)(c->y - fy), (double)back_q8);
    a1 = atan2((double)(floor_y - fy), (double)back_q8);
    c->y = floor_y;
    c->pitch = (c->pitch + (int)lrint((a1 - a0) * 512 / M_PI)) & 1023;
}

/* the sprite layer's cost this frame, as the OBJ budget counts it: by palette (4 hero, 5 airship,
   6-7 landmarks), the 8x8 tiles with any pixel and the lines covered; and for all of them, the lines
   (the siphon's 120-line rule) and the tiles (a set holds 67). Screen-aligned 8x8 tiles: the core's
   allocator places entries on the object, so this is near, not exact. */
typedef struct { int tiles[8], lines[8], all_tiles, all_lines; } lv_obj;
static void lv_objcost(lv_obj *o) {
    static uint8_t tl[SH / 8][SW / 8];
    int x, y, p, row[SH];
    memset(o, 0, sizeof *o);
    for (p = 4; p < 8; p++) {
        memset(tl, 0, sizeof tl);
        for (y = 0; y < SH; y++) {
            int any = 0;
            for (x = 0; x < SW; x++) {
                int v = fb_o[y][x];
                if (v >= 16 && (v - 16) / 16 + 4 == p) { any = 1; tl[y >> 3][x >> 3] = 1; }
            }
            o->lines[p] += any;
        }
        for (y = 0; y < SH / 8; y++) for (x = 0; x < SW / 8; x++) o->tiles[p] += tl[y][x];
        o->all_tiles += o->tiles[p];
    }
    for (y = 0; y < SH; y++) { row[y] = 0; for (x = 0; x < SW; x++) if (fb_o[y][x] >= 16) row[y] = 1; o->all_lines += row[y]; }
}

/* `live probe`: the hero walked up to the moored airship from every side, the camera behind, for a
   range of least camera heights: the airship's worst tiles and lines, and the whole layer's. No window. */
static int lv_probe(int hero, int ship, int kwalk) {
    static uint8_t rgb[SW * SH * 3];
    static const double mins[] = { 6.9, 8, 10, 12, 14, 16, 18, 20, 24 };
    int32_t ax = wlive[0].x, az = wlive[0].z;
    int mi;
    if (!objmock_land(&ax, &az, 2.2, 8, 30)) { ax = wlive[0].x - 6 * 256; az = wlive[0].z + 6 * 256; }
    wlive[ship].x = ax; wlive[ship].z = az; wlive[ship].y = (int32_t)(ground8(ax, az) + wpre[1].clear * 256);
    wlive[ship].flags = WF_SHOWN | WF_SHADOW | WF_COLLIDES; wlive[ship].yaw = 300;
    opt_curv = kwalk;
    wreg.cam_mode = 1; wreg.follow = (uint8_t)hero; wreg.back = 14 * 256;
    printf("probe: the hero 3-12 cells from the moored airship, 16 bearings, facing it, 45 deg off and side-on; camera 14 back\n");
    printf("  least height | airship worst: tiles  lines | all sprites worst: tiles  lines\n");
    for (mi = 0; mi < (int)(sizeof mins / sizeof mins[0]); mi++) {
        int st_t = 0, st_l = 0, al_t = 0, al_l = 0, b, d, off;
        for (d = 3; d <= 12; d++)
            for (b = 0; b < 16; b++)
                for (off = -1; off <= 2; off++) {
                    camera c;
                    stats st;
                    lv_obj o;
                    double a = b * 2 * M_PI / 16;
                    int face = (int)lrint(atan2(sin(a), -cos(a)) * 512 / M_PI);   /* yaw toward the ship from (cos a, sin a) * d off it */
                    wlive[hero].x = (int32_t)(ax + d * cos(a) * 256); wlive[hero].z = (int32_t)(az + d * sin(a) * 256);
                    wlive[hero].yaw = (uint16_t)((face + (off == 2 ? 256 : off * 128)) & 1023);
                    wreg.up = (int16_t)lrint(mins[mi] * 256);   /* looking at the hero as on foot (70 at 6.9 up, 14 back: 5 above the line to it) */
                    wreg.pitch = (uint16_t)((int)lrint(atan2(mins[mi], 14) * 512 / M_PI) - 5);
                    w_snapshot(&c);
                    lv_floor(&c, hero, mins[mi], wreg.back);
                    lv_render(&c, 0, -1, rgb, &st);
                    lv_objcost(&o);
                    if (o.tiles[5] > st_t) st_t = o.tiles[5];
                    if (o.lines[5] > st_l) st_l = o.lines[5];
                    if (o.all_tiles > al_t) al_t = o.all_tiles;
                    if (o.all_lines > al_l) al_l = o.all_lines;
                }
        printf("  %5.1f cells  |        %4d  %5d |             %4d  %5d%s\n", mins[mi], st_t, st_l, al_t, al_l,
               st_l <= 64 && al_t <= 67 && al_l <= 120 ? "   fits (ship <= 64 lines, set <= 67 tiles, <= 120 lines)" : "");
    }
    return 0;
}

/* ---- a whole world (built with -DGN=2048): 40 places, streamed into the engine's slots ----
 * Towns, castles and windmills (5 in every 5: 3 towns, a castle, a windmill) on flat dry land, at
 * least LV_SPACE cells apart (wrapped); fewer fit, the spacing eases 10% a round. The engine has 64
 * slots, as the cart: a place becomes live within LV_IN cells of the camera and is let go past
 * LV_OUT, at the copy of it nearest the camera (the world wraps; the slots' coordinates don't). */
#define LV_NPL   40
#define LV_SPACE 190.0
#define LV_IN    220.0
#define LV_OUT   260.0
typedef struct { int32_t x, z; int kind, yaw, slot; } lv_place;
static lv_place lv_pl[LV_NPL];
static int lv_npl, lv_start = -1;
static uint32_t lv_rs = 2026;
static int lv_rand(int n) { lv_rs = lv_rs * 1103515245u + 12345u; return (int)((lv_rs >> 8) % (uint32_t)n); }
static double lv_wrapd(double d) { while (d > GN / 2) d -= GN; while (d < -GN / 2) d += GN; return d; }
static int lv_flat(int cx, int cz) {                     /* 7 x 7 cells dry, below the rock line (155: the bake's), nearly flat, no lava */
    int u, v, lo = 999, hi = -1;
    for (v = -3; v <= 3; v++)
        for (u = -3; u <= 3; u++) {
            int h = CELL(hgtg, cx + u, cz + v);
            if (CELL(hraw, cx + u, cz + v) < SEA + 3 || vo_lava(cx + u, cz + v)) return 0;
            lo = h < lo ? h : lo; hi = h > hi ? h : hi;
        }
    return hi - lo < 14 && hi < 150;
}
static void lv_places_make(const char *mappath) {
    static uint8_t img[512 * 512 * 3];
    double sp = LV_SPACE, best = 1e9;
    int k, x, z;
    while (lv_npl < LV_NPL && sp > 60) {
        int tries;
        for (tries = 0; tries < 60000 && lv_npl < LV_NPL; tries++) {
            int cx = lv_rand(GN), cz = lv_rand(GN), ok = 1;
            if (!lv_flat(cx, cz)) continue;
            for (k = 0; k < lv_npl && ok; k++)
                if (hypot(lv_wrapd(cx - lv_pl[k].x / 256.0), lv_wrapd(cz - lv_pl[k].z / 256.0)) < sp) ok = 0;
            if (!ok) continue;
            lv_pl[lv_npl] = (lv_place){ cx * 256 + 128, cz * 256 + 128, lv_npl % 5 == 3 ? 1 : lv_npl % 5 == 4 ? 2 : 0, lv_rand(1024), -1 };
            lv_npl++;
        }
        if (lv_npl < LV_NPL) sp *= 0.9;
    }
    for (k = 0; k < lv_npl; k++) {                       /* the start: the place nearest the volcano */
        double d = hypot(lv_wrapd(lv_pl[k].x / 256.0 - vo_x), lv_wrapd(lv_pl[k].z / 256.0 - vo_z));
        if (d < best) { best = d; lv_start = k; }
    }
    printf("world: %d x %d cells, %d places (spacing %.0f cells), the start %d cells from the volcano\n", GN, GN, lv_npl, sp, (int)best);
    /* the map: a pixel each 4 x 4 cells, the day's colours, shaded; places marked (towns white, castles
       magenta, windmills yellow, the start cyan), the volcano red */
    for (z = 0; z < 512; z++)
        for (x = 0; x < 512; x++) {
            int m = CELL(mat, x * (GN / 512), z * (GN / 512)), sh = CELL(shd, x * (GN / 512), z * (GN / 512)), c;
            for (c = 0; c < 3; c++) {
                int v = PAL1[m][c] * 8 * (m <= 2 || m == 11 || m == 13 ? 40 : 20 + sh) / 40;
                img[(z * 512 + x) * 3 + c] = (uint8_t)(v > 255 ? 255 : v);
            }
        }
    for (k = -1; k < lv_npl; k++) {
        int px = k < 0 ? vo_x * 512 / GN : lv_pl[k].x / 256 * 512 / GN, pz = k < 0 ? vo_z * 512 / GN : lv_pl[k].z / 256 * 512 / GN, u, v;
        static const uint8_t COL[5][3] = { { 255, 255, 255 }, { 255, 0, 255 }, { 255, 255, 0 }, { 0, 255, 255 }, { 255, 0, 0 } };
        const uint8_t *col = COL[k < 0 ? 4 : k == lv_start ? 3 : lv_pl[k].kind];
        int r = k < 0 ? 4 : 2;
        for (v = -r; v <= r; v++)
            for (u = -r; u <= r; u++) {
                int q = (((pz + v) & 511) * 512 + ((px + u) & 511)) * 3;
                if (k < 0 && abs(u) < r && abs(v) < r) continue;   /* the volcano: a ring */
                img[q] = col[0]; img[q + 1] = col[1]; img[q + 2] = col[2];
            }
    }
    {   /* (write_png exits when it can't write: the map open in a viewer mustn't stop the world) */
        FILE *t = fopen(mappath, "ab");
        if (!t) { printf("world: couldn't write the map %s (open elsewhere?): carrying on\n", mappath); return; }
        fclose(t);
    }
    write_png(mappath, img, 512, 512, 1);
    printf("world: the map is %s\n", mappath);
}
/* ---- the places' labels (John, 2026-11-08): pre-rendered bitmaps on BG2, not a font in VRAM ----
 * The world tool draws each place's name once, in a small proportional font (5 pixels tall, capitals),
 * with a one-pixel dark outline so it reads over snow, sand or sky: a strip 7 lines tall (one row of
 * 8 x 8 tiles), cut into tiles that don't follow the letters. It lives with the area's data (PSRAM);
 * when the hero touches the place's zone (the engine reports it: the pass map's zone, as the towns'),
 * the game copies that strip into BG2's tiles in a window (32 B a tile) and points BG2's band at it:
 * scroll it over the place, window 2 to its width, priority set (over BG1's picture). Nothing in OBJ,
 * no siphon line lost. The slot is the BG2 moon's old block, the tilemap's rows 24-31: one row of BG2's
 * map and LV_LTILES tiles, a strip up to 112 pixels. */
/* touching: the core's zone says which place (its 2 x 2 blocks reach ~2 cells past the walls), then the
   game (a few multiplies for the one place, a frame) asks how far the hero is from that place's footprint
   box, turned with it: within LV_TOUCH cells of its walls */
#define LV_TOUCH 0.75
static double lv_touch_dist(int k, i64 hx8, i64 hz8) {
    const lv_place *p = &lv_pl[k];
    double ux = SIN[(p->yaw + 256) & 1023] / 16384.0, uz = -SIN[p->yaw & 1023] / 16384.0;   /* the box's +x, as shapes_at turns it */
    double dx = lv_wrapd(hx8 / 256.0 - p->x / 256.0), dz = lv_wrapd(hz8 / 256.0 - p->z / 256.0);
    double lx = dx * ux + dz * uz, lz = -dx * uz + dz * ux, half = wsh[3].hx / 16.0;   /* (the footprint's half side, scale 16) */
    double ox = fabs(lx) - half, oz = fabs(lz) - half;
    return hypot(ox > 0 ? ox : 0, oz > 0 ? oz : 0);
}
#ifndef LV_ZONE_R
#define LV_ZONE_R 3.6                                  /* the zone's radius, cells: the footprint (a box 2.3 cells each way, solid) stops the hero 2.6-3.5
                                                            cells out, its corners the farthest; with the 2 x 2 blocks, 3.6 the least that catches every touch
                                                            (LVZONETEST: 3.0 missed 12 of 524); LV_TOUCH then narrows it to the walls */
#endif
#define LV_LTILES 14
#define LV_LW     (LV_LTILES * 8)
static const char *LV_FONT[] = {                         /* a glyph: its character, then 5 rows ('#' ink) */
    "A", ".#.", "#.#", "###", "#.#", "#.#",      "B", "##.", "#.#", "##.", "#.#", "##.",
    "C", ".##", "#..", "#..", "#..", ".##",      "D", "##.", "#.#", "#.#", "#.#", "##.",
    "E", "###", "#..", "##.", "#..", "###",      "F", "###", "#..", "##.", "#..", "#..",
    "G", ".##.", "#...", "#.##", "#..#", ".##.", "H", "#.#", "#.#", "###", "#.#", "#.#",
    "I", "#", "#", "#", "#", "#",                "J", "..#", "..#", "..#", "#.#", ".#.",
    "K", "#.#", "#.#", "##.", "#.#", "#.#",      "L", "#..", "#..", "#..", "#..", "###",
    "M", "#...#", "##.##", "#.#.#", "#...#", "#...#", "N", "#..#", "##.#", "#.##", "#..#", "#..#",
    "O", ".##.", "#..#", "#..#", "#..#", ".##.", "P", "##.", "#.#", "##.", "#..", "#..",
    "Q", ".##.", "#..#", "#..#", "#.#.", ".#.#", "R", "##.", "#.#", "##.", "#.#", "#.#",
    "S", ".##", "#..", ".#.", "..#", "##.",      "T", "###", ".#.", ".#.", ".#.", ".#.",
    "U", "#.#", "#.#", "#.#", "#.#", "###",      "V", "#.#", "#.#", "#.#", "#.#", ".#.",
    "W", "#...#", "#...#", "#.#.#", "##.##", "#...#", "X", "#.#", "#.#", ".#.", "#.#", "#.#",
    "Y", "#.#", "#.#", ".#.", ".#.", ".#.",      "Z", "###", "..#", ".#.", "#..", "###",
    "'", "#", "#", ".", ".", ".",                "-", "..", "..", "##", "..", "..",
    " ", "..", "..", "..", "..", "..",
};
#define LV_NGLYPH (int)(sizeof LV_FONT / sizeof LV_FONT[0] / 6)
static char lv_name[LV_NPL][32];
static uint8_t lv_lbl[LV_NPL][8][LV_LW];                 /* 0 clear, 1 outline, 2 ink */
static int lv_lblw[LV_NPL];
static const uint8_t LV_LPAL[3][3] = { { 0, 0, 0 }, { 3, 3, 6 }, { 31, 29, 22 } };   /* BG2's palette: clear, the outline, the ink */
static int lv_glyph(char ch) {                           /* the glyph's index, or -1 */
    int g;
    for (g = 0; g < LV_NGLYPH; g++) if (LV_FONT[g * 6][0] == ch) return g;
    return -1;
}
static void lv_label_make(int k) {
    static const char *A[] = { "Al", "Bel", "Cor", "Dun", "El", "Fen", "Gar", "Hal", "Ir", "Kel", "Lor", "Mar", "Nor", "Or", "Pel", "Ros", "Sel", "Tor", "Ul", "Var", "Wyn", "Yr" };
    static const char *B[] = { "", "an", "en", "i", "o", "ra", "ven", "" };
    static const char *C[] = { "ford", "wick", "holm", "dale", "mere", "stead", "ton", "burgh", "more", "gate", "reach", "fall" };
    uint32_t h = hash2(k * 977 + 13, 4242);
    char nm[24], up[32];
    const char *t;
    int i, x, y, gx;
    static uint8_t ink[8][LV_LW + 8];
    snprintf(nm, sizeof nm, "%s%s%s", A[h % 22], B[(h >> 8) % 8], C[(h >> 16) % 12]);
    snprintf(lv_name[k], sizeof lv_name[k], lv_pl[k].kind == 1 ? "Castle %s" : lv_pl[k].kind == 2 ? "%s Mill" : "%s", nm);
    for (i = 0; lv_name[k][i] && i < 31; i++) up[i] = (char)toupper((unsigned char)lv_name[k][i]);
    up[i] = 0;
    memset(ink, 0, sizeof ink);
    gx = 1;                                              /* (column 0: the outline) */
    for (t = up; *t; t++) {
        int gi = lv_glyph(*t), w;
        if (gi < 0) continue;
        w = (int)strlen(LV_FONT[gi * 6 + 1]);            /* (its rows follow its character in the table) */
        for (y = 0; y < 5; y++)
            for (x = 0; x < w; x++)
                if (LV_FONT[gi * 6 + 1 + y][x] == '#' && gx + x < LV_LW + 7) ink[1 + y][gx + x] = 1;
        gx += w + 1;
    }
    lv_lblw[k] = gx;                                     /* (the last gap is the right outline column) */
    memset(lv_lbl[k], 0, sizeof lv_lbl[k]);
    for (y = 0; y < 7; y++)
        for (x = 0; x < lv_lblw[k] && x < LV_LW; x++) {
            int u, v, by_ink = 0;                        /* (not "near": windows.h defines it away) */
            if (ink[y][x]) { lv_lbl[k][y][x] = 2; continue; }
            for (v = -1; v <= 1; v++) for (u = -1; u <= 1; u++)
                if (y + v >= 0 && y + v < 8 && x + u >= 0 && x + u < LV_LW + 8 && ink[y + v][x + u]) by_ink = 1;
            lv_lbl[k][y][x] = (uint8_t)(by_ink ? 1 : 0);
        }
}
static void lv_labels_make(const char *sheetpath) {
    static uint8_t img[(LV_NPL * 10) * (LV_LW + 8) * 3];
    int k, x, y, c, maxw = 0, over = 0, H = LV_NPL * 10, W = LV_LW + 8;
    for (k = 0; k < lv_npl; k++) {
        lv_label_make(k);
        pass_zone(lv_pl[k].x, lv_pl[k].z, LV_ZONE_R, k + 1);   /* its zone: a ring round the place, the engine reports it */
        if (lv_lblw[k] > maxw) maxw = lv_lblw[k];
        if (lv_lblw[k] > LV_LW) over++;
    }
    printf("labels: %d places, the widest %d pixels (%d tiles, %d B to upload), %d too wide for the %d-tile slot\n",
           lv_npl, maxw, (maxw + 7) / 8, (maxw + 7) / 8 * 32, over, LV_LTILES);
    for (y = 0; y < H; y++)                              /* a sheet of them all over a mid grey, the slot's width marked */
        for (x = 0; x < W; x++) {
            int k2 = y / 10, ly = y % 10 - 1, v = k2 < lv_npl && ly >= 0 && ly < 8 && x < LV_LW ? lv_lbl[k2][ly][x] : 0;
            for (c = 0; c < 3; c++)
                img[(y * W + x) * 3 + c] = v ? (uint8_t)(LV_LPAL[v][c] * 255 / 31) : x == LV_LW ? 200 : (x / 8 + k2) & 1 ? 120 : 132;
        }
    {
        FILE *t = fopen(sheetpath, "ab");
        if (!t) { printf("labels: couldn't write %s (open elsewhere?)\n", sheetpath); return; }
        fclose(t);
    }
    write_png(sheetpath, img, W, H, 3);
    printf("labels: the sheet is %s (tile columns shaded)\n", sheetpath);
}
/* the label over the place the hero touches, as BG2 would show it: above the object, clipped to the picture */
static void lv_label_draw(uint8_t *rgb, const camera *c, int k) {
    lv_place *p = &lv_pl[k];
    double dx = lv_wrapd(p->x / 256.0 - c->x / 256.0), dz = lv_wrapd(p->z / 256.0 - c->z / 256.0);
    i64 wx = c->x + (i64)(dx * 256), wz = c->z + (i64)(dz * 256);
    vtx v = transform_q(c, wx, wz, ground8(wx, wz) + (i64)(4.5 * 256 / HS * 256));   /* 4.5 cells up (height x 256): over the object */
    int x0, y0, x, y, w = lv_lblw[k] < LV_LW ? lv_lblw[k] : LV_LW, cc;
    if (v.cz < ZNEAR) return;
    project(&v);
    x0 = (int)(v.x >> 4) - w / 2; y0 = (int)(v.y >> 4) - 8;
    for (y = 0; y < 8; y++)
        for (x = 0; x < w; x++) {
            int sx = x0 + x, sy = y0 + y, val = lv_lbl[k][y][x];
            if (!val || sx < 0 || sx >= SW || sy < 0 || sy >= SH) continue;
            for (cc = 0; cc < 3; cc++) rgb[(sy * SW + sx) * 3 + cc] = (uint8_t)(LV_LPAL[val][cc] * 255 / 31);
        }
}

static void lv_places_stream(i64 camx, i64 camz, int slot0) {
    int k, s;
    for (k = 0; k < lv_npl; k++) {
        lv_place *p = &lv_pl[k];
        double dx = lv_wrapd(p->x / 256.0 - camx / 256.0), dz = lv_wrapd(p->z / 256.0 - camz / 256.0), d = hypot(dx, dz);
        int32_t wx = (int32_t)(camx + dx * 256), wz = (int32_t)(camz + dz * 256);   /* its copy nearest the camera */
        int need = p->kind == 2 ? 2 : 1;
        if (p->slot >= 0 && d > LV_OUT) {                /* let go */
            for (s = p->slot; s < p->slot + need; s++) { memset(&wlive[s], 0, sizeof wlive[s]); wst[s].anim = 0xFF; wst[s].spare = 0; }
            p->slot = -1;
            continue;
        }
        if (p->slot < 0 && d < LV_IN) {                  /* take free slots */
            for (s = slot0; s + need <= 64; s++) if (!wlive[s].flags && (need == 1 || !wlive[s + 1].flags)) break;
            if (s + need > 64) continue;
            p->slot = s;
            memset(&wlive[s], 0, sizeof wlive[s]);
            wlive[s].scale = 16; wlive[s].yaw = (uint16_t)p->yaw; wlive[s].preset = 2; wlive[s].layer = 1;
            wlive[s].flags = WF_SHOWN | WF_SHADOW | WF_SITS | WF_SOLID | WF_COLLIDES;
            wlive[s].mesh = (uint8_t)(p->kind == 0 ? 0 : p->kind == 1 ? 13 : 14);
            wst[s].anim = 0xFF; wst[s].spare = (uint8_t)(p->kind == 0 ? 0 : p->kind == 1 ? 6 : 7);
            if (p->kind == 2) {                          /* the sails, turning */
                memset(&wlive[s + 1], 0, sizeof wlive[s + 1]);
                wlive[s + 1].z = (int32_t)(0.75 * 256); wlive[s + 1].y = (int32_t)(1.9 * 256 * 256 / HS); wlive[s + 1].scale = 16; wlive[s + 1].mesh = 15;
                wlive[s + 1].flags = WF_SHOWN | WF_SHADOW | WF_CHILD; wlive[s + 1].preset = 3; wlive[s + 1].parent = (uint8_t)s; wlive[s + 1].layer = 1;
                wst[s + 1] = (wastate){ 2, WAC_RUN, 16, 7 };
            }
        }
        if (p->slot >= 0) { wlive[p->slot].x = wx; wlive[p->slot].z = wz; }
    }
}

static int live_main(int argc, char **argv) {
    static uint8_t rgb[SW * SH * 3];
    static const char *mname[4] = { "WALK", "RISING", "FLYING", "LANDING" };
    static const char *cname[3] = { "by height", "flying's", "walking's" };
    WNDCLASSA wc;
    RECT wr = { 0, 0, SW * LV_SCALE, SH * LV_SCALE };
    int kfly = opt_curv, kwalk, i, k, slot = 0, ntown = 0, hero, ship, mode = LV_WALK, f = 0, pitch_off = 0;
    i64 t64 = 60 * 64;                                  /* the clock, 1/65536 of a day: 0 = noon at x = 0 */
    double ms = 0;
    char msg[128] = "";
    int msg_t = 0;
    /* the on-foot camera: the landed ship's (set at each touchdown); before the first landing, the
       ship's lowest view with its clearance added back */
    double walk_back = 14, walk_up = 5, walk_pitch = 70, cam_pitch = 70, cam_min;
    int walk_k;
    int32_t hx, hz;
    int probe = argc >= 2 && !strcmp(argv[1], "probe");
    if (probe) { argc--; argv++; }
    if (!opt_curvc && argc < 3) kfly = CURV_K(opt_worldc);   /* the world's true curve unless told */
    kwalk = kfly / 4;
    if (argc >= 2) kwalk = atoi(argv[1]);
    if (argc >= 3) kfly = atoi(argv[2]);
    opt_bands = 0; opt_adaptive = 0; opt_sprites = 1;

    /* the world, as wfly sets it up: the towns, their walkers and lanterns (a whole world: its 40
       places, streamed in as the camera nears them) */
    w_reset();
    wpre[1].climb = 64;                                  /* the airship climbs and sinks 240 height units a second (the checks' preset: 6, ~22): John,
                                                            2026-11-07, a second at most: sea level to over every mountain is ~220 */
    wpre[0].top = 40;                                    /* the hero walks twice as fast (John, 2026-11-07): ~9.4 cells a second (the checks' 20: 4.7), */
    wpre[0].boost = 24;                                  /* Shift runs at x1.5, ~14 (the walk animation keeps pace: it runs by distance) */
    wpre[0].accel = 6;
    wpre[1].top = 128;                                 /* and flies twice as fast (John, 2026-11-07): 30 cells a second, 60 with boost (x2); */
    wpre[1].accel = 4;                                   /* (the checks' 64: 15 and 30) and gets there twice as quickly */
    w_choose_pass();
    pass_build();
    if (BIGWORLD) {
        char mp[64];
        snprintf(mp, sizeof mp, "build/r3d_world%d_map.png", GN);   /* one a size */
        lv_places_make(mp);
        snprintf(mp, sizeof mp, "build/r3d_world%d_labels.png", GN);
        lv_labels_make(mp);
    }
    else fly_sprites_init();
    for (i = 0; !BIGWORLD && i < nmoam && slot < 40; i++) {
        int32_t x = moam[i].x, z = moam[i].z, g;
        if (moam[i].mesh != 0) continue;
        g = (int32_t)(ground8(x, z) >> 8);
        memset(&wlive[slot], 0, sizeof wlive[slot]);
        wlive[slot].x = x; wlive[slot].z = z; wlive[slot].yaw = moam[i].yaw; wlive[slot].scale = 16; wlive[slot].mesh = 0;
        wlive[slot].flags = WF_SHOWN | WF_SHADOW | WF_SITS | WF_SOLID | WF_COLLIDES; wlive[slot].preset = 2; wlive[slot].layer = 1;
        pass_zone(x, z, 5, ntown + 1);
        if (ntown < 7) wlt[ntown] = (wlight){ x, z, (int16_t)((g + 40) * 16), 12, 26, 0xFF, 0 };
        slot++;
        for (k = 0; k < 2; k++) {
            double a = k * M_PI + ntown;
            wsprite *w = &wlive[slot];
            memset(w, 0, sizeof *w);
            w->x = (int32_t)(x + 4.5 * cos(a) * 256); w->z = (int32_t)(z + 4.5 * sin(a) * 256);
            w->yaw = (uint16_t)(lrint(-a * 512 / M_PI + 256) & 1023); w->scale = 12; w->mesh = 1;
            w->flags = WF_SHOWN | WF_SHADOW | WF_SITS | WF_MOVES | WF_COLLIDES; w->fwd = 12; w->vyaw = (int8_t)(k ? 4 : -4); w->layer = 1;
            wst[slot] = (wastate){ 0, WAC_RUN | WAC_MOTION, 12, 0 };
            slot++;
        }
        ntown++;
    }
    /* the hero, near the first town; a castle ahead and a windmill (objmock's) */
    if (BIGWORLD && lv_start >= 0) { hx = lv_pl[lv_start].x; hz = lv_pl[lv_start].z; }
    else { hx = wlive[0].x; hz = wlive[0].z; }
    if (!objmock_land(&hx, &hz, 0.3, 7, 30)) { hx += 7 * 256; }
    hero = slot++;
    memset(&wlive[hero], 0, sizeof wlive[hero]);
    wlive[hero].x = hx; wlive[hero].z = hz; wlive[hero].scale = 16; wlive[hero].mesh = 7;
    wlive[hero].flags = WF_SHOWN | WF_SHADOW | WF_SITS | WF_MOVES | WF_PAD | WF_COLLIDES; wlive[hero].preset = 0; wlive[hero].layer = 1;
    wst[hero] = (wastate){ 3, WAC_RUN | WAC_MOTION, 12, 4 };
    wan[3] = (wanim){ 1, 4, 4, WA_LOOP, 0, 0, 0, 6, 1, 16 };
    if (BIGWORLD && getenv("LVATPLACE") && lv_start >= 0) {   /* (a test: the hero in the start place's zone, 4.5 cells west of it, facing it) */
        wlive[hero].x = lv_pl[lv_start].x - (int32_t)(4.5 * 256); wlive[hero].z = lv_pl[lv_start].z; wlive[hero].yaw = 0;
    } else if (BIGWORLD) {                               /* facing the volcano */
        double dx = lv_wrapd(vo_x - hx / 256.0), dz = lv_wrapd(vo_z - hz / 256.0);
        wlive[hero].yaw = (uint16_t)((int)lrint(atan2(-dz, dx) * 512 / M_PI) & 1023);
    } else {
        int32_t cx2 = hx, cz2 = hz, wx2 = hx, wz2 = hz;
        int castle, mill, sails;
        if (!objmock_land(&cx2, &cz2, 0.3, 10, 40)) { cx2 = hx + 12 * 256; cz2 = hz; }
        castle = slot++;
        memset(&wlive[castle], 0, sizeof wlive[castle]);
        wlive[castle].x = cx2; wlive[castle].z = cz2; wlive[castle].yaw = 128; wlive[castle].scale = 16; wlive[castle].mesh = 13;
        wlive[castle].flags = WF_SHOWN | WF_SHADOW | WF_SITS | WF_SOLID | WF_COLLIDES; wlive[castle].preset = 2; wlive[castle].layer = 1;
        wst[castle].spare = 6;
        if (!objmock_land(&wx2, &wz2, 1.0, 8, 30)) { wx2 = hx + 6 * 256; wz2 = hz + 8 * 256; }
        mill = slot++;
        memset(&wlive[mill], 0, sizeof wlive[mill]);
        wlive[mill].x = wx2; wlive[mill].z = wz2; wlive[mill].yaw = 700; wlive[mill].scale = 16; wlive[mill].mesh = 14;
        wlive[mill].flags = WF_SHOWN | WF_SHADOW | WF_SITS | WF_SOLID | WF_COLLIDES; wlive[mill].preset = 2; wlive[mill].layer = 1;
        wst[mill].spare = 7;
        sails = slot++;
        memset(&wlive[sails], 0, sizeof wlive[sails]);
        wlive[sails].z = (int32_t)(0.75 * 256); wlive[sails].y = (int32_t)(1.9 * 256 * 256 / HS); wlive[sails].scale = 16; wlive[sails].mesh = 15;
        wlive[sails].flags = WF_SHOWN | WF_SHADOW | WF_CHILD; wlive[sails].preset = 3; wlive[sails].parent = (uint8_t)mill; wlive[sails].layer = 1;
        wst[sails] = (wastate){ 2, WAC_RUN, 16, 7 };
        wlive[hero].yaw = (uint16_t)((int)lrint(atan2(-(double)(cz2 - hz), (double)(cx2 - hx)) * 512 / M_PI) & 1023);   /* facing the castle */
    }
    ship = slot++;                                       /* the airship: hidden until boarded */
    memset(&wlive[ship], 0, sizeof wlive[ship]);
    wlive[ship].scale = 16; wlive[ship].mesh = 12; wlive[ship].preset = 1; wlive[ship].layer = 1;
    wst[ship] = (wastate){ 1, WAC_RUN, 16, 5 };
    wlt[7] = (wlight){ 0, 0, -40, 9, 18, (uint8_t)ship, 0 };   /* the ship's lamp */
    wreg.padslot = (uint8_t)hero;
    wreg.cam_mode = 1; wreg.follow = (uint8_t)hero;
    if (getenv("LVYAW")) wlive[hero].yaw = (uint16_t)(atoi(getenv("LVYAW")) & 1023);   /* (a test: the start's heading) */
    walk_up = 5 + wpre[1].clear * HS / 256.0;           /* (the presets exist now) */
    walk_k = kwalk;
    /* the least camera height, cells. `live probe` (the hero walked up to the moored ship from every side):
       at 12 the whole sprite layer's worst is 66 of a set's 67 tiles, at 14 64, at 16 58 (and the ship 46
       tiles, 51 lines; all sprites 93 of 120 lines): 16, with room for the allocator's rounding */
    cam_min = argc >= 4 ? atof(argv[3]) : 16;
    if (probe) return lv_probe(hero, ship, kwalk);
    if (BIGWORLD && getenv("LVZONETEST")) {              /* (a test, no window: every place walked at from 16 sides until its walls stop the
                                                            hero; there its zone must show; 1.5 cells back from there it mustn't) */
        int k, d, t, hit = 0, miss = 0, tries = 0, stopped;
        for (k = 0; k < lv_npl; k++) {
            lv_places_stream(lv_pl[k].x, lv_pl[k].z, ship + 1);   /* the place live (its footprint solid) */
            for (d = 0; d < 16; d++) {
                double a = d * 2 * M_PI / 16;
                int32_t sx = lv_pl[k].x + (int32_t)(9 * cos(a) * 256), sz = lv_pl[k].z + (int32_t)(9 * sin(a) * 256);
                int cx2 = sx >> 8, cz2 = sz >> 8;
                if (!(pflag[PIDX(cx2, cz2)] & PF_WALK)) continue;   /* (a start on unwalkable ground: skip) */
                wlive[hero].x = sx; wlive[hero].z = sz; wlive[hero].fwd = 0;
                wlive[hero].yaw = (uint16_t)((int)lrint(atan2(sin(a), -cos(a)) * 512 / M_PI) & 1023);   /* facing the place */
                stopped = 0;
                for (t = 0; t < 240 && !stopped; t++) {
                    int32_t px = wlive[hero].x, pz = wlive[hero].z;
                    wreg.pad = PAD_Y; w_step();
                    if (wlive[hero].x == px && wlive[hero].z == pz) stopped = 1;
                }
                if (!stopped) continue;
                tries++;
                {
                    double dd = hypot(wlive[hero].x / 256.0 - lv_pl[k].x / 256.0, wlive[hero].z / 256.0 - lv_pl[k].z / 256.0);
                    if (dd > 4.2) { tries--; continue; }  /* stopped by the ground (a step, a slope), not the walls: not touching */
                    pose_all();
                    if ((wres[hero].zone & 63) == k + 1 && lv_touch_dist(k, wp[hero].x, wp[hero].z) <= LV_TOUCH) hit++;
                    else { miss++; if (getenv("LVZONEDBG")) printf("  miss: place %d side %d, stopped %.2f cells out\n", k, d, dd); }
                }
            }
            lv_places_stream(lv_pl[k].x + 1000 * 256, lv_pl[k].z, ship + 1);   /* let it go */
        }
        {   /* how far out the zone reaches at most, and how close the walls let the hero */
            int32_t k0 = 0; double reach = 0;            /* (not "far": windows.h defines it away) */
            int x, z;
            for (k0 = 0; k0 < lv_npl; k0++)
                for (z = -10; z <= 10; z++)
                    for (x = -10; x <= 10; x++) {
                        int cx2 = (lv_pl[k0].x >> 8) + x, cz2 = (lv_pl[k0].z >> 8) + z;
                        double dd = hypot(cx2 + 0.5 - lv_pl[k0].x / 256.0, cz2 + 0.5 - lv_pl[k0].z / 256.0);
                        if ((pflag[PIDX(cx2, cz2)] & 63) == k0 + 1 && dd > reach) reach = dd;
                    }
            printf("zones: %d walks up to a place's walls: the label showed at %d, not at %d; the zone reaches %.1f cells from a place's middle at most, "
                   "the label within %.2f cells of its walls\n", tries, hit, miss, reach, LV_TOUCH);
        }
        return 0;
    }
    if (getenv("LVWALKTEST")) {                          /* (a test, no window: the pace, walking and running, the best of 8 headings over 2 s) */
        int run, dir, t;
        for (run = 0; run < 2; run++) {
            double best = 0;
            for (dir = 0; dir < 8; dir++) {
                i64 x0, z0;
                wlive[hero].x = hx; wlive[hero].z = hz; wlive[hero].yaw = (uint16_t)(dir * 128); wlive[hero].fwd = 0;
                pose_all(); x0 = wp[hero].x; z0 = wp[hero].z;
                for (t = 0; t < 120; t++) { wreg.pad = (uint16_t)(PAD_Y | (run ? PAD_B : 0)); w_step(); }
                pose_all();
                if (hypot((wp[hero].x - x0) / 256.0, (wp[hero].z - z0) / 256.0) > best) best = hypot((wp[hero].x - x0) / 256.0, (wp[hero].z - z0) / 256.0);
            }
            printf("%s: %.1f cells in 2 s, %.1f cells a second\n", run ? "running" : "walking", best, best / 2);
        }
        return 0;
    }

    /* the window */
    memset(&wc, 0, sizeof wc);
    wc.lpfnWndProc = lv_proc; wc.hInstance = GetModuleHandleA(NULL); wc.lpszClassName = "r3d_live";
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    RegisterClassA(&wc);
    AdjustWindowRect(&wr, WS_OVERLAPPEDWINDOW, FALSE);
    lv_wnd = CreateWindowA("r3d_live", "r3d live", WS_OVERLAPPEDWINDOW | WS_VISIBLE, CW_USEDEFAULT, CW_USEDEFAULT,
                           wr.right - wr.left, wr.bottom - wr.top, NULL, NULL, wc.hInstance, NULL);
    memset(&lv_bmi, 0, sizeof lv_bmi);
    lv_bmi.bmiHeader.biSize = sizeof lv_bmi.bmiHeader; lv_bmi.bmiHeader.biWidth = SW; lv_bmi.bmiHeader.biHeight = -SH;
    lv_bmi.bmiHeader.biPlanes = 1; lv_bmi.bmiHeader.biBitCount = 24; lv_bmi.bmiHeader.biCompression = BI_RGB;
    timeBeginPeriod(1);

    while (!lv_quit) {
        MSG m;
        LARGE_INTEGER q0, q1, qf;
        camera c;
        stats st;
        double alt = 0, t, gnd;
        DWORD start = GetTickCount();
        uint16_t pad = 0;
        while (PeekMessageA(&m, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageA(&m); }
        if (lv_quit) break;

        /* the pad, from the keys */
        if (lv_key('W')) pad |= PAD_Y;
        if (lv_key('S')) pad |= PAD_X;
        if (lv_key('A')) pad |= PAD_L;
        if (lv_key('D')) pad |= PAD_R;
        if (lv_key(VK_LEFT)) pad |= PAD_LEFT;
        if (lv_key(VK_RIGHT)) pad |= PAD_RIGHT;
        if (lv_key(VK_SHIFT)) pad |= PAD_B;
        if (mode != LV_WALK) {
            if (lv_key('E')) pad |= PAD_UP;
            if (lv_key('Q')) pad |= PAD_DOWN;
        }
        if (getenv("LVAUTO")) pad |= PAD_Y | PAD_B;      /* (a test: forward at boost, no hands) */
        if (lv_key(VK_UP)) pitch_off -= 4;
        if (lv_key(VK_DOWN)) pitch_off += 4;
        if (pitch_off < -160) pitch_off = -160;
        if (pitch_off > 120) pitch_off = 120;

        if (lv_space) {                                  /* board, or land */
            lv_space = 0;
            if (mode == LV_WALK) {
                pose_all();
                wlive[ship].x = (int32_t)wp[hero].x; wlive[ship].z = (int32_t)wp[hero].z;
                wlive[ship].y = (int32_t)(ground8(wp[hero].x, wp[hero].z) + 4 * 256);
                wlive[ship].yaw = (uint16_t)wp[hero].yaw;      /* facing as the hero did (the follow camera's convention for both) */
                wlive[ship].fwd = 0; wlive[ship].vx = wlive[ship].vz = wlive[ship].vy = 0;
                wlive[ship].flags = WF_SHOWN | WF_SHADOW | WF_MOVES | WF_PAD | WF_COLLIDES;
                wlive[hero].flags &= (uint8_t)~(WF_SHOWN | WF_MOVES);
                wlive[hero].fwd = 0;
                wreg.padslot = (uint8_t)ship; wreg.follow = (uint8_t)ship;
                mode = LV_RISE;
            } else if (mode == LV_FLY || mode == LV_RISE) mode = LV_LAND;
            else if (mode == LV_LAND) mode = LV_FLY;
        }
        if (lv_tovolcano) {                              /* V: to the foot of the volcano's flow, facing it */
            lv_tovolcano = 0;
            if (!opt_volcano) { snprintf(msg, sizeof msg, "  (no volcano: run with -volcano)"); msg_t = 60; }
            else {
                double A = vo_ang * M_PI / 180, d = VO_FLOW + 10;
                int32_t tx = (int32_t)((vo_x + d * cos(A) + 0.5) * 256), tz = (int32_t)((vo_z + d * sin(A) + 0.5) * 256);
                int slot2 = mode == LV_WALK ? hero : ship, sx2, sz2, rr, found = 0;
                int yaw = (int)lrint(atan2(sin(A), -cos(A)) * 512 / M_PI) & 1023;
                for (rr = 0; rr < 12 && !found && mode == LV_WALK; rr++)   /* on foot: the nearest walkable cell */
                    for (sz2 = -rr; sz2 <= rr && !found; sz2++)
                        for (sx2 = -rr; sx2 <= rr && !found; sx2++)
                            if (pflag[PIDX((tx >> 8) + sx2, (tz >> 8) + sz2)] & PF_WALK) { tx += sx2 * 256; tz += sz2 * 256; found = 1; }
                if (mode != LV_WALK) {                   /* the ship: as high over the ground there as it was */
                    double over = wp[ship].h8 - ground8(wp[ship].x, wp[ship].z);
                    wlive[ship].y = (int32_t)(ground8(tx, tz) + over);
                }
                wlive[slot2].x = tx; wlive[slot2].z = tz; wlive[slot2].yaw = (uint16_t)yaw; wlive[slot2].fwd = 0;
            }
        }
        if (mode == LV_RISE) { pad |= PAD_UP; pad &= (uint16_t)~PAD_DOWN; }
        if (mode == LV_LAND) { pad |= PAD_DOWN; pad &= (uint16_t)~PAD_UP; }

        if (BIGWORLD) {                                  /* the places near what the camera follows, live */
            pose_all();
            lv_places_stream(wp[wreg.follow & 63].x, wp[wreg.follow & 63].z, ship + 1);
        }
        /* the game's 60 Hz: three steps a 20 fps frame */
        for (k = 0; k < 3; k++) {
            i64 before;
            pose_all();
            before = wp[ship].h8;
            wreg.pad = pad;
            w_step();
            pose_all();
            if (mode == LV_LAND && wp[ship].h8 >= before && (wres[ship].status & WR_BUMPED)) {   /* as low as it goes */
                int cx = (int)(wp[ship].x >> 8), cz = (int)(wp[ship].z >> 8);
                if (pflag[PIDX(cx, cz)] & PF_WALK) {
                    /* stepping off to the ship's right (heading yaw: forward (cos, -sin), right (-sin, -cos)),
                       facing as it did: the camera behind the hero has the ship off to one side, not between */
                    i64 sy = SIN[wp[ship].yaw & 1023], cy = SIN[(wp[ship].yaw + 256) & 1023];
                    int side;
                    wlive[hero].x = (int32_t)wp[ship].x; wlive[hero].z = (int32_t)wp[ship].z;   /* (if neither side is walkable: under it) */
                    for (side = 1; side >= -1; side -= 2) {      /* the right, else the left */
                        i64 hx2 = wp[ship].x + ((-4 * 256 * side * sy) >> 14), hz2 = wp[ship].z + ((-4 * 256 * side * cy) >> 14);
                        if (pflag[PIDX((int)(hx2 >> 8), (int)(hz2 >> 8))] & PF_WALK) { wlive[hero].x = (int32_t)hx2; wlive[hero].z = (int32_t)hz2; break; }
                    }
                    wlive[hero].yaw = (uint16_t)wp[ship].yaw;
                    /* on foot, the camera exactly as it was at touchdown: its distance and tilt, and its height
                       over the ground where the hero stands (the ship hovered as low as the ground under it let it) */
                    walk_back = wreg.back / 256.0; walk_pitch = cam_pitch; walk_k = opt_curv;
                    walk_up = wreg.up / 256.0 + (wp[ship].h8 - ground8(wlive[hero].x, wlive[hero].z)) * HS / 65536.0;
                    wlive[hero].flags |= WF_SHOWN | WF_MOVES;
                    wlive[ship].flags &= (uint8_t)~(WF_MOVES | WF_PAD);
                    wlive[ship].fwd = 0;
                    wreg.padslot = (uint8_t)hero; wreg.follow = (uint8_t)hero;
                    mode = LV_WALK;
                    lv_ease = LV_EASE;
                } else {
                    snprintf(msg, sizeof msg, "  (can't land here: find flat dry ground)");
                    msg_t = 60;
                    mode = LV_FLY;
                }
                break;
            }
        }
        pose_all();
        gnd = (double)(ground8(wp[ship].x, wp[ship].z) >> 8);
        if (mode != LV_WALK) alt = wp[ship].h8 / 256.0 - gnd;
        /* cruising: over every mountain (the walls' top, 255, and the clearance, and a margin), so the ship
           never has to find a way round a range; E and Q still take it lower, where ranges block it */
        if (mode == LV_RISE && wp[ship].h8 >= (i64)(255 + wpre[1].clear + 12) * 256) mode = LV_FLY;
        /* the height counted from the landed ship's (it can't sink below its preset's clearance over the
           ground), so landed and on foot are the same view */
        t = mode == LV_WALK ? 0 : lv_clamp((alt - wpre[1].clear) / (LV_CRUISE - wpre[1].clear), 0, 1);

        /* the camera and the curve by height. On foot the camera is the landed airship's: the same
           distance, tilt and height over the ground (the hero stands on it, the ship hovered its
           clearance over it: added back), John: no change on landing */
        if (mode == LV_WALK) {
            wreg.back = (int16_t)lrint(walk_back * 256); wreg.up = (int16_t)lrint(walk_up * 256);
            wreg.pitch = (uint16_t)((int)lrint(walk_pitch + pitch_off) & 1023);
        } else {
            cam_pitch = 70 + 35 * t;
            wreg.back = (int16_t)lrint((14 + 8 * t) * 256);
            wreg.up = (int16_t)lrint((5 + 4 * t) * 256);
            wreg.pitch = (uint16_t)((int)lrint(cam_pitch + pitch_off) & 1023);
        }
        opt_curv = lv_cmode == 1 ? kfly : lv_cmode == 2 ? kwalk : mode == LV_WALK ? walk_k : (int)lrint(kwalk + (kfly - kwalk) * t);

        /* the clock (a 20-minute day; T held: fast), the lanterns, the wind */
        t64 += lv_key('T') ? 400 : 3;
        sun_tod = (int)((t64 >> 6) & 1023); sun_frac = (int)(t64 & 63);
        for (i = 0; i < 8; i++) wlt[i].flags = (uint8_t)(lv_lights ? wlt[i].flags | 1 : wlt[i].flags & ~1);
        wind_x = (i64)f * opt_wind; wind_z = (i64)f * opt_wind / 2;

        w_snapshot(&c);
        lv_floor(&c, wreg.follow, cam_min, wreg.back);
        {   /* the camera follows exactly (John: keep up with the airship's second-long lift and drop), but for
               LV_EASE frames after a landing it eases (~0.5 s), so the hero stepping off beside the ship is a
               glide, not a cut; easing starts from where the camera was */
            static double sx, sz, sy, syaw, spit;
            double dyaw, dpit;
            if (lv_ease <= 0) { sx = c.x; sz = c.z; sy = c.y; syaw = c.yaw; spit = c.pitch; }
            else lv_ease--;
            sx += (c.x - sx) * 0.25; sz += (c.z - sz) * 0.25; sy += (c.y - sy) * 0.25;
            dyaw = fmod(c.yaw - syaw + 1536, 1024) - 512; dpit = fmod(c.pitch - spit + 1536, 1024) - 512;
            syaw = fmod(syaw + dyaw * 0.25 + 1024, 1024); spit = fmod(spit + dpit * 0.25 + 1024, 1024);
            c.x = (i64)lrint(sx); c.z = (i64)lrint(sz); c.y = (i64)lrint(sy);
            c.yaw = (int)lrint(syaw) & 1023; c.pitch = (int)lrint(spit) & 1023;
        }
        QueryPerformanceFrequency(&qf);
        QueryPerformanceCounter(&q0);
        lv_render(&c, f & 1, f ? (f - 1) & 1 : -1, rgb, &st);
        QueryPerformanceCounter(&q1);
        ms = (q1.QuadPart - q0.QuadPart) * 1000.0 / qf.QuadPart;
        if (BIGWORLD) {                                  /* the zone the hero touches: its label on BG2, and A (Enter) enters */
            int zn = mode == LV_WALK ? (wres[hero].zone & 63) : 0, touching = zn >= 1 && zn <= lv_npl ? zn - 1 : -1;
            if (touching >= 0 && lv_touch_dist(touching, wp[hero].x, wp[hero].z) > LV_TOUCH) touching = -1;   /* near, not touching */
            if (touching >= 0) lv_label_draw(rgb, &c, touching);
            if (lv_enter) {
                lv_enter = 0;
                if (touching >= 0) snprintf(msg, sizeof msg, "  ENTERED %.40s (the game hands over to its area)", lv_name[touching]);
                else snprintf(msg, sizeof msg, "  (nothing to enter here)");
                msg_t = 60;
            }
        } else lv_enter = 0;
        for (i = 0; i < SW * SH; i++) { lv_bgr[i * 3] = rgb[i * 3 + 2]; lv_bgr[i * 3 + 1] = rgb[i * 3 + 1]; lv_bgr[i * 3 + 2] = rgb[i * 3]; }
        {
            HDC dc = GetDC(lv_wnd);
            char title[256];
            double hour = fmod(12 + cam_hour(c.x) * 24 / 1024 + 48, 24);
            lv_blit(dc);
            ReleaseDC(lv_wnd, dc);
            if (msg_t > 0 && --msg_t == 0) msg[0] = 0;
            lv_obj o;
            lv_objcost(&o);
            snprintf(title, sizeof title, "r3d live  %s%s  height %.0f  camera %.2f up  k %d (%s)  %02d:%02d  (%.0f, %.0f)  OBJ ship %dt/%dl, all %d/67 tiles %d/120 lines  PC %.1f ms, FPGA %.1f ms%s",
                     mname[mode], opt_flatground ? "  FLAT GROUND" : "", alt, (c.y - (double)ground8(wp[wreg.follow & 63].x, wp[wreg.follow & 63].z) * HS / 256) / 256.0,
                     opt_curv, cname[lv_cmode], (int)hour, (int)((hour - (int)hour) * 60),
                     c.x / 256.0, c.z / 256.0, o.tiles[5], o.lines[5], o.all_tiles, o.all_lines, ms, clocks(&st) / 96000.0, msg);
            SetWindowTextA(lv_wnd, title);
        }
        f++;
        {   /* 20 frames a second, as the cart */
            DWORD el = GetTickCount() - start;
            if (el < 50) Sleep(50 - el);
        }
    }
    timeEndPeriod(1);
    return 0;
}
