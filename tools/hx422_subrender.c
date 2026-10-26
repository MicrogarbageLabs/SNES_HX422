/* ============================================================
 *  hx422_subrender.c -- draw .srt subtitles with a bitmap font into the
 *  192hq subtitle band (docs/fmv-2layer.md), for hx422_fmv2l_encode.c.
 *
 *  libass's rendering was hard to read at 168x24 (scaled outline fonts at
 *  ~10 px). This draws a 12-dot bitmap font pixel for pixel instead, in
 *  three colours: the fill (white), a 1-pixel outline all round (black)
 *  and an emphasis fill (yellow) for text inside <i>, <b> or <font> tags.
 *
 *  The font: third_party/shinonome/shnm12u.bdf (Shinonome 12, public
 *  domain; tools/hx422_subfont.py), Latin and Japanese in one BDF indexed
 *  by Unicode. Latin is drawn proportionally: each glyph's blank columns
 *  are trimmed and one column put between letters. Kana and kanji keep the
 *  font's own (proportional) widths.
 *
 *  Layout: up to two lines of 12 px in the 24-row band (one line sits low,
 *  rows 11-22, leaving room for its outline), each centred. A cue's own line
 *  breaks are kept when every line fits; otherwise the text is wrapped again,
 *  at spaces for Latin and between any two characters for Japanese (not
 *  before closing punctuation or after opening). Text that won't fit two
 *  lines is cut, and counted.
 *
 *  Output: frames of 168x24 RGBA (alpha 255 = text), as encode-fmv2l.ps1
 *  made with libass, at 20 fps from --start seconds into the .srt's times.
 *
 *  Build: gcc -std=c11 -Wall -O2 tools/hx422_subrender.c -o build/hx422_subrender.exe
 *  Usage: hx422_subrender <subs.srt> <out.rgba> --frames N [--start S]
 *           [--font font.bdf] [--ppm N out.ppm]
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#define BW     168                       /* the band */
#define BH     24
#define FPS    20
#define LINEH  12                        /* line pitch: the font's cell */
#define ASC    10                        /* the font's ascent */
#define MAXCH  512                       /* characters in a cue */

static const uint8_t COL[3][3] = { { 255, 255, 255 }, { 0, 0, 0 }, { 255, 224, 64 } };   /* fill, outline, emphasis */

/* ---- the font ---- */
typedef struct { int w, h, xo, yo, dw, l, r; uint16_t row[16]; } Glyph;   /* row bits: bit 15 = left */
static Glyph *g_font[0x10000];

static void die(const char *m) { fprintf(stderr, "hx422_subrender: %s\n", m); exit(1); }

static void load_font(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) { perror(path); exit(1); }
    char line[256];
    Glyph g; int enc = -1, nrow = -1, n = 0;
    while (fgets(line, sizeof line, f)) {
        if (!strncmp(line, "ENCODING ", 9)) enc = atoi(line + 9);
        else if (!strncmp(line, "DWIDTH ", 7)) g.dw = atoi(line + 7);
        else if (!strncmp(line, "BBX ", 4)) sscanf(line + 4, "%d %d %d %d", &g.w, &g.h, &g.xo, &g.yo);
        else if (!strncmp(line, "BITMAP", 6)) { nrow = 0; memset(g.row, 0, sizeof g.row); }
        else if (!strncmp(line, "ENDCHAR", 7)) {
            if (enc >= 0 && enc < 0x10000 && g.h <= 16 && g.w <= 16) {
                /* ink columns, from the cell's left (for trimming Latin) */
                uint16_t any = 0;
                for (int i = 0; i < g.h; i++) any |= g.row[i];
                g.l = 16; g.r = -1;
                for (int x = 0; x < 16; x++) if (any & (0x8000u >> x)) { if (x < g.l) g.l = x; g.r = x; }
                g_font[enc] = malloc(sizeof g); *g_font[enc] = g; n++;
            }
            enc = -1; nrow = -1;
        } else if (nrow >= 0 && nrow < 16) {
            unsigned v = (unsigned)strtoul(line, NULL, 16);
            int digits = 0; for (char *p = line; *p && *p != '\n' && *p != '\r'; p++) digits++;
            g.row[nrow++] = (uint16_t)(v << (16 - digits * 4));
        }
    }
    fclose(f);
    if (!n) die("no glyphs in the font");
}

/* ---- text ---- */
typedef struct { uint32_t cp; int emph; } Ch;

static int is_latin(uint32_t c) { return c < 0x2000; }
static int no_start(uint32_t c) {                /* kinsoku: never at a line's start */
    static const uint32_t s[] = { 0x3001, 0x3002, 0xFF0C, 0xFF0E, 0x30FB, 0xFF1F, 0xFF01, 0x300D, 0x300F, 0xFF09,
        0x3011, 0x30FC, 0x2026, 0x3063, 0x30C3, 0x3083, 0x3085, 0x3087, 0x30E3, 0x30E5, 0x30E7, 0x3041, 0x3043,
        0x3045, 0x3047, 0x3049, 0x30A1, 0x30A3, 0x30A5, 0x30A7, 0x30A9, 0x301C, 0xFF5E, '.', ',', '!', '?', ')', ':', ';' };
    for (size_t i = 0; i < sizeof s / sizeof s[0]; i++) if (s[i] == c) return 1;
    return 0;
}
static int no_end(uint32_t c) {                  /* never at a line's end */
    return c == 0x300C || c == 0x300E || c == 0xFF08 || c == 0x3010 || c == '(';
}
/* curly quotes, dashes and the like: the Latin font has none, and the
 * JIS ones are full width */
static uint32_t latinize(uint32_t c) {
    switch (c) {
    case 0x2018: case 0x2019: return '\'';
    case 0x201C: case 0x201D: return '"';
    case 0x2013: case 0x2014: return '-';
    case 0x00A0: return ' ';
    }
    return c;
}

static const Glyph *glyph(uint32_t c) {
    const Glyph *g = c < 0x10000 ? g_font[c] : NULL;
    return g ? g : g_font['?'];
}
static int advance(uint32_t c) {                 /* Latin: ink + 1 column; space 4 */
    const Glyph *g = glyph(c);
    if (c == ' ') return 4;
    if (is_latin(c)) return g->r >= g->l ? g->r - g->l + 2 : 4;
    return g->dw;
}
static int width(const Ch *s, int n) {
    int w = 0;
    for (int i = 0; i < n; i++) w += advance(s[i].cp);
    while (n > 0 && s[n - 1].cp == ' ') w -= advance(' '), n--;
    if (n > 0 && is_latin(s[n - 1].cp)) w--;   /* no gap after the last letter */
    return w;
}

/* wrap s[0..n) into lines of at most maxw px; line k is [st[k], st[k] + len[k]).
 * Returns the line count (may be more than 2: the caller cuts). */
static int wrap(const Ch *s, int n, int maxw, int *st, int *len, int maxl) {
    int nl = 0, i = 0;
    while (i < n && nl < maxl) {
        while (i < n && s[i].cp == ' ') i++;     /* no leading spaces */
        if (i >= n) break;
        int best = -1, j = i, w = 0;
        for (; j < n; j++) {
            w += advance(s[j].cp);
            int wl = w - (is_latin(s[j].cp) ? 1 : 0);
            if (wl > maxw) break;
            /* may the line end after j? */
            int nx = j + 1;
            if (nx >= n) { best = n; break; }
            uint32_t a = s[j].cp, b = s[nx].cp;
            int ok = 0;
            if (b == ' ') ok = 1;
            else if (a == ' ') ok = 0;
            else if (!is_latin(a) || !is_latin(b)) ok = !no_start(b) && !no_end(a);
            if (ok) best = nx;
        }
        if (j >= n && best < 0) best = n;
        if (best <= i) best = j > i ? j : i + 1;     /* nowhere to break: cut the word */
        st[nl] = i; len[nl] = best - i; nl++;
        i = best;
    }
    if (i < n) { while (i < n && s[i].cp == ' ') i++; if (i < n) nl++; }   /* more text than lines */
    return nl;
}

/* ---- the .srt ---- */
typedef struct { double t0, t1; Ch *s; int n; int *brk; } Cue;   /* brk: the cue's own line breaks (index before which) */
static Cue *g_cue; static int g_ncue;

static int utf8(const unsigned char **p) {
    const unsigned char *s = *p; int c = *s++;
    if (c >= 0xF0) { c = ((c & 7) << 18) | ((s[0] & 63) << 12) | ((s[1] & 63) << 6) | (s[2] & 63); s += 3; }
    else if (c >= 0xE0) { c = ((c & 15) << 12) | ((s[0] & 63) << 6) | (s[1] & 63); s += 2; }
    else if (c >= 0xC0) { c = ((c & 31) << 6) | (s[0] & 63); s += 1; }
    *p = s; return c;
}
static int ptime(const char *s, double *t) {
    int h, m, sec, ms;
    if (sscanf(s, "%d:%d:%d%*[,.]%d", &h, &m, &sec, &ms) != 4) return 0;
    *t = h * 3600.0 + m * 60.0 + sec + ms / 1000.0; return 1;
}
static void load_srt(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); exit(1); }
    fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
    char *buf = malloc((size_t)sz + 2); if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) die("read failed");
    buf[sz] = 0; fclose(f);
    char *p = buf;
    if ((unsigned char)p[0] == 0xEF && (unsigned char)p[1] == 0xBB && (unsigned char)p[2] == 0xBF) p += 3;
    int cap = 64; g_cue = malloc(sizeof(Cue) * cap);
    while (*p) {
        char *nl = strchr(p, '\n'); char *arrow = strstr(p, "-->");
        if (!arrow) break;
        /* the time line: back up to its start */
        char *ls = arrow; while (ls > p && ls[-1] != '\n') ls--;
        double t0, t1;
        if (!ptime(ls, &t0) || !ptime(arrow + 3 + strspn(arrow + 3, " "), &t1)) { p = arrow + 3; continue; }
        p = strchr(arrow, '\n'); if (!p) break; p++;
        Cue c = { t0, t1, malloc(sizeof(Ch) * MAXCH), 0, calloc(MAXCH, sizeof(int)) };
        int emph = 0, nbrk = 0;
        for (;;) {                                        /* text lines to a blank line */
            nl = strchr(p, '\n');
            char *e = nl ? nl : p + strlen(p);
            char *e2 = e; while (e2 > p && (e2[-1] == '\r' || e2[-1] == ' ')) e2--;
            if (e2 == p) { p = nl ? nl + 1 : e; break; }
            if (c.n && c.n < MAXCH && nbrk < MAXCH) c.brk[nbrk++] = c.n;
            const unsigned char *q = (const unsigned char *)p;
            while (q < (const unsigned char *)e2 && c.n < MAXCH) {
                if (*q == '<') {                          /* <i> <b> <u> <font ...> and their ends */
                    const unsigned char *t = q + 1; int close = *t == '/';
                    if (close) t++;
                    if (*t == 'i' || *t == 'b' || !strncmp((const char *)t, "font", 4)) emph = !close;
                    while (q < (const unsigned char *)e2 && *q != '>') q++;
                    if (q < (const unsigned char *)e2) q++;
                    continue;
                }
                if (*q == '{') { while (q < (const unsigned char *)e2 && *q != '}') q++; if (q < (const unsigned char *)e2) q++; continue; }
                uint32_t cp = latinize((uint32_t)utf8(&q));
                if (cp == '\t') cp = ' ';
                c.s[c.n].cp = cp; c.s[c.n].emph = emph; c.n++;
            }
            if (!nl) { p = e; break; }
            p = nl + 1;
        }
        c.brk[nbrk] = -1;
        if (g_ncue == cap) g_cue = realloc(g_cue, sizeof(Cue) * (cap *= 2));
        g_cue[g_ncue++] = c;
    }
    free(buf);
}

/* ---- drawing ---- */
static uint8_t g_px[BH][BW];                     /* 0 none, 1 fill, 2 outline, 3 emphasis */

static void draw_line(const Ch *s, int n, int y0) {
    int w = width(s, n), x = (BW - w) / 2;
    uint8_t ink[BH][BW] = { { 0 } };
    for (int i = 0; i < n; i++) {
        const Glyph *g = glyph(s[i].cp);
        int x0 = is_latin(s[i].cp) ? x - g->l : x + g->xo;
        int top = y0 + ASC - (g->yo + g->h);
        for (int r = 0; r < g->h; r++)
            for (int c = 0; c < 16; c++)
                if (g->row[r] & (0x8000u >> c)) {
                    int px = x0 + c, py = top + r;
                    if (px >= 0 && px < BW && py >= 0 && py < BH) ink[py][px] = s[i].emph ? 3 : 1;
                }
        x += advance(s[i].cp);
    }
    for (int y = 0; y < BH; y++)                 /* the outline: the 8 neighbours of ink */
        for (int xx = 0; xx < BW; xx++) {
            if (!ink[y][xx]) continue;
            for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++) {
                int py = y + dy, px = xx + dx;
                if (py >= 0 && py < BH && px >= 0 && px < BW && !g_px[py][px]) g_px[py][px] = 2;
            }
        }
    for (int y = 0; y < BH; y++) for (int xx = 0; xx < BW; xx++) if (ink[y][xx]) g_px[y][xx] = ink[y][xx];
}

static int g_cut;                                /* cues that didn't fit two lines */
static void render(const Cue *c) {
    int st[8], len[8], nl = 0;
    /* the cue's own lines, if they all fit */
    int ok = 1, a = 0;
    for (int k = 0; ; k++) {
        int b = c->brk[k] >= 0 ? c->brk[k] : c->n;
        if (nl == 8) { ok = 0; break; }
        st[nl] = a; len[nl] = b - a; nl++;
        if (width(c->s + a, b - a) > BW - 2) ok = 0;
        if (c->brk[k] < 0) break;
        a = b;
    }
    if (!ok || nl > 2) {                         /* wrap again, the lines joined */
        Ch j[MAXCH]; int n = 0;
        for (int i = 0; i < c->n; i++) {
            int isbrk = 0;
            for (int k = 0; c->brk[k] >= 0; k++) if (c->brk[k] == i) isbrk = 1;
            if (isbrk && n && is_latin(j[n - 1].cp) && is_latin(c->s[i].cp) && j[n - 1].cp != ' ') j[n++] = (Ch){ ' ', 0 };
            j[n++] = c->s[i];
        }
        Cue t = *c; t.s = j; t.n = n;
        nl = wrap(t.s, t.n, BW - 2, st, len, 2);
        if (nl > 2) { g_cut++; nl = 2; }
        if (nl == 1) draw_line(j + st[0], len[0], BH - LINEH - 1);
        else { draw_line(j + st[0], len[0], 0); draw_line(j + st[1], len[1], LINEH); }
        return;
    }
    if (nl == 1) draw_line(c->s + st[0], len[0], BH - LINEH - 1);
    else { draw_line(c->s + st[0], len[0], 0); draw_line(c->s + st[1], len[1], LINEH); }
}

int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: hx422_subrender <subs.srt> <out.rgba> --frames N [--start S] [--font font.bdf] [--ppm N out.ppm]\n");
        return 2;
    }
    const char *font = "third_party/shinonome/shnm12u.bdf", *ppmp = NULL;
    long frames = -1, ppmn = -1; double start = 0;
    for (int i = 3; i < argc; i++) {
        if (!strcmp(argv[i], "--frames") && i + 1 < argc) frames = atol(argv[++i]);
        else if (!strcmp(argv[i], "--start") && i + 1 < argc) start = atof(argv[++i]);
        else if (!strcmp(argv[i], "--font") && i + 1 < argc) font = argv[++i];
        else if (!strcmp(argv[i], "--ppm") && i + 2 < argc) { ppmn = atol(argv[++i]); ppmp = argv[++i]; }
        else { fprintf(stderr, "unknown option %s\n", argv[i]); return 2; }
    }
    if (frames < 0) die("--frames is required");
    load_font(font);
    load_srt(argv[1]);
    FILE *o = fopen(argv[2], "wb");
    if (!o) { perror(argv[2]); return 1; }
    static uint8_t rgba[BH * BW * 4];
    long shown = 0; int last = -2, nmissing = 0;
    for (int i = 0; i < g_ncue; i++)
        for (int k = 0; k < g_cue[i].n; k++) { uint32_t cp = g_cue[i].s[k].cp; if (cp != ' ' && (cp >= 0x10000 || !g_font[cp])) nmissing++; }
    for (long f = 0; f < frames; f++) {
        double t = start + f / (double)FPS;
        int on = -1;                             /* the latest cue showing */
        for (int i = 0; i < g_ncue; i++) if (t >= g_cue[i].t0 && t < g_cue[i].t1) on = i;
        if (on != last) { memset(g_px, 0, sizeof g_px); if (on >= 0) render(&g_cue[on]); last = on; }
        memset(rgba, 0, sizeof rgba);
        for (int y = 0; y < BH; y++) for (int x = 0; x < BW; x++) {
            int v = g_px[y][x]; if (!v) continue;
            uint8_t *q = rgba + (y * BW + x) * 4; const uint8_t *c = COL[v == 1 ? 0 : v == 2 ? 1 : 2];
            q[0] = c[0]; q[1] = c[1]; q[2] = c[2]; q[3] = 255;
        }
        shown += on >= 0;
        fwrite(rgba, 1, sizeof rgba, o);
        if (f == ppmn) {
            FILE *pp = fopen(ppmp, "wb");
            if (pp) {
                fprintf(pp, "P6\n%d %d\n255\n", BW, BH);
                for (int i = 0; i < BW * BH; i++) { uint8_t px[3] = { 40, 70, 110 }; if (rgba[i*4 + 3]) memcpy(px, rgba + i*4, 3); fwrite(px, 1, 3, pp); }
                fclose(pp);
            }
        }
    }
    fclose(o);
    printf("hx422_subrender: %d cues, text in %ld of %ld frames", g_ncue, shown, frames);
    if (g_cut) printf("; %d cue%s cut to two lines", g_cut, g_cut == 1 ? "" : "s");
    if (nmissing) printf("; %d character%s not in the font (drawn as ?)", nmissing, nmissing == 1 ? "" : "s");
    printf("\n");
    return 0;
}
