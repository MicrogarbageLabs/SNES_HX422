/* ============================================================
 *  w3d.c: the 3D core's world engine, the reference model
 *  (docs/3d-core.md, "The 65816 interface").
 *
 *  The live tables the 65816 writes (mesh sprites, presets, shapes,
 *  lights, the register page), byte for byte as the spec lays them out;
 *  the core's 60 Hz step (the pad, motion, the pass map's walk and fly
 *  rules, solid shapes, sliding, the results and contacts); and the 20 Hz
 *  snapshot the renderer draws (sprite poses resolved, children, the
 *  follow camera, the lights).
 *
 *  Included by r3d_ref.c: it uses the renderer's terrain (hgt, hraw,
 *  CELL, ground8), its meshes, sine table, sprite list and point lights.
 *
 *  r3d_ref [opts] world          the checks (walls, passes, solids,
 *                                contacts against sampling, the layout)
 *  r3d_ref [opts] wfly <dir> <n> a pad-driven flight, stepped at 60 Hz,
 *                                rendered from snapshots at 20
 *  -worldbreak K                 1 walkers ignore WALK, 2 flyers ignore
 *                                the block height, 3 boxes turned the
 *                                wrong way in the narrow test: each must
 *                                fail `world`
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

/* ---- the live tables ---- */
typedef struct {
    int32_t x, z, y;                     /* Q8 cells; height x 256 (above the ground with SITS); a child's: offsets */
    uint16_t yaw, pitch, roll;           /* 1024ths */
    uint8_t scale, mesh, flags, preset, parent;
    int16_t vx, vz, vy, fwd;             /* a TV frame */
    int8_t vyaw;
    uint8_t layer, mask, spare;
} wsprite;
#define WF_SHOWN    0x01
#define WF_SHADOW   0x02
#define WF_SITS     0x04
#define WF_COLLIDES 0x08
#define WF_SOLID    0x10
#define WF_CHILD    0x20
#define WF_MOVES    0x40
#define WF_PAD      0x80

typedef struct { uint8_t mode, top, accel, turn, climb, clear, shape0, nshape, boost; } wpreset;
#define WM_FREE   0
#define WM_WALK   1
#define WM_FLY    2
#define WM_STATIC 3

typedef struct { uint8_t kind, hx, hz, y0, y1; int8_t ox, oz; } wshape;   /* 1/16 cells */
typedef struct { int32_t x, z; int16_t y; uint8_t radius, level, parent, flags; } wlight;
typedef struct { uint8_t status, zone; uint16_t ground; } wresult;
#define WR_BUMPED   1
#define WR_ONGROUND 2
#define WR_CANLAND  4
#define WR_BLOCKED  8

/* the pad word as $4218/$4219 read it */
#define PAD_B     0x8000
#define PAD_Y     0x4000
#define PAD_UP    0x0800
#define PAD_DOWN  0x0400
#define PAD_LEFT  0x0200
#define PAD_RIGHT 0x0100
#define PAD_X     0x0040
#define PAD_L     0x0020
#define PAD_R     0x0010

/* ---- ground fog zones: the live table (16 B each, 8 of them) ----
 * 0-2 x, 3-5 z (Q8 cells), 6 radius (cells), 7 density (16ths), 8-9 the
 * fog's top (height units x 16), 10 flags (bit 0 on), 11-15 spare. The
 * snapshot copies them to the renderer with the rest. */
typedef struct { int32_t x, z; uint8_t radius, density; int16_t top; uint8_t flags; } wfog;
static wfog wfz[8];

static void w_fog_snapshot(void) {
    int i;
    nfsnap = 0;
    for (i = 0; i < 8; i++) {
        const wfog *F = &wfz[i];
        if (!(F->flags & 1) || !F->radius || !F->density) continue;
        fsnap[nfsnap].x = F->x; fsnap[nfsnap].z = F->z; fsnap[nfsnap].top8 = (i64)F->top * 16;
        fsnap[nfsnap].radius = F->radius; fsnap[nfsnap].density = F->density; fsnap[nfsnap].on = 1;
        nfsnap++;
    }
}

static wsprite wlive[64];
static wpreset wpre[16];
static wshape wsh[64];
static wlight wlt[8];
static wresult wres[64];
static uint8_t wcontact[64][2];
static int nwcontact;
static struct {
    uint8_t cam_mode, follow, padslot;
    int32_t cx, cz, cy;                  /* free camera, Q8 cells */
    int16_t back, up;                    /* follow: Q8 cells */
    uint16_t yaw, pitch, pad;
} wreg;
static int opt_worldbreak = 0;

/* ---- the spec's byte layout (a sprite is 32 B) ---- */
static void put24(uint8_t *p, int32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); }
static int32_t get24(const uint8_t *p) { int32_t v = p[0] | p[1] << 8 | p[2] << 16; return v & 0x800000 ? v - 0x1000000 : v; }
static void put16w(uint8_t *p, int v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static int16_t get16w(const uint8_t *p) { return (int16_t)(p[0] | p[1] << 8); }
static void ws_pack(const wsprite *s, uint8_t *b) {
    put24(b + 0, s->x); put24(b + 3, s->z); put24(b + 6, s->y);
    put16w(b + 9, s->yaw); put16w(b + 11, s->pitch); put16w(b + 13, s->roll);
    b[15] = s->scale; b[16] = s->mesh; b[17] = s->flags; b[18] = s->preset; b[19] = s->parent;
    put16w(b + 20, s->vx); put16w(b + 22, s->vz); put16w(b + 24, s->vy); put16w(b + 26, s->fwd);
    b[28] = (uint8_t)s->vyaw; b[29] = s->layer; b[30] = s->mask; b[31] = s->spare;
}
static void ws_unpack(const uint8_t *b, wsprite *s) {
    s->x = get24(b + 0); s->z = get24(b + 3); s->y = get24(b + 6);
    s->yaw = (uint16_t)get16w(b + 9); s->pitch = (uint16_t)get16w(b + 11); s->roll = (uint16_t)get16w(b + 13);
    s->scale = b[15]; s->mesh = b[16]; s->flags = b[17]; s->preset = b[18]; s->parent = b[19];
    s->vx = get16w(b + 20); s->vz = get16w(b + 22); s->vy = get16w(b + 24); s->fwd = get16w(b + 26);
    s->vyaw = (int8_t)b[28]; s->layer = b[29]; s->mask = b[30]; s->spare = b[31];
}

/* ---- the pass map: 2 B per 2 x 2 cells of the 256-cell window ---- */
static uint8_t pblock[128 * 128], pflag[128 * 128];
#define PIDX(x, z) (((((z) >> 1)) & 127) * 128 + ((((x) >> 1)) & 127))   /* x, z: cells (arithmetic shift: floor) */
#define PF_WALK 0x80
#define PF_LAND 0x40
typedef struct { double x0, z0, x1, z1, w; } corridor;
static corridor wpass[4];
static int nwpass;

static double seg_dist(double px, double pz, const corridor *c) {
    double dx = c->x1 - c->x0, dz = c->z1 - c->z0, t = ((px - c->x0) * dx + (pz - c->z0) * dz) / (dx * dx + dz * dz);
    if (t < 0) t = 0;
    if (t > 1) t = 1;
    return hypot(px - (c->x0 + t * dx), pz - (c->z0 + t * dz));
}

/* the tool's job, done here: walk where it's dry, gentle and below the
 * mountains; land where it's flat; walls on the high ground except along
 * the cut passes, where the block height is the ground's own */
static void pass_build(void) {
    int bx, bz, i, j, k;
    for (bz = 0; bz < 128; bz++)
        for (bx = 0; bx < 128; bx++) {
            int hmax = 0, hmin = 255, water = 0, idx = bz * 128 + bx, wall, inpass = 0;
            for (j = 0; j <= 2; j++)
                for (i = 0; i <= 2; i++) {
                    int h = CELL(hgt, bx * 2 + i, bz * 2 + j);
                    if (h > hmax) hmax = h;
                    if (h < hmin) hmin = h;
                    if (i < 2 && j < 2 && CELL(hraw, bx * 2 + i, bz * 2 + j) < SEA) water = 1;
                }
            for (k = 0; k < nwpass; k++) if (seg_dist(bx * 2 + 1, bz * 2 + 1, &wpass[k]) < wpass[k].w) inpass = 1;
            wall = hmax >= 185 && !inpass;
            pblock[idx] = (uint8_t)(wall ? 255 : hmax > 254 ? 254 : hmax);
            pflag[idx] = (uint8_t)((!water && hmax - hmin <= 12 && hmax < 170 ? PF_WALK : 0) | (!water && hmax - hmin <= 5 ? PF_LAND : 0));
        }
}
static void pass_zone(int32_t x, int32_t z, double radius, int zone) {   /* cells within radius of (x, z) Q8 */
    int bx, bz;
    for (bz = -(int)radius / 2 - 1; bz <= (int)radius / 2 + 1; bz++)
        for (bx = -(int)radius / 2 - 1; bx <= (int)radius / 2 + 1; bx++) {
            int cx = (x >> 8) + bx * 2, cz = (z >> 8) + bz * 2;
            if (hypot(cx - x / 256.0, cz - z / 256.0) <= radius) pflag[PIDX(cx, cz)] = (uint8_t)((pflag[PIDX(cx, cz)] & 0xC0) | (zone & 63));
        }
}

/* ---- poses: where each slot is, children resolved ---- */
typedef struct { i64 x, z, h8; int yaw, pitch, roll, ok; } wpose;   /* x, z Q8 cells; h8 the absolute height x 256 */
static wpose wp[64];

static void pose_one(int s, int depth) {
    const wsprite *w = &wlive[s];
    wpose *p = &wp[s];
    if (p->ok || depth > 8) return;
    if ((w->flags & WF_CHILD) && w->parent < 64 && w->parent != s) {
        const wpose *q;
        i64 cy, sy;
        pose_one(w->parent, depth + 1);
        q = &wp[w->parent];
        cy = SIN[(q->yaw + 256) & 1023]; sy = SIN[q->yaw & 1023];
        p->x = q->x + ((w->x * cy + w->z * sy) >> 14);  /* the parent's yaw, as the renderer's: x' = c x + s z, z' = -s x + c z */
        p->z = q->z + ((-w->x * sy + w->z * cy) >> 14);
        p->h8 = q->h8 + w->y;
        p->yaw = (q->yaw + w->yaw) & 1023; p->pitch = (q->pitch + w->pitch) & 1023; p->roll = (q->roll + w->roll) & 1023;
    } else {
        p->x = w->x; p->z = w->z;
        p->h8 = (w->flags & WF_SITS) ? ground8(w->x, w->z) + w->y : w->y;
        p->yaw = w->yaw & 1023; p->pitch = w->pitch & 1023; p->roll = w->roll & 1023;
    }
    p->ok = 1;
}
static void pose_all(void) {
    int s;
    for (s = 0; s < 64; s++) wp[s].ok = 0;
    for (s = 0; s < 64; s++) pose_one(s, 0);
}

/* ---- shapes in the world ---- */
typedef struct { int kind; double cx, cz, ux, uz, hx, hz, y0, y1; } wshapew;   /* cells; y in cells too */

/* a slot's shapes at (x, z Q8, yaw, base h8): the preset's, scaled */
static int shapes_at(int s, i64 x, i64 z, int yaw, i64 h8, wshapew *out) {
    const wsprite *w = &wlive[s];
    const wpreset *p = &wpre[w->preset & 15];
    double c = SIN[(yaw + 256) & 1023] / 16384.0, sn = SIN[yaw & 1023] / 16384.0, k = w->scale / 16.0, base = h8 * HS / 65536.0;
    int i, n = 0;
    for (i = 0; i < p->nshape && i < 8; i++) {
        const wshape *h = &wsh[(p->shape0 + i) & 63];
        double ox = h->ox / 16.0 * k, oz = h->oz / 16.0 * k;
        double ang = opt_worldbreak == 3 ? -1 : 1;     /* -worldbreak 3: the boxes turned the wrong way */
        out[n].kind = h->kind;
        out[n].cx = x / 256.0 + c * ox + sn * oz;       /* local +x -> (c, -s), +z -> (s, c) */
        out[n].cz = z / 256.0 - sn * ox + c * oz;
        out[n].ux = c; out[n].uz = -sn * ang;
        out[n].hx = h->hx / 16.0 * k; out[n].hz = (h->kind ? h->hx : h->hz) / 16.0 * k;
        out[n].y0 = base + h->y0 / 16.0 * k; out[n].y1 = base + h->y1 / 16.0 * k;
        n++;
    }
    return n;
}

static int box_circle(const wshapew *b, double px, double pz, double r) {
    double dx = px - b->cx, dz = pz - b->cz;
    double lx = dx * b->ux + dz * b->uz, lz = -dx * b->uz + dz * b->ux;   /* into the box's frame: +x (ux, uz), +z (-uz, ux) */
    double qx = lx < -b->hx ? -b->hx : lx > b->hx ? b->hx : lx, qz = lz < -b->hz ? -b->hz : lz > b->hz ? b->hz : lz;
    return (lx - qx) * (lx - qx) + (lz - qz) * (lz - qz) <= r * r;
}
static int box_box(const wshapew *a, const wshapew *b) {
    const wshapew *s[2] = { a, b };
    int i, k;
    for (i = 0; i < 2; i++)
        for (k = 0; k < 2; k++) {                       /* the 4 axes: each box's two */
            double ax = k ? -s[i]->uz : s[i]->ux, az = k ? s[i]->ux : s[i]->uz;
            double ca = a->cx * ax + a->cz * az, cb = b->cx * ax + b->cz * az;
            double ra = a->hx * fabs(a->ux * ax + a->uz * az) + a->hz * fabs(-a->uz * ax + a->ux * az);
            double rb = b->hx * fabs(b->ux * ax + b->uz * az) + b->hz * fabs(-b->uz * ax + b->ux * az);
            if (fabs(ca - cb) > ra + rb) return 0;
        }
    return 1;
}
static int shape_overlap(const wshapew *a, const wshapew *b) {
    if (a->y1 < b->y0 || b->y1 < a->y0) return 0;
    if (a->kind && b->kind) return hypot(a->cx - b->cx, a->cz - b->cz) <= a->hx + b->hx;
    if (a->kind) return box_circle(b, a->cx, a->cz, a->hx);
    if (b->kind) return box_circle(a, b->cx, b->cz, b->hx);
    return box_box(a, b);
}
static double shapes_radius(const wshapew *s, int n, double cx, double cz) {
    double r = 0;
    int i;
    for (i = 0; i < n; i++) {
        double d = hypot(s[i].cx - cx, s[i].cz - cz) + hypot(s[i].hx, s[i].hz);
        if (d > r) r = d;
    }
    return r;
}

/* ---- the rules for a move ---- */
static int slot_related(int a, int b) {
    return ((wlive[a].flags & WF_CHILD) && wlive[a].parent == b) || ((wlive[b].flags & WF_CHILD) && wlive[b].parent == a);
}

/* may slot s stand at (x, z Q8) with base h8, yaw, coming from (ox, oz)? */
static int move_ok(int s, i64 x, i64 z, i64 h8, int yaw, i64 ox, i64 oz) {
    const wsprite *w = &wlive[s];
    const wpreset *p = &wpre[w->preset & 15];
    wshapew me[8], them[8];
    int n = shapes_at(s, x, z, yaw, h8, me), i, j, k;
    double px[40], pz[40];
    int np = 0;
    /* the points the terrain rules look at: the centre, a box's corners (turned with
     * it), a cylinder's four extreme points along the world's axes (so turning a
     * round walker never matters) */
    px[np] = x / 256.0; pz[np] = z / 256.0; np++;
    for (i = 0; i < n; i++)
        for (k = 0; k < 4; k++) {
            if (me[i].kind) {
                px[np] = me[i].cx + (k == 0 ? me[i].hx : k == 1 ? -me[i].hx : 0);
                pz[np] = me[i].cz + (k == 2 ? me[i].hx : k == 3 ? -me[i].hx : 0);
            } else {
                double sx = (k & 1) ? 1 : -1, sz = (k & 2) ? 1 : -1;
                px[np] = me[i].cx + sx * me[i].hx * me[i].ux - sz * me[i].hz * me[i].uz;
                pz[np] = me[i].cz + sx * me[i].hx * me[i].uz + sz * me[i].hz * me[i].ux;
            }
            np++;
        }
    if (p->mode == WM_WALK) {
        for (i = 0; i < np; i++) {
            int cx = (int)floor(px[i]), cz = (int)floor(pz[i]);
            if (!(pflag[PIDX(cx, cz)] & PF_WALK) && opt_worldbreak != 1) return 0;
        }
        if (ground8(x, z) - ground8(ox, oz) > (i64)p->clear * 256 && opt_worldbreak != 1) return 0;   /* the step-up */
    } else if (p->mode == WM_FLY) {
        for (i = 0; i < np; i++) {
            int cx = (int)floor(px[i]), cz = (int)floor(pz[i]), b = pblock[PIDX(cx, cz)];
            if (opt_worldbreak == 2) continue;
            if (b == 255 || h8 < (i64)(b + p->clear) * 256) return 0;
        }
    }
    for (j = 0; j < 64; j++) {                           /* the solid shapes */
        int m;
        if (j == s || !(wlive[j].flags & WF_SOLID) || slot_related(s, j)) continue;
        m = shapes_at(j, wp[j].x, wp[j].z, wp[j].yaw, wp[j].h8, them);
        for (i = 0; i < n; i++)
            for (k = 0; k < m; k++) if (shape_overlap(&me[i], &them[k])) return 0;
    }
    return 1;
}

/* ---- the core's TV frame ---- */
static void w_step(void) {
    int s, i, j;
    pose_all();
    for (s = 0; s < 64; s++) {
        wsprite *w = &wlive[s];
        const wpreset *p = &wpre[w->preset & 15];
        int vyaw = w->vyaw, vx = w->vx, vz = w->vz, vy = w->vy, fwd = w->fwd, yaw;
        i64 dx, dz, nx, nz, h8, base_off;
        wres[s].status = 0;
        if (!(w->flags & WF_MOVES) || (w->flags & WF_CHILD) || p->mode == WM_STATIC) continue;
        if ((w->flags & WF_PAD) && s == wreg.padslot) {  /* the pad, through the preset */
            int pad = wreg.pad, target, strafe, lat;
            i64 cy0, sy0;
            vyaw = (pad & PAD_LEFT ? -p->turn : 0) + (pad & PAD_RIGHT ? p->turn : 0);
            target = (pad & PAD_Y) ? p->top : (pad & PAD_X) ? -p->top / 2 : 0;
            if (pad & PAD_B) target = target * p->boost / 16;
            if (fwd < target) fwd = fwd + p->accel > target ? target : fwd + p->accel;
            else if (fwd > target) fwd = fwd - p->accel < target ? target : fwd - p->accel;
            w->fwd = (int16_t)fwd;
            strafe = (pad & PAD_R ? 1 : 0) - (pad & PAD_L ? 1 : 0);
            lat = p->top / 2;
            yaw = (w->yaw + vyaw) & 1023;
            cy0 = SIN[(yaw + 256) & 1023]; sy0 = SIN[yaw & 1023];
            vx += (int)((strafe * lat * -sy0) >> 14);       /* right: (-sin, -cos) */
            vz += (int)((strafe * lat * -cy0) >> 14);
            if (p->mode == WM_FLY) vy = ((pad & PAD_UP ? 1 : 0) - (pad & PAD_DOWN ? 1 : 0)) * p->climb * 16;
        }
        if (vyaw) {                                      /* turning swings the corners: the same rules, or no turn */
            int ny = (w->yaw + vyaw) & 1023;
            if (move_ok(s, w->x, w->z, wp[s].h8, ny, w->x, w->z)) w->yaw = (uint16_t)ny;
            else wres[s].status |= WR_BUMPED;
        }
        yaw = w->yaw;
        dx = vx + ((fwd * (i64)SIN[(yaw + 256) & 1023]) >> 14);
        dz = vz - ((fwd * (i64)SIN[yaw & 1023]) >> 14);
        base_off = (w->flags & WF_SITS) ? w->y : 0;
        /* height first (a flyer climbs or sinks; never below its block height) */
        h8 = wp[s].h8;
        if (p->mode == WM_FLY && vy) {
            i64 ny = h8 + vy;
            if (move_ok(s, w->x, w->z, ny, yaw, w->x, w->z)) { w->y = (int32_t)(w->y + vy); h8 = ny; }
            else if (vy > 0) { w->y = (int32_t)(w->y + vy); h8 = ny; }   /* climbing out is always allowed */
            else wres[s].status |= WR_BUMPED;
        }
        if (dx || dz) {
            int moved = 0;
            i64 tx[3] = { w->x + dx, w->x + dx, w->x }, tz[3] = { w->z + dz, w->z, w->z + dz };
            for (i = 0; i < 3 && !moved; i++) {
                if (i && !(i == 1 ? dx : dz)) continue;
                nx = tx[i]; nz = tz[i];
                if (move_ok(s, nx, nz, (w->flags & WF_SITS) ? ground8(nx, nz) + base_off : h8, yaw, w->x, w->z)) {
                    w->x = (int32_t)nx; w->z = (int32_t)nz; moved = 1;
                    if (i) wres[s].status |= WR_BUMPED;   /* slid */
                }
            }
            if (!moved) wres[s].status |= WR_BUMPED | WR_BLOCKED;
        }
        wp[s].ok = 0;                                    /* its pose again, for the slots after it */
        pose_one(s, 0);
    }
    pose_all();
    /* the results: ground, zone, on the ground, can land */
    for (s = 0; s < 64; s++) {
        const wsprite *w = &wlive[s];
        const wpreset *p = &wpre[w->preset & 15];
        int cx = (int)(wp[s].x >> 8), cz = (int)(wp[s].z >> 8), f = pflag[PIDX(cx, cz)], b = pblock[PIDX(cx, cz)];
        i64 g = ground8(wp[s].x, wp[s].z);
        wres[s].ground = (uint16_t)(g >> 8);
        wres[s].zone = (uint8_t)(f & 63);
        if ((w->flags & WF_SITS) || (p->mode == WM_FLY && b != 255 && wp[s].h8 <= (i64)(b + p->clear) * 256 + 256)) wres[s].status |= WR_ONGROUND;
        if ((f & PF_LAND) && (wres[s].status & WR_ONGROUND) && abs(w->fwd) <= p->top / 4) wres[s].status |= WR_CANLAND;
    }
    /* the contacts: bounding circles, then shape against shape */
    nwcontact = 0;
    for (i = 0; i < 64; i++)
        for (j = i + 1; j < 64; j++) {
            wshapew a[8], b2[8];
            int na, nb, x, y, hit = 0;
            const wsprite *A = &wlive[i], *B = &wlive[j];
            if (!(A->flags & WF_COLLIDES) || !(B->flags & WF_COLLIDES)) continue;
            if (!((A->mask >> (B->layer & 7)) & 1) && !((B->mask >> (A->layer & 7)) & 1)) continue;
            na = shapes_at(i, wp[i].x, wp[i].z, wp[i].yaw, wp[i].h8, a);
            nb = shapes_at(j, wp[j].x, wp[j].z, wp[j].yaw, wp[j].h8, b2);
            if (!na || !nb) continue;
            if (hypot((wp[i].x - wp[j].x) / 256.0, (wp[i].z - wp[j].z) / 256.0) >
                shapes_radius(a, na, wp[i].x / 256.0, wp[i].z / 256.0) + shapes_radius(b2, nb, wp[j].x / 256.0, wp[j].z / 256.0)) continue;
            for (x = 0; x < na && !hit; x++) for (y = 0; y < nb && !hit; y++) hit = shape_overlap(&a[x], &b2[y]);
            if (hit && nwcontact < 64) { wcontact[nwcontact][0] = (uint8_t)i; wcontact[nwcontact][1] = (uint8_t)j; nwcontact++; }
        }
}

/* ---- the snapshot: what the renderer draws ---- */
static void w_snapshot(camera *cam) {
    int s, i;
    pose_all();
    nmoam = 0;
    for (s = 0; s < 64; s++) {
        const wsprite *w = &wlive[s];
        msprite *m;
        if (!(w->flags & WF_SHOWN) || nmoam >= 64) continue;
        m = &moam[nmoam++];
        memset(m, 0, sizeof *m);
        m->mesh = w->mesh; m->flags = (uint8_t)(MS_SHOW | (w->flags & WF_SHADOW ? MS_SHADOW : 0));
        m->x = (int32_t)wp[s].x; m->z = (int32_t)wp[s].z; m->y = (int32_t)wp[s].h8;
        m->yaw = (uint16_t)wp[s].yaw; m->pitch = (uint16_t)wp[s].pitch; m->roll = (uint16_t)wp[s].roll; m->scale = w->scale;
    }
    nlsnap = 0;
    for (i = 0; i < 8; i++) {
        const wlight *L = &wlt[i];
        plight_t *P = &lsnap[nlsnap];
        if (!(L->flags & 1)) continue;
        if (L->parent < 64) {
            const wpose *q = &wp[L->parent];
            i64 cy = SIN[(q->yaw + 256) & 1023], sy = SIN[q->yaw & 1023];
            P->x = q->x + (((i64)L->x * cy + (i64)L->z * sy) >> 14);
            P->z = q->z + ((-(i64)L->x * sy + (i64)L->z * cy) >> 14);
            P->h8 = q->h8 + (i64)L->y * 16;
        } else { P->x = L->x; P->z = L->z; P->h8 = (i64)L->y * 16; }
        P->radius = L->radius; P->level = L->level; P->on = 1;
        nlsnap++;
    }
    w_fog_snapshot();
    if (wreg.cam_mode == 1) {                            /* follow: behind and above the sprite, along its heading */
        const wpose *q = &wp[wreg.follow & 63];
        i64 cy = SIN[(q->yaw + 256) & 1023], sy = SIN[q->yaw & 1023];
        cam->x = q->x - ((wreg.back * cy) >> 14);
        cam->z = q->z + ((wreg.back * sy) >> 14);
        cam->y = q->h8 * HS / 256 + wreg.up;
        cam->yaw = (q->yaw + 256 + wreg.yaw) & 1023;      /* the camera looks along the sprite's +x */
        cam->pitch = wreg.pitch & 1023;
    } else {
        cam->x = wreg.cx; cam->z = wreg.cz; cam->y = wreg.cy; cam->yaw = wreg.yaw & 1023; cam->pitch = wreg.pitch & 1023;
    }
}

/* the cut pass (the tool's job, done here): a line through the highest
 * peak, low at both ends (40 cells out), with high ground 10 cells to
 * each side; the first heading that has all that */
static void w_choose_pass(void) {
    int px = 0, pz = 0, top = -1, x, z, a;
    nwpass = 0;
    for (z = 0; z < GN; z++) for (x = 0; x < GN; x++) if (CELL(hgt, x, z) > top) { top = CELL(hgt, x, z); px = x; pz = z; }
    for (a = 0; a < 360; a += 5) {
        double c = cos(a * M_PI / 180), sn = sin(a * M_PI / 180);
        double L = 40 + (a % 3) * 10;                    /* 40, 50 or 60 cells out each way */
        double x0 = px - L * c, z0 = pz - L * sn, x1 = px + L * c, z1 = pz + L * sn;
        int side, k, highs = 0, low = 1, u, v;
        for (v = -6; v <= 6; v++)                        /* both ends on low ground, 6 cells round */
            for (u = -6; u <= 6; u++)
                if (CELL(hgt, (int)x0 + u, (int)z0 + v) >= 170 || CELL(hgt, (int)x1 + u, (int)z1 + v) >= 170) low = 0;
        if (!low) continue;
        for (side = -1; side <= 1; side += 2) {
            int high = 0;
            for (k = 0; k <= (int)(2 * L); k++) if (CELL(hgt, (int)(x0 + c * k - sn * 10 * side), (int)(z0 + sn * k + c * 10 * side)) >= 185) high = 1;
            highs += high;
        }
        if (highs < 2) continue;
        wpass[0] = (corridor){ x0, z0, x1, z1, 3.0 };
        nwpass = 1;
        return;
    }
}

/* ---- the presets, shapes and lights the demo and the checks use ---- */
static void w_reset(void) {
    memset(wlive, 0, sizeof wlive); memset(wpre, 0, sizeof wpre); memset(wsh, 0, sizeof wsh);
    memset(wlt, 0, sizeof wlt); memset(wres, 0, sizeof wres); memset(&wreg, 0, sizeof wreg);
    memset(wfz, 0, sizeof wfz);
    nwcontact = 0;
    /* shapes, 1/16 cells: 0 a walker (cylinder r 0.3, 1.4 high); 1 the airship's hull and
       2 its envelope (boxes); 3 a town's footprint (a box 4.6 x 4.6, 3 high) */
    wsh[0] = (wshape){ 1, 5, 5, 0, 22, 0, 0 };
    wsh[1] = (wshape){ 0, 26, 10, 0, 10, 0, 0 };
    wsh[2] = (wshape){ 0, 45, 16, 21, 43, 0, 0 };
    wsh[3] = (wshape){ 0, 37, 37, 0, 52, 0, 0 };
    /* presets: 0 a walker, 1 the airship, 2 a town (static), 3 a free mover */
    wpre[0] = (wpreset){ WM_WALK, 20, 4, 6, 0, 6, 0, 1, 16 };
    wpre[1] = (wpreset){ WM_FLY, 64, 2, 4, 6, 20, 1, 2, 32 };
    wpre[2] = (wpreset){ WM_STATIC, 0, 0, 0, 0, 0, 3, 1, 16 };
    wpre[3] = (wpreset){ WM_FREE, 64, 8, 8, 8, 0, 0, 1, 16 };
}

/* ---- the checks ---- */
static uint32_t wrs = 99;
static int wrand(int n) { wrs = wrs * 1103515245u + 12345u; return (int)((wrs >> 8) % (uint32_t)n); }

/* is (x, z) inside a shape, by the definition (an independent test for the narrow phase) */
/* the reference, from the definition alone: a sprite (centre, yaw) and its one shape's sizes,
 * grown by m cells (shrunk if m < 0); not the engine's turned shapes */
static int in_shape_ref(int s, double x, double z, double m) {
    const wshape *h = &wsh[wpre[wlive[s].preset & 15].shape0 & 63];
    double k = wlive[s].scale / 16.0, hx = h->hx / 16.0 * k, hz = (h->kind ? h->hx : h->hz) / 16.0 * k;
    double dx = x - wlive[s].x / 256.0, dz = z - wlive[s].z / 256.0, a = (wlive[s].yaw & 1023) * 2 * M_PI / 1024;
    double c = cos(a), sn = sin(a), lx = dx * c - dz * sn, lz = dx * sn + dz * c;   /* local +x is (cos, -sin) in the world */
    if (h->kind) return dx * dx + dz * dz <= (hx + m) * (hx + m);
    return fabs(lx) <= hx + m && fabs(lz) <= hz + m;
}

static int world_test(void) {
    int fails = 0, s, t, i;
    long walk_stuck = 0, walk_steps = 0, walk_bumps = 0, walk_bad = 0, fly_steps = 0, fly_bumps = 0, fly_bad = 0, solid_bad = 0;
    long cont_pairs = 0, cont_agree = 0, cont_hits = 0, cont_edge = 0;
    w_choose_pass();
    pass_build();
    {
        int nw = 0, nl = 0, nwall = 0;
        for (i = 0; i < 128 * 128; i++) { nw += (pflag[i] & PF_WALK) != 0; nl += (pflag[i] & PF_LAND) != 0; nwall += pblock[i] == 255; }
        printf("pass map: %.0f%% walkable, %.0f%% landing, %.0f%% wall", 100.0 * nw / 16384, 100.0 * nl / 16384, 100.0 * nwall / 16384);
        if (nwpass) printf("; a cut pass from (%.0f, %.0f) to (%.0f, %.0f)\n", wpass[0].x0, wpass[0].z0, wpass[0].x1, wpass[0].z1);
        else printf("; no cut pass found on this terrain\n");
    }
    if (!nwpass) { printf("FAIL the pass: none to test\n"); fails++; }

    /* the layout: every field to its offset and back */
    {
        wsprite a, b;
        uint8_t raw[32];
        a = (wsprite){ -123456, 654321, -4242, 1000, 515, 7, 17, 2, 0xA5, 3, 9, -300, 301, -302, 303, -5, 6, 0x81, 0x7E };
        ws_pack(&a, raw); ws_unpack(raw, &b);
#define SAME(f) (a.f == b.f)
        if (!(SAME(x) && SAME(z) && SAME(y) && SAME(yaw) && SAME(pitch) && SAME(roll) && SAME(scale) && SAME(mesh) && SAME(flags)
              && SAME(preset) && SAME(parent) && SAME(vx) && SAME(vz) && SAME(vy) && SAME(fwd) && SAME(vyaw) && SAME(layer) && SAME(mask) && SAME(spare))
            || raw[17] != 0xA5 || raw[18] != 3 || raw[28] != 0xFB || get24(raw + 3) != 654321) {
#undef SAME
            printf("FAIL layout: a sprite doesn't survive its 32 bytes\n"); fails++;
        } else printf("layout: a sprite's 32 bytes round trip, fields at the spec's offsets\n");
    }

    /* walkers: 40 of them wander for 3,000 frames; none may ever stand where WALK is clear */
    w_reset();
    for (s = 0; s < 40; s++) {
        int x, z, tries = 0;
        do { x = wrand(256); z = wrand(256); tries++; } while (!(pflag[PIDX(x, z)] & PF_WALK) && tries < 10000);
        wlive[s] = (wsprite){ x * 256 + 128, z * 256 + 128, 0, (uint16_t)wrand(1024), 0, 0, 16, 1, WF_MOVES | WF_SITS, 0, 0,
                              0, 0, 0, 20, 0, 0, 0, 0 };
        if (!move_ok(s, wlive[s].x, wlive[s].z, ground8(wlive[s].x, wlive[s].z), wlive[s].yaw, wlive[s].x, wlive[s].z)) wlive[s].flags = 0;
    }
    for (t = 0; t < 3000; t++) {
        for (s = 0; s < 40; s++) {
            wlive[s].vyaw = (int8_t)(wrand(13) - 6);
            if (wres[s].status & WR_BLOCKED) wlive[s].yaw = (uint16_t)((wlive[s].yaw + 300 + wrand(424)) & 1023);   /* the game turns it round */
        }
        w_step();
        for (s = 0; s < 40; s++) {
            int k, np;
            wshapew me[8];
            if (!(wlive[s].flags & WF_MOVES)) continue;
            walk_steps++;
            walk_bumps += (wres[s].status & WR_BUMPED) != 0; walk_stuck += (wres[s].status & WR_BLOCKED) != 0;
            np = shapes_at(s, wp[s].x, wp[s].z, wp[s].yaw, wp[s].h8, me);
            (void)np;
            for (k = 0; k < 5; k++) {                    /* its centre and its rim, each in a WALK cell */
                double ax = wp[s].x / 256.0 + me[0].hx * (k == 1 ? 1 : k == 2 ? -1 : 0), az = wp[s].z / 256.0 + me[0].hx * (k == 3 ? 1 : k == 4 ? -1 : 0);
                if (!(pflag[PIDX((int)floor(ax), (int)floor(az))] & PF_WALK)) { walk_bad++; break; }
            }
        }
    }
    printf("walkers: %ld steps, %ld bumped (slid along a wall or the water, or turned at one), %ld of them stuck, %ld on ground they may not walk\n", walk_steps, walk_bumps, walk_stuck, walk_bad);
    if (getenv("WDEBUG")) {   /* how big is each walker's walkable patch (flood fill of WALK blocks), and how far did it go */
        static int comp[128 * 128], stack[128 * 128];
        int nc = 0, q;
        memset(comp, 0, sizeof comp);
        for (q = 0; q < 128 * 128; q++)
            if ((pflag[q] & PF_WALK) && !comp[q]) {
                int sp = 0;
                nc++; comp[q] = nc; stack[sp++] = q;
                while (sp) {
                    int c = stack[--sp], cx = c % 128, cz = c / 128, d;
                    for (d = 0; d < 4; d++) {
                        int nx2 = (cx + (d == 0) - (d == 1)) & 127, nz2 = (cz + (d == 2) - (d == 3)) & 127, nq = nz2 * 128 + nx2;
                        if ((pflag[nq] & PF_WALK) && !comp[nq]) { comp[nq] = nc; stack[sp++] = nq; }
                    }
                }
            }
        for (s = 0; s < 40; s++) {
            int c = comp[PIDX((int)(wlive[s].x >> 8), (int)(wlive[s].z >> 8))], size = 0;
            for (q = 0; q < 128 * 128; q++) size += comp[q] == c;
            if (s < 12) printf("  walker %d: patch of %d blocks, now at (%.1f, %.1f), stuck %d\n", s, size, wlive[s].x / 256.0, wlive[s].z / 256.0,
                               (wres[s].status & WR_BLOCKED) != 0);
        }
    }
    if (walk_bad || walk_bumps < 100) { printf("FAIL walkers\n"); fails++; }

    /* flyers: 24 at random heights fly straight and climb or sink at random; none may ever be
       below a cell's block height plus its clearance, or in a wall */
    w_reset();
    for (s = 0; s < 24; s++) {
        int x, z, b;
        do { x = wrand(256); z = wrand(256); b = pblock[PIDX(x, z)]; } while (b == 255);
        wlive[s] = (wsprite){ x * 256 + 128, z * 256 + 128, (b + 20 + wrand(60)) * 256, (uint16_t)wrand(1024), 0, 0, 16, 2, WF_MOVES, 1, 0,
                              0, 0, 0, 64, 0, 0, 0, 0 };
        if (!move_ok(s, wlive[s].x, wlive[s].z, wlive[s].y, wlive[s].yaw, wlive[s].x, wlive[s].z)) wlive[s].flags = 0;
    }
    for (t = 0; t < 3000; t++) {
        for (s = 0; s < 24; s++) { wlive[s].vyaw = (int8_t)(wrand(9) - 4); if (!wrand(60)) wlive[s].vy = (int16_t)((wrand(3) - 1) * 96); }
        w_step();
        for (s = 0; s < 24; s++) {
            wshapew me[8];
            int n, k, q;
            if (!(wlive[s].flags & WF_MOVES)) continue;
            fly_steps++;
            fly_bumps += (wres[s].status & WR_BUMPED) != 0;
            n = shapes_at(s, wp[s].x, wp[s].z, wp[s].yaw, wp[s].h8, me);
            for (k = 0; k < n; k++)
                for (q = 0; q < 5; q++) {                /* each box's centre and corners */
                    double sx = q == 4 ? 0 : (q & 1) ? 1 : -1, sz = q == 4 ? 0 : (q & 2) ? 1 : -1;
                    double px = me[k].cx + sx * me[k].hx * me[k].ux - sz * me[k].hz * me[k].uz;
                    double pz = me[k].cz + sx * me[k].hx * me[k].uz + sz * me[k].hz * me[k].ux;
                    int b = pblock[PIDX((int)floor(px), (int)floor(pz))];
                    if (b == 255 || wp[s].h8 < (i64)(b + 20) * 256) {
                        if (!fly_bad && getenv("WDEBUG"))
                            printf("  flyer %d step %d at (%.2f, %.2f) h %lld, point (%.2f, %.2f) block %d; move_ok here %d; status %d\n", s, t,
                                   wp[s].x / 256.0, wp[s].z / 256.0, (long long)(wp[s].h8 >> 8), px, pz, b,
                                   move_ok(s, wp[s].x, wp[s].z, wp[s].h8, wp[s].yaw, wp[s].x, wp[s].z), wres[s].status);
                        fly_bad++; q = 5; k = n;
                    }
                }
        }
    }
    printf("flyers: %ld steps, %ld bumped a wall or the ground and slid, %ld below a block height or in a wall\n", fly_steps, fly_bumps, fly_bad);
    if (fly_bad || fly_bumps < 100) { printf("FAIL flyers\n"); fails++; }

    /* the pass: an airship flown along a cut pass at a height between its floor and the
       wall gets through; flown the same way 10 cells to the side, it is stopped */
    if (nwpass) {
        const corridor *c = &wpass[0];
        int lane, through[2] = { 0, 0 };
        double ang = atan2(-(c->z1 - c->z0), c->x1 - c->x0);   /* heading: forward is (cos, -sin) */
        for (lane = 0; lane < 2; lane++) {
            double off = lane ? 10 : 0, nxn = -(c->z1 - c->z0), nzn = c->x1 - c->x0, nl = hypot(nxn, nzn);
            double x0 = c->x0 + nxn / nl * off, z0 = c->z0 + nzn / nl * off;
            int top = 0, k;
            w_reset();
            for (k = 0; k <= 100; k++) {                 /* the highest block within 4 cells of the lane (the ship's width) */
                int u, v2;
                for (v2 = -4; v2 <= 4; v2++)
                    for (u = -4; u <= 4; u++) {
                        int b = pblock[PIDX((int)(x0 + (c->x1 - c->x0) * k / 100) + u, (int)(z0 + (c->z1 - c->z0) * k / 100) + v2)];
                        if (b != 255 && b > top) top = b;
                    }
            }
            wlive[0] = (wsprite){ (int32_t)(x0 * 256), (int32_t)(z0 * 256), (top + 24) * 256, (uint16_t)(lrint(ang * 512 / M_PI) & 1023), 0, 0,
                                  16, 2, WF_MOVES, 1, 0, 0, 0, 0, 64, 0, 0, 0, 0 };
            pose_all();
            if (!move_ok(0, wlive[0].x, wlive[0].z, wlive[0].y, wlive[0].yaw, wlive[0].x, wlive[0].z)) {
                if (getenv("WDEBUG")) {
                    int u, v2;
                    printf("  lane %d: start (%.1f, %.1f) at height %d (top block %d) yaw %d refused; blocks round it:\n", lane, x0, z0, top + 24, top, wlive[0].yaw);
                    for (v2 = -4; v2 <= 4; v2 += 2) {
                        printf("   ");
                        for (u = -6; u <= 6; u += 2) printf(" %3d", pblock[PIDX((int)x0 + u, (int)z0 + v2)]);
                        printf("\n");
                    }
                }
                through[lane] = -1; continue;
            }
            for (t = 0; t < 4000; t++) {
                w_step();
                if (hypot(wp[0].x / 256.0 - (c->x1 + nxn / nl * off), wp[0].z / 256.0 - (c->z1 + nzn / nl * off)) < 3) { through[lane] = 1; break; }
                if (wres[0].status & WR_BLOCKED) break;
            }
        }
        printf("the pass: along it %s; 10 cells to the side %s\n", through[0] == 1 ? "through" : through[0] < 0 ? "couldn't start" : "stopped",
               through[1] == 1 ? "through" : through[1] < 0 ? "couldn't start (in a wall)" : "stopped");
        if (through[0] != 1 || through[1] == 1) { printf("FAIL the pass\n"); fails++; }
    }

    /* solids: walkers driven at a town's footprint never end up inside it */
    w_reset();
    {
        int x = 0, z = 0, ok = 0;
        for (i = 0; i < 20000 && !ok; i++) {
            x = wrand(256); z = wrand(256);
            ok = 1;
            for (t = -5; t <= 5 && ok; t++) for (s = -5; s <= 5; s++) if (!(pflag[PIDX(x + s, z + t)] & PF_WALK)) { ok = 0; break; }
        }
        wlive[63] = (wsprite){ x * 256, z * 256, 0, 100, 0, 0, 16, 0, WF_SITS | WF_SOLID | WF_COLLIDES, 2, 0, 0, 0, 0, 0, 0, 1, 0, 0 };
        for (s = 0; s < 16; s++) {
            double a = s * 2 * M_PI / 16;
            wlive[s] = (wsprite){ (int32_t)((x + 6 * cos(a)) * 256), (int32_t)((z + 6 * sin(a)) * 256), 0, (uint16_t)(lrint(-a * 512 / M_PI + 512) & 1023),
                                  0, 0, 16, 1, WF_MOVES | WF_SITS | WF_COLLIDES, 0, 0, 0, 0, 0, 20, 0, 0, 1, 0 };
        }
        for (t = 0; t < 600; t++) {
            wshapew town[8], me[8];
            int nt;
            w_step();
            nt = shapes_at(63, wp[63].x, wp[63].z, wp[63].yaw, wp[63].h8, town);
            for (s = 0; s < 16; s++) {
                int n = shapes_at(s, wp[s].x, wp[s].z, wp[s].yaw, wp[s].h8, me), a2, b2;
                for (a2 = 0; a2 < n; a2++) for (b2 = 0; b2 < nt; b2++) if (shape_overlap(&me[a2], &town[b2])) solid_bad++;
            }
        }
        printf("solids: 16 walkers driven at a town for 600 frames, %ld frames inside it\n", solid_bad);
        if (solid_bad) { printf("FAIL solids\n"); fails++; }
    }

    /* contacts: random boxes and cylinders, the narrow test against sampling the shapes */
    w_reset();
    for (t = 0; t < 4000; t++) {
        wshapew a[8], b[8];
        int na, nb, x, y, hit = 0, ref = 0, gi, gj;
        for (s = 0; s < 2; s++) {
            wsh[10 + s] = (wshape){ (uint8_t)wrand(2), (uint8_t)(8 + wrand(40)), (uint8_t)(8 + wrand(40)), 0, 32, 0, 0 };
            wpre[5 + s] = (wpreset){ WM_FREE, 0, 0, 0, 0, 0, (uint8_t)(10 + s), 1, 16 };
            wlive[s] = (wsprite){ 128 * 256 + wrand(1536) - 768, 128 * 256 + wrand(1536) - 768, 0, (uint16_t)wrand(1024), 0, 0, 16, 0, WF_COLLIDES,
                                  (uint8_t)(5 + s), 0, 0, 0, 0, 0, 0, 0, 1, 0 };
        }
        pose_all();
        na = shapes_at(0, wp[0].x, wp[0].z, wp[0].yaw, wp[0].h8, a);
        nb = shapes_at(1, wp[1].x, wp[1].z, wp[1].yaw, wp[1].h8, b);
        for (x = 0; x < na; x++) for (y = 0; y < nb; y++) hit |= shape_overlap(&a[x], &b[y]);
        {   /* the reference, sampled 1/10 cell apart: a point in both shapes shrunk by 0.075 is a
               sure overlap; none in both grown by 0.075 (a disc that size always holds a sample)
               is a sure miss; anything between is too close to call */
            int sure_in = 0, maybe = 0;
            for (gi = -60; gi <= 60 && !sure_in; gi++)
                for (gj = -60; gj <= 60 && !sure_in; gj++) {
                    double px = 128 + gi / 10.0, pz = 128 + gj / 10.0;
                    if (in_shape_ref(0, px, pz, -0.075) && in_shape_ref(1, px, pz, -0.075)) sure_in = 1;
                    if (in_shape_ref(0, px, pz, 0.075) && in_shape_ref(1, px, pz, 0.075)) maybe = 1;
                }
            (void)ref; (void)na; (void)nb;
            if (!sure_in && maybe) { cont_edge++; continue; }
            cont_pairs++; cont_hits += sure_in;
            cont_agree += hit == sure_in;
        }
    }
    printf("contacts: %ld random pairs clear-cut (%ld too close to call), %ld overlapping, the narrow test agrees on %.2f%%\n",
           cont_pairs, cont_edge, cont_hits, 100.0 * cont_agree / cont_pairs);
    if (cont_agree * 1000 < cont_pairs * 998 || cont_hits < 200) { printf("FAIL contacts\n"); fails++; }

    if (fails) { printf("FAIL world: %d\n", fails); return 1; }
    printf("PASS world\n");
    return 0;
}

/* ---- the flight, as a game would run it ----
 * Towns (static, solid, a zone each, a lantern each), two walkers round
 * each (the core walks them: a speed and a turn), and the airship driven
 * by the pad (pressed by a little autopilot, as a player would steer:
 * town, the cut pass, the other town), the camera following it. The core
 * steps at 60 Hz; each rendered frame is one snapshot after three steps.
 * The afternoon turns to night over the flight; the lanterns light at
 * dusk. Prints what the game would read: the ship's zone and status. */

/* the demo's "player": pad presses toward a waypoint (x, z Q8; height x 256), as a
 * player would steer: turn toward it, climb or sink to its height, forward (boost
 * when far). Everything still goes through the pad register and the core's rules. */
static uint16_t pad_auto(int ship, const i64 *from, const i64 *wpt, int careful) {
    /* pure pursuit: aim at the point 8 cells ahead of the ship's nearest point on the leg */
    double ax = from[0] / 256.0, az = from[1] / 256.0, bx = wpt[0] / 256.0, bz = wpt[1] / 256.0;
    double lx = bx - ax, lz = bz - az, ll = hypot(lx, lz) + 1e-9, sx = wp[ship].x / 256.0, sz = wp[ship].z / 256.0;
    double tt = ((sx - ax) * lx + (sz - az) * lz) / ll + 8, cx = tt >= ll ? bx : ax + lx / ll * tt, cz = tt >= ll ? bz : az + lz / ll * tt;
    double dx = cx - sx, dz = cz - sz, dist = hypot(bx - sx, bz - sz);
    int want = (int)lrint(atan2(-dz, dx) * 512 / M_PI) & 1023, diff = ((want - wp[ship].yaw + 512) & 1023) - 512;
    uint16_t pad = dist < 18 && abs(diff) > 40 ? 0 : PAD_Y;   /* close and off to the side: ease off, turn tighter */
    if (diff > 6) pad |= PAD_RIGHT;
    else if (diff < -6) pad |= PAD_LEFT;
    if (wp[ship].h8 < wpt[2] - 512) pad |= PAD_UP;
    else if (wp[ship].h8 > wpt[2] + 512) pad |= PAD_DOWN;
    if (!careful && dist > 40 && abs(diff) < 40) pad |= PAD_B;   /* no boost in the pass: its turning circle is wider than the pass */
    return pad;
}

static i64 wpts[8][3];
static int nwpt;
/* the flight's clock, in 1/65536 of a day from 100/1024 (WFCOARSE: whole 1024ths, the old register) */
static void wf_time(int f, int n, int span) {
    i64 t = (getenv("WFSTART") ? atoi(getenv("WFSTART")) : 100) * 64 + (i64)f * span * 64 / (n > 1 ? n : 1);   /* WFSTART: the start, 1024ths */
    if (getenv("WFCOARSE") && *getenv("WFCOARSE")) t &= ~(i64)63;
    sun_tod = (int)((t >> 6) & 1023); sun_frac = (int)(t & 63);
}
static int world_fly(const char *dir, int n) {
    int wfspan = getenv("WFSPAN") ? atoi(getenv("WFSPAN")) : 330;   /* the flight's time, 1024ths of a day from 100 (330: afternoon to night) */
    char cgp[512];
    int f, k, i, slot = 0, ship, ntown = 0, bumps = 0, lights_on = 0, cur = 0, pass_leg = -9;
    long csum = 0, cmax = 0;
    int zone_seen[64] = { 0 };
    opt_sprites = 1;
    w_reset();
    w_choose_pass();
    pass_build();
    fly_sprites_init();                                  /* (only for where it found flat land for towns) */
    for (i = 0; i < nmoam && slot < 40; i++) {
        int32_t x = moam[i].x, z = moam[i].z, g;
        if (moam[i].mesh != 0) continue;
        g = (int32_t)(ground8(x, z) >> 8);
        wlive[slot] = (wsprite){ x, z, 0, moam[i].yaw, 0, 0, 16, 0, WF_SHOWN | WF_SHADOW | WF_SITS | WF_SOLID | WF_COLLIDES, 2, 0,
                                 0, 0, 0, 0, 0, 1, 0, 0 };
        pass_zone(x, z, 5, ntown + 1);
        if (ntown < 7) wlt[ntown] = (wlight){ x, z, (int16_t)((g + 40) * 16), 12, 26, 0xFF, 0 };   /* a lantern 40 units up */
        slot++;
        for (k = 0; k < 2; k++) {
            double a = k * M_PI + ntown;
            wlive[slot] = (wsprite){ (int32_t)(x + 4.5 * cos(a) * 256), (int32_t)(z + 4.5 * sin(a) * 256), 0, (uint16_t)(lrint(-a * 512 / M_PI + 256) & 1023),
                                     0, 0, 12, 1, WF_SHOWN | WF_SHADOW | WF_SITS | WF_MOVES | WF_COLLIDES, 0, 0, 0, 0, 0, 12, (int8_t)(k ? 4 : -4), 0, 1, 0 };
            slot++;
        }
        ntown++;
    }
    ship = slot++;
    {   /* the airship: near the first town, high enough over everything round it */
        int32_t x = wlive[0].x + 12 * 256, z = wlive[0].z;
        int top = 0, a, b2;
        for (b2 = -8; b2 <= 8; b2++) for (a = -8; a <= 8; a++) {
            int bb = pblock[PIDX((x >> 8) + a, (z >> 8) + b2)];
            if (bb != 255 && bb > top) top = bb;
        }
        wlive[ship] = (wsprite){ x, z, (top + 40) * 256, 768, 0, 0, 16, 2, WF_SHOWN | WF_SHADOW | WF_MOVES | WF_PAD | WF_COLLIDES, 1, 0,
                                 0, 0, 0, 0, 0, 0, 1, 0 };
        wlt[7] = (wlight){ 0, 0, -40, 9, 18, (uint8_t)ship, 0 };   /* the ship's own lamp, under the hull */
    }
    /* the route: over the first town, through the cut pass (nearest end first), over the
     * other town, and back; each leg's height clears the highest non-wall block near
     * its line by 30 units */
    {
        i64 pts[8][2];
        int np2 = 0, t2, k2;
        double d0, d1;
        const int32_t *last;
        pts[np2][0] = wlive[0].x; pts[np2][1] = wlive[0].z; np2++;
        if (ntown > 1) { pts[np2][0] = wlive[3].x; pts[np2][1] = wlive[3].z; np2++; }
        last = ntown > 1 ? &wlive[3].x : &wlive[0].x;    /* (x, then z: the struct's first two fields) */
        if (nwpass) {                                    /* the pass's nearer end, the far end, back */
            int near0;
            d0 = hypot(wpass[0].x0 - last[0] / 256.0, wpass[0].z0 - last[1] / 256.0);
            d1 = hypot(wpass[0].x1 - last[0] / 256.0, wpass[0].z1 - last[1] / 256.0);
            near0 = d0 < d1;
            pts[np2][0] = (i64)((near0 ? wpass[0].x0 : wpass[0].x1) * 256); pts[np2][1] = (i64)((near0 ? wpass[0].z0 : wpass[0].z1) * 256); np2++;
            pts[np2][0] = (i64)((near0 ? wpass[0].x1 : wpass[0].x0) * 256); pts[np2][1] = (i64)((near0 ? wpass[0].z1 : wpass[0].z0) * 256); np2++;
            pass_leg = np2 - 1;                          /* the legs ending here and at the next point are in the pass */
            /* (one way: past the far end the ship flies on straight; a turn there is wider than the clear ground) */
        }
        nwpt = 0;
        for (t2 = 0; t2 < np2; t2++) {
            const i64 *A = pts[(t2 + np2 - 1) % np2], *B = pts[t2];
            int top2 = 0;
            for (k2 = 0; k2 <= 64; k2++) {
                int u, v2;
                i64 x = A[0] + (B[0] - A[0]) * k2 / 64, z = A[1] + (B[1] - A[1]) * k2 / 64;
                for (v2 = -4; v2 <= 4; v2++)
                    for (u = -4; u <= 4; u++) {
                        int bb = pblock[PIDX((int)(x >> 8) + u, (int)(z >> 8) + v2)];
                        if (bb != 255 && bb > top2) top2 = bb;
                    }
            }
            wpts[nwpt][0] = B[0]; wpts[nwpt][1] = B[1]; wpts[nwpt][2] = (i64)(top2 + 30) * 256; nwpt++;
        }
    }
    wreg.padslot = (uint8_t)ship;
    wreg.cam_mode = 1; wreg.follow = (uint8_t)ship;
    wreg.back = 14 * 256; wreg.up = 5 * 256; wreg.pitch = 60;
    snprintf(cgp, sizeof cgp, "%s/cgram.bin", dir);
    write_cgram(cgp);
    for (f = 0; f < n; f++) {
        camera c;
        stats s;
        char pre[512], what[64], cgf[520];
        for (k = 0; k < 3; k++) {                        /* the game's 60 Hz: the pad in, the core steps */
            pose_all();
            if (cur < nwpt && hypot((wpts[cur][0] - wp[ship].x) / 256.0, (wpts[cur][1] - wp[ship].z) / 256.0) < 6) cur++;
            wreg.pad = cur >= nwpt ? PAD_Y : pad_auto(ship, wpts[(cur + nwpt - 1) % nwpt], wpts[cur], cur == pass_leg);   /* the pass: careful */
            if (getenv("WDEBUG") && !k && f % 40 == 0 && cur < nwpt)
                fprintf(stderr, "  f%03d ship (%.1f, %.1f) h %lld yaw %d fwd %d -> waypoint %d (%.1f, %.1f) h %lld; pad %04X\n", f, wp[ship].x / 256.0, wp[ship].z / 256.0,
                        (long long)(wp[ship].h8 >> 8), wp[ship].yaw, wlive[ship].fwd, cur, wpts[cur][0] / 256.0, wpts[cur][1] / 256.0, (long long)(wpts[cur][2] >> 8), wreg.pad);
            w_step();
            bumps += (wres[ship].status & WR_BUMPED) != 0;
            zone_seen[wres[ship].zone & 63] = 1;
        }
        wf_time(f, n, wfspan);                           /* afternoon to night (WFSPAN: how much of it) */
        if (!lights_on && f > n / 2) {                   /* the game lights the lanterns at dusk */
            for (i = 0; i < 8; i++) wlt[i].flags |= 1;
            lights_on = 1;
        }
        wind_x = (i64)f * opt_wind; wind_z = (i64)f * opt_wind / 2;
        {   /* the game's evening fog: in the second town's valley and in the pass, thickening from
               a third of the way through to half (the density byte, 0 to 12) */
            int dens = (int)((f - n * 0.15) / (n * 0.2) * 12);
            dens = dens < 0 ? 0 : dens > 12 ? 12 : dens;
            if (ntown > 1) {
                int32_t x = wlive[3].x, z = wlive[3].z;
                wfz[0] = (wfog){ x, z, 22, (uint8_t)dens, (int16_t)(((ground8(x, z) >> 8) + 30) * 16), 1 };
            }
            if (nwpass) {
                int32_t x = (int32_t)((wpass[0].x0 + wpass[0].x1) / 2 * 256), z = (int32_t)((wpass[0].z0 + wpass[0].z1) / 2 * 256);
                wfz[1] = (wfog){ x, z, 18, (uint8_t)(dens * 3 / 4), (int16_t)(((ground8(x, z) >> 8) + 20) * 16), 1 };
            }
        }
        w_snapshot(&c);                                  /* FRAME DONE, then the deadline */
        if (getenv("WJUMP") && f < atoi(getenv("WJUMP"))) {
            /* (diagnosis) this frame's camera and the same an eighth of a cell on: water areas whose
               light jumps a quarter level, counted, and pictured (cyan) where there are any */
            static uint8_t m0[SH][SW], l0[SH][SW], rgb[SW * SH * 3];
            int pass, x, y, jumps = 0, ljumps = 0, kk;
            camera c2 = c;
            for (pass = 0; pass < 2; pass++) {
                stats s2;
                if (pass && getenv("WJTIME")) wf_time(f + 1, n, wfspan);   /* the next frame's time, same camera */
                else if (pass) { c2.x += (192 * (i64)SIN[c2.yaw & 1023]) >> 14; c2.z += (192 * (i64)SIN[(c2.yaw + 256) & 1023]) >> 14; }   /* a frame's travel, 0.75 cells */
                memset(&s2, 0, sizeof s2);
                ntri = 0;
                for (i = 0; i < RTX * RTY; i++) nbin[i] = 0;
                gather(&c2, &s2);
                raster(&s2);
                sky_fill();
                if (!pass) { memcpy(m0, fb_m, sizeof m0); memcpy(l0, fb_l, sizeof l0); }
            }
            wf_time(f, n, wfspan);                       /* (back to this frame's) */
            for (y = 0; y < SH / 8; y++)
                for (x = 0; x < SW / 8; x++) {
                    int nw0 = 0, nw1 = 0, s0 = 0, s1 = 0, yy, xx;
                    for (yy = y * 8; yy < y * 8 + 8; yy++)
                        for (xx = x * 8; xx < x * 8 + 8; xx++) {
                            if (m0[yy][xx] == 1 || m0[yy][xx] == 2) { nw0++; s0 += l0[yy][xx]; }
                            if (fb_m[yy][xx] == 1 || fb_m[yy][xx] == 2) { nw1++; s1 += fb_l[yy][xx]; }
                        }
                    if (nw0 >= 48 && nw1 >= 48 && fabs((double)s0 / nw0 - (double)s1 / nw1) >= 0.25) jumps++;
                    {   /* and the land: areas of 48+ ground pixels both times whose mean light jumps a quarter level */
                        int ng0 = 0, ng1 = 0, g0 = 0, g1 = 0;
                        for (yy = y * 8; yy < y * 8 + 8; yy++)
                            for (xx = x * 8; xx < x * 8 + 8; xx++) {
                                int a0 = m0[yy][xx], a1 = fb_m[yy][xx];
                                if (a0 > 2 && a0 != 12 && a0 != 15) { ng0++; g0 += l0[yy][xx]; }
                                if (a1 > 2 && a1 != 12 && a1 != 15) { ng1++; g1 += fb_l[yy][xx]; }
                            }
                        if (ng0 >= 48 && ng1 >= 48 && fabs((double)g0 / ng0 - (double)g1 / ng1) >= 0.25) ljumps++;
                    }
                }
            if (ljumps) fprintf(stderr, "  f%03d: %d land areas jump\n", f, ljumps);
            if (jumps || (getenv("WJALL") && ljumps)) {
                char pth[512];
                for (y = 0; y < SH; y++)
                    for (x = 0; x < SW; x++)
                        for (kk = 0; kk < 3; kk++) {
                            int o = PAL1[m0[y][x]][kk] + ADD3[l0[y][x]][kk];
                            int ch = (getenv("WJALL") || m0[y][x] == 1 || m0[y][x] == 2) && m0[y][x] == fb_m[y][x] && l0[y][x] != fb_l[y][x];
                            rgb[(y * SW + x) * 3 + kk] = ch ? (kk == 0 ? 0 : 255) : (uint8_t)((o > 31 ? 31 : o) * 255 / 31);
                        }
                snprintf(pth, sizeof pth, "%s/wj%03d_%d.png", dir, f, jumps);
                write_png(pth, rgb, SW, SH, 2);
                fprintf(stderr, "  f%03d: %d water areas jump\n", f, jumps);
            }
        }
        snprintf(pre, sizeof pre, "%s/f%03d", dir, f);
        snprintf(what, sizeof what, "f%03d zone %d%s%s", f, wres[ship].zone, wres[ship].status & WR_BUMPED ? " BUMPED" : "",
                 wres[ship].status & WR_CANLAND ? " CAN LAND" : "");
        s = frame(&c, f & 1, f ? (f - 1) & 1 : -1, pre);
        snprintf(cgf, sizeof cgf, "%s.cg", pre);
        write_cgram(cgf);
        report(what, &s);
        csum += clocks(&s);
        if (clocks(&s) > cmax) cmax = clocks(&s);
    }
    printf("wfly: %d frames (%d core steps at 60 Hz), %d towns, %d sprites; the ship bumped on %d steps; zones seen:",
           n, n * 3, ntown, slot, bumps);
    for (i = 1; i < 64; i++) if (zone_seen[i]) printf(" %d", i);
    printf("; clocks avg %.2f ms, worst %.2f ms\n", csum / (double)(n ? n : 1) / 96000.0, cmax / 96000.0);
    return 0;
}

/* ---- the check: fog against where each pixel's ray crosses the fog's top ----
 * Each view is drawn without fog and with it. A pixel is fog where a fog
 * triangle won it. From the fogless depth, the ray to the ground (or 400
 * cells, the sky); where it crosses the fog's top before that (in the
 * world's curve, by bisection) the formula gives the opacity it should
 * have. Pixels binned by that: each bin's share of fog pixels must be its
 * mean opacity / 16 within 0.06, and where no crossing is in front, at most
 * 1% fog (the edges of the soft rim, interpolated across a quad). */
static int fog_test(void) {
    static uint8_t m0[SH][SW];
    static uint16_t z0[SH][SW];
    static const double edges[6] = { 0, 0.5, 4, 8, 12, 16.01 };
    long cnt[5] = { 0 }, fog[5] = { 0 }, none = 0, none_fog = 0, vc[6] = { 0 }, vf[6] = { 0 }, nsteep = 0, nclose = 0, nnear = 0;
    static double ea[SH][SW];
    static uint8_t fogm[SH][SW];
    double va[6] = { 0 };
    double asum[5] = { 0 };
    int view, zone, fails = 0, x, y, b;
    uint32_t rs2 = 31337;
    for (zone = 0; zone < 3; zone++) {
        int cx, cz, g, tries = 0;
        do {                                             /* a valley floor: land, lower than its surroundings */
            rs2 = rs2 * 1103515245u + 12345u; cx = (int)(rs2 >> 8) & 255;
            rs2 = rs2 * 1103515245u + 12345u; cz = (int)(rs2 >> 8) & 255;
            g = CELL(hgt, cx, cz); tries++;
        } while ((g < SEA + 6 || g > 150 || CELL(hgt, cx + 10, cz) < g + 15) && tries < 100000);
        nfsnap = 1;
        fsnap[0].x = cx * 256; fsnap[0].z = cz * 256; fsnap[0].top8 = (i64)(g + 40) * 256;
        fsnap[0].radius = 14 + zone * 6; fsnap[0].density = 10 + zone * 3; fsnap[0].on = 1;
        for (view = 0; view < 6; view++) {
            camera c;
            stats st;
            double sy, cy, sp, cp;
            int i, pass;
            c.yaw = (view * 171 + zone * 50) & 1023;
            c.pitch = view < 4 ? 90 + view * 20 : 30;
            c.x = (i64)cx * 256 - ((22 * 256 * (i64)SIN[c.yaw]) >> 14);
            c.z = (i64)cz * 256 - ((22 * 256 * (i64)SIN[(c.yaw + 256) & 1023]) >> 14);
            c.y = (view == 5 ? (fsnap[0].top8 - 20 * 256) : (fsnap[0].top8 + (8 + view * 6) * 256)) * HS / 256;   /* view 5: inside the fog */
            if (c.y < ground8(c.x, c.z) * HS / 256 + 256) c.y = ground8(c.x, c.z) * HS / 256 + 256;
            for (pass = 0; pass < 2; pass++) {
                int keep = nfsnap;
                if (!pass) nfsnap = 0;
                memset(&st, 0, sizeof st);
                ntri = 0;
                for (i = 0; i < RTX * RTY; i++) nbin[i] = 0;
                gather(&c, &st);
                raster(&st);
                nfsnap = keep;
                if (!pass) { memcpy(m0, fb_m, sizeof m0); memcpy(z0, fb_z, sizeof z0); }
            }
            sy = SIN[c.yaw & 1023] / 16384.0; cy = SIN[(c.yaw + 256) & 1023] / 16384.0;
            sp = SIN[c.pitch & 1023] / 16384.0; cp = SIN[(c.pitch + 256) & 1023] / 16384.0;
            for (y = 0; y < SH; y++)
                for (x = 0; x < SW; x++) {
                    /* the ray in the camera's (curved) frame, per 1 of depth: then into the world's axes */
                    double rx = ((x * 16 + 8) - CX16) / (opt_focal * 16.0), ry = (CY16 - (y * 16 + 8)) / (opt_focal * 16.0), rz = 1;
                    double dyy = ry * cp - rz * sp, z1 = ry * sp + rz * cp, dxx = rx * cy + z1 * sy, dzz = -rx * sy + z1 * cy;
                    double tP = z0[y][x] ? 16777216.0 / z0[y][x] / 256.0 : 400.0, lo = 0, hi, a, topc = fsnap[0].top8 * HS / 65536.0, cyc = c.y / 256.0;
                    int isfog = fb_m[y][x] && !fb_tw[y][x], k2, found = 0;
                    /* g(t): the ray's height over the (curved) fog top at depth t (cells) */
#define GT(t) ((t) * dyy - (topc - cyc - curve_drop((i64)(((t) * dxx * 256) * ((t) * dxx * 256) + ((t) * dzz * 256) * ((t) * dzz * 256))) / 256.0))
                    hi = tP;
                    if ((GT(0.0) > 0) != (GT(hi) > 0)) {
                        found = 1;
                        for (k2 = 0; k2 < 40; k2++) { double mid = (lo + hi) / 2; if ((GT(mid) > 0) == (GT(lo) > 0)) lo = mid; else hi = mid; }
                    }
#undef GT
                    if (getenv("FOGDIR") && view == 0) {   /* the picture: fog magenta; the formula's opacity in the other image */
                        static uint8_t rgb1[SW * SH * 3], rgb2[SW * SH * 3];
                        int kk;
                        double ea = 0;
                        if (found) { int fb = opt_fogbreak; opt_fogbreak = 0; ea = fog_alpha(&fsnap[0], &c, c.x / 256.0 + hi * dxx, c.z / 256.0 + hi * dzz); opt_fogbreak = fb; }
                        for (kk = 0; kk < 3; kk++) {
                            int o = PAL1[m0[y][x]][kk] + ADD3[fb_l[y][x]][kk];
                            rgb1[(y * SW + x) * 3 + kk] = isfog ? (kk == 1 ? 0 : 255) : (uint8_t)((o > 31 ? 31 : o) * 255 / 31);
                            rgb2[(y * SW + x) * 3 + kk] = (uint8_t)(ea * 15);
                        }
                        if (y == SH - 1 && x == SW - 1) {
                            char p[512];
                            snprintf(p, sizeof p, "%s/fog_drawn%d.png", getenv("FOGDIR"), zone); write_png(p, rgb1, SW, SH, 2);
                            snprintf(p, sizeof p, "%s/fog_formula%d.png", getenv("FOGDIR"), zone); write_png(p, rgb2, SW, SH, 2);
                        }
                    }
                    fogm[y][x] = (uint8_t)isfog;
                    ea[y][x] = -1;
                    if (!found) continue;
                    {
                        int fb = opt_fogbreak;
                        opt_fogbreak = 0;
                        a = fog_alpha(&fsnap[0], &c, c.x / 256.0 + hi * dxx, c.z / 256.0 + hi * dzz);
                        opt_fogbreak = fb;
                    }
                    ea[y][x] = a;
                    if (z0[y][x] && tP - hi < 0.6) ea[y][x] = -2;   /* the ground within 0.6 cells past the fog's top, along the ray: the depth test's rounding decides */
                    if (hi < ZNEAR / 256.0 + 0.05) ea[y][x] = -3;     /* nearer than the near plane: clipped, as everything is */
                }
            /* the tally, leaving out pixels where the expected opacity jumps more than 2/16 to a
               neighbour (the fog's top nearly edge-on: a pixel's offset is a big change there) */
            for (y = 1; y < SH - 1; y++)
                for (x = 1; x < SW - 1; x++) {
                    double a = ea[y][x];
                    int isfog = fogm[y][x], d2, steep = 0;
                    static const int nb[4][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } };
                    if (a == -2) { nclose++; continue; }
                    if (a == -3) { nnear++; continue; }
                    if (a < 0) { none++; none_fog += isfog; continue; }
                    for (d2 = 0; d2 < 4; d2++) {
                        double o = ea[y + nb[d2][1]][x + nb[d2][0]];
                        if (o == -2 || o == -3) continue;
                        if (o < 0 ? a > 2 : fabs(o - a) > 2) steep = 1;
                    }
                    if (steep) { nsteep++; continue; }
                    for (b = 0; b < 5; b++) if (a >= edges[b] && a < edges[b + 1]) break;
                    cnt[b]++; asum[b] += a; fog[b] += isfog;
                    if (b == 2) { vc[view]++; vf[view] += isfog; va[view] += a; }
                }
        }
    }
    nfsnap = 0;
    printf("fog: 3 zones x 6 views (above, a slant, inside); left out: %ld pixels with the ground within 0.6 cells past the fog's top, "
           "%ld where the opacity jumps, %ld nearer than the near plane\n", nclose, nsteep, nnear);
    if (getenv("WDEBUG"))
        for (b = 0; b < 6; b++)
            printf("  view %d, opacity 4-8: %ld pixels, fog %.1f%%, the formula %.1f%%\n", b, vc[b], vc[b] ? 100.0 * vf[b] / vc[b] : 0.0, vc[b] ? 100 * va[b] / vc[b] / 16 : 0.0);
    for (b = 0; b < 5; b++) {
        double want = cnt[b] ? asum[b] / cnt[b] / 16 : 0, got = cnt[b] ? (double)fog[b] / cnt[b] : 0;
        printf("  opacity %4.1f-%4.1f: %6ld pixels, fog on %5.1f%% (the formula %5.1f%%)\n", edges[b], edges[b + 1] > 16 ? 16 : edges[b + 1],
               cnt[b], 100 * got, 100 * want);
        if (cnt[b] >= 500 && fabs(got - want) > 0.06) fails++;
    }
    printf("  no crossing in front: %ld pixels, fog on %.2f%%\n", none, none ? 100.0 * none_fog / none : 0.0);
    if (none && none_fog * 100 > none) fails++;
    if (cnt[3] + cnt[4] < 500) { printf("  (too little thick fog seen)\n"); fails++; }
    if (fails) { printf("FAIL fog\n"); return 1; }
    printf("PASS fog\n");
    return 0;
}
