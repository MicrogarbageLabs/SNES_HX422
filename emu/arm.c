/* ============================================================
 *  arm.c -- the ARM firmware's HX-422 service (firmware/sd2snes-hx422.patch,
 *  hx422_service and everything it calls), on a PC: the same command
 *  block, the same ops, the same stream lanes and FMV runs, with FatFs
 *  replaced by files in the game's folder. Kept close to the patch on
 *  purpose, function for function, so a change there is easy to carry
 *  over: when they differ, the patch is right.
 *
 *  Time. The firmware's main loop runs this every ARM_EVERY passes
 *  (core.c). An op is carried out at once, but its reply (status, ack,
 *  DONE) is posted when the op would have finished on the cart: about
 *  0.2 ms, plus its bytes at the SD card's ~1.5 MB/s (HX422EMU_F_INSTANT:
 *  no wait). Until then no new command is taken, and for a load into
 *  PSRAM the 65816's PSRAM reads are garbage, as they are while the SD DMA
 *  owns the bus.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <errno.h>
#include <sys/stat.h>
#include "hx_emu.h"

#define HX_CMD_BLOCK   0x2b00
#define HX_CLOCK_BLOCK 0x2b40

#define HX_OP_PING     1
#define HX_OP_LOAD     2
#define HX_OP_RELEASE  3
#define HX_OP_OPEN     4
#define HX_OP_READ     5
#define HX_OP_WRITE    6
#define HX_OP_CLOSE    7
#define HX_OP_HOLD     8
#define HX_OP_LOAD2    9
#define HX_OP_SOPEN   10
#define HX_OP_SCLOSE  11
#define HX_OP_SPAUSE  12
#define HX_OP_WAVINFO 13
#define HX_OP_SBURST  14
#define HX_OP_SOPENAT 15
#define HX_OP_FMV     16
#define HX_OP_SOPENTK 17
#define HX_OP_FMVBG   18
#define HX_OP_SDLOCK  19
#define HX_OP_CORE    20

#define HX_B_OFF       (HX_CMD_BLOCK + 4)
#define HX_B_ADDR      (HX_CMD_BLOCK + 8)
#define HX_B_LEN       (HX_CMD_BLOCK + 11)
#define HX_B_SENTINEL  (HX_CMD_BLOCK + 14)
#define HX_B_DONE      (HX_CMD_BLOCK + 15)
#define HX_B_STAGE     (HX_CMD_BLOCK + 18)
#define HX_B_SLOT      (HX_CMD_BLOCK + 19)
#define HX_B_MODE      (HX_CMD_BLOCK + 20)
#define HX_B_SIZE      (HX_CMD_BLOCK + 24)
#define HX_B_PATH      (HX_CMD_BLOCK + 32)
#define HX_PATH_LEN    32
#define HX_B_ECHO      0x2b4a
#define HX_ECHO_LEN    38

#define HX_BUSY        0xa5
#define HX_DONE        0x5a

#define HX_ST_OK       0x00
#define HX_ST_BADOP    0x02
#define HX_ST_BADSLOT  0x03
#define HX_ST_NOTOPEN  0x04
#define HX_ST_BADPATH  0x05
#define HX_ST_RANGE    0x06
#define HX_ST_BADSTRM  0x07
#define HX_ST_LOCKED   0x08
#define HX_ST_SHORT    0x20
#define HX_ST_FAT      0x40

#define HX_M_READ      0x01
#define HX_M_WRITE     0x02
#define HX_M_CREATE    0x04
#define HX_M_TRUNC     0x08

#define HX_SLOTS       2

/* FatFs's results, the ones a game can see */
enum { FR_OK = 0, FR_DISK_ERR = 1, FR_NO_FILE = 4, FR_NO_PATH = 5, FR_DENIED = 7, FR_EXIST = 8 };

#define HZ 100                       /* the firmware's tick: 10 ms */
#define SD_BPS 1500000u              /* the card's rate, roughly */

typedef uint64_t tick_t;
static tick_t getticks(void) { return E.passes * HZ / HX422EMU_RATE; }

/* ---- the command block, as the MCU sees it ------------------------------ */
static uint8_t snescmd_readbyte(uint16_t a) { return E.cmd[a & 0x3FF]; }
static void snescmd_writebyte(uint8_t v, uint16_t a) { E.cmd[a & 0x3FF] = v; }
static uint16_t snescmd_readshort(uint16_t a) { return (uint16_t)(snescmd_readbyte(a) | (snescmd_readbyte(a + 1) << 8)); }
static void snescmd_writeshort(uint16_t v, uint16_t a) { snescmd_writebyte((uint8_t)v, a); snescmd_writebyte((uint8_t)(v >> 8), a + 1); }
static uint32_t snescmd_readlong(uint16_t a) {
    return snescmd_readbyte(a) | ((uint32_t)snescmd_readbyte(a + 1) << 8)
         | ((uint32_t)snescmd_readbyte(a + 2) << 16) | ((uint32_t)snescmd_readbyte(a + 3) << 24);
}
static uint32_t hx_rd24(uint16_t a) {
    return snescmd_readbyte(a) | ((uint32_t)snescmd_readbyte(a + 1) << 8) | ((uint32_t)snescmd_readbyte(a + 2) << 16);
}
static void hx_wr24(uint32_t v, uint16_t a) {
    snescmd_writebyte(v & 0xff, a); snescmd_writebyte((v >> 8) & 0xff, a + 1); snescmd_writebyte((v >> 16) & 0xff, a + 2);
}
static void hx_wr32(uint32_t v, uint16_t a) { hx_wr24(v, a); snescmd_writebyte((v >> 24) & 0xff, a + 3); }

/* ---- files: FatFs's calls, on the PC ------------------------------------ */
typedef struct { FILE *f; int write; uint32_t size; } FIL;

static int fr_from_errno(int e) {
    if (e == ENOENT) return FR_NO_FILE;
    if (e == ENOTDIR) return FR_NO_PATH;
    if (e == EACCES || e == EPERM || e == EROFS) return FR_DENIED;
    return FR_DISK_ERR;
}

static int parent_exists(const char *path) {
    char d[1100];
    struct stat st;
    const char *s = strrchr(path, '/');
    if (!s) return 1;
    snprintf(d, sizeof d, "%.*s", (int)(s - path), path);
    return stat(d, &st) == 0 && S_ISDIR(st.st_mode);
}

#define FA_READ 1
#define FA_WRITE 2
#define FA_OPEN_ALWAYS 0x10
#define FA_CREATE_ALWAYS 0x08

static int f_open(FIL *fp, const char *path, int fm) {
    const char *m;
    struct stat st;
    int exists = stat(path, &st) == 0;
    memset(fp, 0, sizeof *fp);
    if (exists && S_ISDIR(st.st_mode)) return FR_DENIED;
    if (!exists && !parent_exists(path)) return FR_NO_PATH;
    if (fm & FA_CREATE_ALWAYS) m = "w+b";
    else if ((fm & FA_OPEN_ALWAYS) && !exists) m = "w+b";
    else if (fm & FA_WRITE) m = "r+b";
    else { if (!exists) return FR_NO_FILE; m = "rb"; }
    fp->f = fopen(path, m);
    if (!fp->f) return fr_from_errno(errno);
    fp->write = (fm & (FA_WRITE | FA_CREATE_ALWAYS)) != 0;
    fseek(fp->f, 0, SEEK_END);
    fp->size = (uint32_t)ftell(fp->f);
    fseek(fp->f, 0, SEEK_SET);
    return FR_OK;
}
static void f_close(FIL *fp) { if (fp->f) fclose(fp->f); fp->f = NULL; }
static int f_lseek(FIL *fp, uint32_t off) { return fseek(fp->f, (long)off, SEEK_SET) ? FR_DISK_ERR : FR_OK; }
static int f_read(FIL *fp, void *buf, uint32_t n, uint32_t *br) {
    *br = (uint32_t)fread(buf, 1, n, fp->f);
    return ferror(fp->f) ? FR_DISK_ERR : FR_OK;
}
static int f_write(FIL *fp, const void *buf, uint32_t n, uint32_t *bw) {
    long at = ftell(fp->f);
    *bw = (uint32_t)fwrite(buf, 1, n, fp->f);
    if ((uint32_t)at + *bw > fp->size) fp->size = (uint32_t)at + *bw;
    return ferror(fp->f) ? FR_DISK_ERR : FR_OK;
}
static uint32_t f_size(FIL *fp) { return fp->size; }

/* ---- the release's timing ------------------------------------------------- */
static struct {
    int pending;
    uint64_t at;
    uint8_t status, seq;
    int by_seq;
    uint64_t moved;                   /* bytes the op moved: its time */
    int seize;                        /* an SD DMA into PSRAM: the bus is the firmware's */
} R;

static void op_cost(uint64_t bytes) { R.moved += bytes; }

/* ---- the firmware's state ------------------------------------------------- */
static uint8_t hx_last_seq;
static int hx_seq_valid;
static FIL hx_fil[HX_SLOTS];
static uint8_t hx_fil_open[HX_SLOTS];
static char hx_path[1200];
static int hx_sd_unlocked;
static uint8_t hx_sbuf[4096];
static uint64_t clock_next;
static time_t clock_base;

/* the path sandbox: in the game's folder, no way out */
static int hx_component_ok(const uint8_t *s, int len) {
    if (len == 0) return 0;
    if (len == 1 && s[0] == '.') return 0;
    if (len == 2 && s[0] == '.' && s[1] == '.') return 0;
    return 1;
}

static int hx_resolve(void) {
    uint8_t rel[HX_PATH_LEN];
    int i, n, start, from;
    for (i = 0; i < HX_PATH_LEN - 1; i++) rel[i] = snescmd_readbyte(HX_B_PATH + i);
    rel[HX_PATH_LEN - 1] = 0;
    snescmd_writebyte(0, HX_B_ECHO);
    n = (int)strlen(E.rom_dir);
    memcpy(hx_path, E.rom_dir, n);
    if (!n || hx_path[n - 1] != '/') hx_path[n++] = '/';
    i = 0;
    while (rel[i] == '/') i++;
    start = i;
    for (; rel[i]; i++) {
        uint8_t c = rel[i];
        if (c == '\\' || c == ':' || c < 0x20) return 0;
        if (c == '/') {
            if (!hx_component_ok(rel + start, i - start)) return 0;
            start = i + 1;
        }
        hx_path[n++] = (char)c;
    }
    if (!hx_component_ok(rel + start, i - start)) return 0;
    hx_path[n] = 0;
    /* the echo: the last 37 characters, as the cart's would show them (its
     * folder is the card's, so the start differs from the cart's echo) */
    from = n > HX_ECHO_LEN - 1 ? n - (HX_ECHO_LEN - 1) : 0;
    for (i = 0; i < HX_ECHO_LEN; i++)
        snescmd_writebyte(from + i < n ? (uint8_t)hx_path[from + i] : 0, HX_B_ECHO + i);
    return 1;
}

static void hx_close_all(void) {
    for (int s = 0; s < HX_SLOTS; s++) {
        if (hx_fil_open[s]) f_close(&hx_fil[s]);
        hx_fil_open[s] = 0;
    }
}

static uint8_t hx_op_sdlock(void) {
    if (snescmd_readbyte(HX_B_MODE) & 1) { hx_sd_unlocked = 1; return HX_ST_OK; }
    for (int s = 0; s < HX_SLOTS; s++)
        if (hx_fil_open[s] && hx_fil[s].write) { f_close(&hx_fil[s]); hx_fil_open[s] = 0; }
    hx_sd_unlocked = 0;
    return HX_ST_OK;
}

static void hx_sram2_write(uint32_t dst, const uint8_t *buf, uint32_t n) {
    uint8_t *sr = mx_sram();
    for (uint32_t i = 0; i < n; i++) sr[(dst + i) & 0x7FFFF] = buf[i];
}

static void hx_stream_service(void);

/* LOAD: a span of a file into PSRAM (the SD DMA, in a release) */
static uint8_t hx422_load(void) {
    uint32_t off, dst, len, done = 0, br;
    FIL f;
    int fr;
    if (!hx_resolve()) return HX_ST_BADPATH;
    off = snescmd_readlong(HX_B_OFF);
    dst = hx_rd24(HX_B_ADDR);
    len = hx_rd24(HX_B_LEN);
    hx_log("load %s -> %06X, %u bytes", hx_path, dst, len);
    fr = f_open(&f, hx_path, FA_READ);
    if (fr) return (uint8_t)(HX_ST_FAT | fr);
    snescmd_writebyte(2, HX_B_STAGE);
    f_lseek(&f, off);
    snescmd_writebyte(3, HX_B_STAGE);
    R.seize = 1;
    while (done < len) {
        uint32_t want = len - done > sizeof hx_sbuf ? (uint32_t)sizeof hx_sbuf : len - done;
        /* the stock path reads whole sectors: the tail of the last one lands too */
        if (f_read(&f, hx_sbuf, want, &br) || !br) break;
        for (uint32_t i = 0; i < br; i++) E.psram[(dst + done + i) & (PSRAM_SIZE - 1)] = hx_sbuf[i];
        done += br;
        hx_wr24(done, HX_B_DONE);
        if (br < want) break;
    }
    op_cost(done);
    snescmd_writebyte(4, HX_B_STAGE);
    f_close(&f);
    snescmd_writebyte(5, HX_B_STAGE);
    return (done >= len) ? HX_ST_OK : HX_ST_SHORT;
}

/* LOAD2: a span of a file into the second bus, no release */
static uint8_t hx422_load2(void) {
    uint32_t off, dst, len, done = 0, br;
    FIL f;
    int fr;
    if (!hx_resolve()) return HX_ST_BADPATH;
    off = snescmd_readlong(HX_B_OFF);
    dst = hx_rd24(HX_B_ADDR);
    len = hx_rd24(HX_B_LEN);
    if (dst >= 0x80000 || len > 0x80000 - dst) return HX_ST_RANGE;
    hx_log("load2 %s @%u -> sram2 %05X, %u bytes", hx_path, off, dst, len);
    fr = f_open(&f, hx_path, FA_READ);
    if (fr) return (uint8_t)(HX_ST_FAT | fr);
    snescmd_writebyte(2, HX_B_STAGE);
    fr = f_lseek(&f, off);
    snescmd_writebyte(3, HX_B_STAGE);
    while (!fr && done < len) {
        uint32_t want = len - done > sizeof hx_sbuf ? (uint32_t)sizeof hx_sbuf : len - done;
        fr = f_read(&f, hx_sbuf, want, &br);
        if (fr || !br) break;
        hx_sram2_write(dst + done, hx_sbuf, br);
        done += br;
        hx_wr24(done, HX_B_DONE);
        if (br < want) break;
    }
    op_cost(done);
    snescmd_writebyte(4, HX_B_STAGE);
    f_close(&f);
    snescmd_writebyte(5, HX_B_STAGE);
    if (fr) return (uint8_t)(HX_ST_FAT | fr);
    return (done >= len) ? HX_ST_OK : HX_ST_SHORT;
}

/* ---- stream lanes ------------------------------------------------------------ */
#define HX_LANES        2
#define HX_LANE_STAT(l) (0x2b70 + 0x10 * (l))
#define HX_REFILL_MAX   16384u
#define HX_SBUF         4096u
#define HX_NO_LOOP      0xffffffffu
#define HX_LOOP_FILE    0xfffffffeu

struct hx_lane {
    FIL fil;
    uint8_t open, eof, err, rd_live, last_ticks, last_kb;
    uint8_t ended, silence;
    uint32_t rd_stale;
    uint32_t ring_base, ring_bytes, ring_frames, fb;
    uint32_t start, refill;
    uint32_t data_off, data_end, loop_pos, pos;
    uint32_t wr_u, rd_u, refills;
    tick_t pause_until;
};
static struct hx_lane hx_lane[HX_LANES];

static void hx_lane_mirror(int ln) {
    struct hx_lane *L = &hx_lane[ln];
    uint16_t a = HX_LANE_STAT(ln);
    hx_wr32(L->refills, a);
    hx_wr32(L->wr_u & 0xfffff, a + 4);
    hx_wr32(L->rd_u & 0xfffff, a + 8);
    snescmd_writebyte((L->open ? 1 : 0) | (L->eof ? 2 : 0) | (L->ended ? 2 : 0)
                      | (getticks() < L->pause_until ? 4 : 0), a + 12);
    snescmd_writebyte(L->err, a + 13);
    snescmd_writebyte(L->last_ticks, a + 14);
    snescmd_writebyte(L->last_kb, a + 15);
}

static int hx_wav_parse(FIL *fp, uint32_t *off, uint32_t *size, uint32_t *rate, uint32_t *ch, uint32_t *bits,
                        uint32_t *fmt, uint32_t *balign, uint32_t *frames) {
    uint8_t h[24];
    uint32_t br, pos = 12, len, fact = 0;
    int have_fmt = 0, have_fact = 0;
    if (f_lseek(fp, 0) || f_read(fp, h, 12, &br) || br != 12) return -1;
    if (memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVE", 4)) return -1;
    for (;;) {
        if (f_lseek(fp, pos) || f_read(fp, h, 8, &br) || br != 8) return -1;
        len = h[4] | (h[5] << 8) | (h[6] << 16) | ((uint32_t)h[7] << 24);
        if (!memcmp(h, "fmt ", 4)) {
            if (f_read(fp, h, 16, &br) || br != 16) return -1;
            *fmt = h[0] | (h[1] << 8);
            if (*fmt != 1 && *fmt != 0x11) return -1;
            *ch = h[2] | (h[3] << 8);
            *rate = h[4] | (h[5] << 8) | (h[6] << 16) | ((uint32_t)h[7] << 24);
            *balign = h[12] | (h[13] << 8);
            *bits = h[14] | (h[15] << 8);
            have_fmt = 1;
        } else if (!memcmp(h, "fact", 4) && len >= 4) {
            if (f_read(fp, h, 4, &br) || br != 4) return -1;
            fact = h[0] | (h[1] << 8) | (h[2] << 16) | ((uint32_t)h[3] << 24);
            have_fact = 1;
        } else if (!memcmp(h, "data", 4)) {
            if (!have_fmt || !*ch) return -1;
            *off = pos + 8;
            *size = len;
            if (*fmt == 1) *frames = (*ch * *bits / 8) ? len / (*ch * *bits / 8) : 0;
            else if (have_fact) *frames = fact;
            else {
                uint32_t hdr = 4 * *ch, spb = *balign > hdr ? (*balign - hdr) * 2 / *ch + 1 : 0;
                uint32_t rem = *balign ? len % *balign : 0;
                *frames = (*balign ? len / *balign : 0) * spb + (rem > hdr ? (rem - hdr) * 2 / *ch + 1 : 0);
            }
            return 0;
        }
        pos += 8 + len + (len & 1);
        if (pos + 8 > f_size(fp)) return -1;   /* FatFs would fail the read: the same end */
    }
}

static int hx_wav_smpl(FIL *fp, uint32_t *start, uint32_t *end) {
    uint8_t h[60];
    uint32_t br, pos = 12, len;
    while (pos + 8 <= f_size(fp)) {
        if (f_lseek(fp, pos) || f_read(fp, h, 8, &br) || br != 8) return -1;
        len = h[4] | (h[5] << 8) | (h[6] << 16) | ((uint32_t)h[7] << 24);
        if (!memcmp(h, "smpl", 4) && len >= sizeof h) {
            if (f_read(fp, h, sizeof h, &br) || br != sizeof h) return -1;
            if (!(h[28] | h[29] | h[30] | h[31])) return -1;
            *start = h[44] | (h[45] << 8) | (h[46] << 16) | ((uint32_t)h[47] << 24);
            *end = h[48] | (h[49] << 8) | (h[50] << 16) | ((uint32_t)h[51] << 24);
            return 0;
        }
        pos += 8 + len + (len & 1);
    }
    return -1;
}

static uint32_t hx_lane_fill(int ln, uint32_t max) {
    struct hx_lane *L = &hx_lane[ln];
    uint32_t rd = mx_lane_rd(ln);
    uint32_t used = L->wr_u - L->rd_u;
    uint32_t delta = (rd - (L->rd_u & 0xfffff)) & 0xfffff;
    uint32_t space, total = 0, br;
    tick_t t0 = getticks();
    if (!L->rd_live && rd != L->rd_stale) L->rd_live = 1;
    if (L->rd_live && delta <= used) L->rd_u += delta;
    used = L->wr_u - L->rd_u;
    space = (L->ring_frames - used) * L->fb;
    if (space > max) space = max;
    space -= space % L->fb;
    while (space && !L->eof) {
        uint32_t slot = ((L->wr_u - L->start) % L->ring_frames) * L->fb;
        uint32_t n = space, left = L->data_end - L->pos;
        if (!left && L->loop_pos == HX_NO_LOOP) {
            L->ended = 1;
            if (n > L->ring_bytes - slot) n = L->ring_bytes - slot;
            if (n > HX_SBUF) n = HX_SBUF;
            n -= n % L->fb;
            if (!n) break;
            memset(hx_sbuf, L->silence, n);
            hx_sram2_write(L->ring_base + slot, hx_sbuf, n);
            L->wr_u += n / L->fb;
            space -= n;
            total += n;
            continue;
        }
        if (!left) {
            L->pos = L->loop_pos;
            if (f_lseek(&L->fil, L->pos)) { L->err = 0xfd; L->eof = 1; break; }
            continue;
        }
        if (n > L->ring_bytes - slot) n = L->ring_bytes - slot;
        if (n > left) n = left;
        if (n > HX_SBUF) n = HX_SBUF;
        n -= n % L->fb;
        if (!n) { L->eof = 1; break; }
        if (f_read(&L->fil, hx_sbuf, n, &br) || br != n) { L->err = 0xff; L->eof = 1; break; }
        hx_sram2_write(L->ring_base + slot, hx_sbuf, n);
        if (slot == 0) {                     /* the bring-up mirror at $2B80 */
            hx_wr32((uint32_t)hx_sbuf[0] | ((uint32_t)hx_sbuf[1] << 8) | ((uint32_t)hx_sbuf[2] << 16)
                    | ((uint32_t)hx_sbuf[3] << 24), 0x2b80);
            hx_wr32(L->pos, 0x2b84);
            hx_wr32(L->refills, 0x2b88);
            hx_wr32(L->wr_u, 0x2b8c);
        }
        L->pos += n;
        L->wr_u += n / L->fb;
        space -= n;
        total += n;
    }
    if (total) {
        mx_lane_publish(ln, L->wr_u & 0xfffff);
        L->refills++;
        L->last_ticks = (uint8_t)(getticks() - t0);
        L->last_kb = (uint8_t)(total >> 10);
    }
    return total;
}

static void hx_lane_close(int ln) {
    if (hx_lane[ln].open) f_close(&hx_lane[ln].fil);
    memset(&hx_lane[ln], 0, sizeof hx_lane[ln]);
    hx_lane_mirror(ln);
}

static uint8_t hx_op_wavinfo(void) {
    FIL f;
    uint32_t off, size, rate, ch, bits, fmt, balign, frames;
    int r;
    if (!hx_resolve()) return HX_ST_BADPATH;
    if (f_open(&f, hx_path, FA_READ)) return HX_ST_FAT | FR_NO_FILE;
    r = hx_wav_parse(&f, &off, &size, &rate, &ch, &bits, &fmt, &balign, &frames);
    f_close(&f);
    if (r) return HX_ST_BADSTRM;
    hx_wr32(off, HX_B_OFF);
    hx_wr32(size, HX_B_SIZE);
    hx_wr24(rate, HX_B_ADDR);
    snescmd_writebyte((uint8_t)(ch * bits / 8), HX_B_MODE);
    snescmd_writebyte((uint8_t)ch, HX_B_MODE + 1);
    snescmd_writebyte((uint8_t)bits, HX_B_MODE + 2);
    snescmd_writebyte((uint8_t)fmt, HX_B_MODE + 3);
    snescmd_writeshort((uint16_t)balign, HX_B_LEN);
    hx_wr32(frames, HX_CMD_BLOCK + 28);
    return HX_ST_OK;
}

static uint8_t hx_op_sopen(int at) {
    int ln = snescmd_readbyte(HX_B_SLOT);
    uint32_t seek = at == 1 ? snescmd_readlong(HX_CMD_BLOCK + 28) : 0;
    struct hx_lane *L;
    uint32_t start = snescmd_readlong(HX_B_OFF);
    uint32_t loop = snescmd_readlong(HX_B_SIZE);
    uint32_t off, size, rate, ch, bits, fmt = 0, balign, frames;
    int fr;
    if (ln >= HX_LANES) return HX_ST_BADSLOT;
    if (!hx_resolve()) return HX_ST_BADPATH;
    hx_lane_close(ln);
    L = &hx_lane[ln];
    L->ring_base = hx_rd24(HX_B_ADDR);
    L->ring_bytes = hx_rd24(HX_B_LEN);
    L->fb = snescmd_readbyte(HX_B_MODE);
    fr = f_open(&L->fil, hx_path, FA_READ);
    if (fr) return (uint8_t)(HX_ST_FAT | fr);
    if (!hx_wav_parse(&L->fil, &off, &size, &rate, &ch, &bits, &fmt, &balign, &frames)) {
        if (fmt != 1) { f_close(&L->fil); return HX_ST_BADSTRM; }
        if (bits == 8) L->silence = 0x80;
        if (!L->fb) L->fb = ch * bits / 8;
        L->data_off = off;
        L->data_end = off + size;
        if (at == 2) {
            L->data_off = snescmd_readlong(HX_CMD_BLOCK + 28);
            L->data_end = L->data_off + size;
        }
    } else {
        L->data_off = 0;
        L->data_end = f_size(&L->fil);
    }
    if (L->data_end > f_size(&L->fil)) L->data_end = f_size(&L->fil);
    if ((L->fb != 1 && L->fb != 2 && L->fb != 4) || L->ring_bytes < 4096 || (L->ring_bytes % L->fb)
        || L->ring_base + L->ring_bytes > 0x80000) {
        f_close(&L->fil);
        return HX_ST_BADSTRM;
    }
    L->data_end -= (L->data_end - L->data_off) % L->fb;
    if (loop == HX_LOOP_FILE) {
        uint32_t ls, le, total = (L->data_end - L->data_off) / L->fb;
        loop = 0;
        if (!hx_wav_smpl(&L->fil, &ls, &le)) {
            if (le >= total) le = total - 1;
            if (ls < le) { loop = ls; L->data_end = L->data_off + (le + 1) * L->fb; }
        }
    }
    L->ring_frames = L->ring_bytes / L->fb;
    L->start = start;
    L->refill = L->ring_bytes / 5;
    if (L->refill > HX_REFILL_MAX) L->refill = HX_REFILL_MAX;
    L->refill -= L->refill % L->fb;
    L->pos = L->data_off + (seek + start) * L->fb;
    L->loop_pos = (loop == HX_NO_LOOP) ? HX_NO_LOOP : L->data_off + loop * L->fb;
    if (seek >= (L->data_end - L->data_off) / L->fb || L->pos >= L->data_end
        || (loop != HX_NO_LOOP && L->loop_pos >= L->data_end)) {
        f_close(&L->fil);
        return HX_ST_BADSTRM;
    }
    if (f_lseek(&L->fil, L->pos)) { f_close(&L->fil); return HX_ST_FAT | FR_DISK_ERR; }
    L->open = 1;
    L->wr_u = L->rd_u = start;
    L->rd_stale = mx_lane_rd(ln);
    mx_lane_publish(ln, L->wr_u & 0xfffff);
    hx_log("stream %d %s data@%u frame %u ring %05X+%u fb %u", ln, hx_path, L->data_off, start,
           L->ring_base, L->ring_bytes, L->fb);
    {
        uint32_t n, all = 0;
        while ((n = hx_lane_fill(ln, 0x80000))) all += n;
        op_cost(all);
    }
    hx_lane_mirror(ln);
    return L->err ? (uint8_t)(HX_ST_FAT | L->err) : HX_ST_OK;
}

static void hx_stream_service(void) {
    for (int ln = 0; ln < HX_LANES; ln++) {
        struct hx_lane *L = &hx_lane[ln];
        if (!L->open) continue;
        if (!L->eof && getticks() >= L->pause_until) {
            uint32_t used = L->wr_u - L->rd_u;
            hx_lane_fill(ln, (L->ring_frames - used) * L->fb >= L->refill ? L->refill : 0);
        }
        hx_lane_mirror(ln);
    }
}

/* ---- file slots ------------------------------------------------------------ */
static uint8_t hx_op_open(int slot) {
    uint8_t mode = snescmd_readbyte(HX_B_MODE);
    int fm = 0, fr;
    if (!hx_resolve()) return HX_ST_BADPATH;
    if ((mode & (HX_M_WRITE | HX_M_CREATE | HX_M_TRUNC)) && !hx_sd_unlocked) return HX_ST_LOCKED;
    if (hx_fil_open[slot]) { f_close(&hx_fil[slot]); hx_fil_open[slot] = 0; }
    if (mode & HX_M_READ) fm |= FA_READ;
    if (mode & HX_M_WRITE) fm |= FA_WRITE;
    if (mode & HX_M_TRUNC) fm |= FA_CREATE_ALWAYS | FA_WRITE;
    else if (mode & HX_M_CREATE) fm |= FA_OPEN_ALWAYS | FA_WRITE;
    if (!fm) fm = FA_READ;
    hx_log("open %d %s mode %02x", slot, hx_path, mode);
    fr = f_open(&hx_fil[slot], hx_path, fm);
    if (fr) return (uint8_t)(HX_ST_FAT | fr);
    hx_fil_open[slot] = 1;
    return HX_ST_OK;
}

static uint8_t hx_op_read(int slot) {
    FIL *fp = &hx_fil[slot];
    uint32_t off = snescmd_readlong(HX_B_OFF), dst = hx_rd24(HX_B_ADDR), len = hx_rd24(HX_B_LEN);
    uint32_t done = 0, br;
    if (fp->write) fflush(fp->f);
    if (f_lseek(fp, off)) return HX_ST_FAT | FR_DISK_ERR;
    R.seize = 1;
    while (done < len) {
        uint32_t want = len - done > sizeof hx_sbuf ? (uint32_t)sizeof hx_sbuf : len - done;
        if (f_read(fp, hx_sbuf, want, &br)) { op_cost(done); return HX_ST_FAT | FR_DISK_ERR; }
        for (uint32_t i = 0; i < br; i++) E.psram[(dst + done + i) & (PSRAM_SIZE - 1)] = hx_sbuf[i];
        done += br;
        hx_wr24(done, HX_B_DONE);
        if (br < want) break;
    }
    op_cost(done);
    return (done >= len) ? HX_ST_OK : HX_ST_SHORT;
}

static uint8_t hx_op_write(int slot) {
    FIL *fp = &hx_fil[slot];
    uint32_t off = snescmd_readlong(HX_B_OFF), src = hx_rd24(HX_B_ADDR), len = hx_rd24(HX_B_LEN);
    uint32_t done = 0, bw;
    if (!hx_sd_unlocked) return HX_ST_LOCKED;
    if (!fp->write) return HX_ST_FAT | FR_DENIED;
    if (f_lseek(fp, off)) return HX_ST_FAT | FR_DISK_ERR;
    while (done < len) {
        uint32_t n = len - done > 512 ? 512 : len - done;
        for (uint32_t i = 0; i < n; i++) hx_sbuf[i] = E.psram[(src + done + i) & (PSRAM_SIZE - 1)];
        if (f_write(fp, hx_sbuf, n, &bw)) return HX_ST_FAT | FR_DISK_ERR;
        done += bw;
        hx_wr24(done, HX_B_DONE);
        if (bw < n) break;
    }
    fflush(fp->f);
    op_cost(done);
    return (done >= len) ? HX_ST_OK : HX_ST_SHORT;
}

static uint8_t hx_op_file(uint8_t op) {
    int slot = snescmd_readbyte(HX_B_SLOT);
    uint8_t status;
    if (slot >= HX_SLOTS) return HX_ST_BADSLOT;
    if (op == HX_OP_OPEN) status = hx_op_open(slot);
    else if (op == HX_OP_CLOSE) {
        if (hx_fil_open[slot]) f_close(&hx_fil[slot]);
        hx_fil_open[slot] = 0;
        return HX_ST_OK;
    } else if (!hx_fil_open[slot]) return HX_ST_NOTOPEN;
    else if (op == HX_OP_READ) status = hx_op_read(slot);
    else status = hx_op_write(slot);
    if (hx_fil_open[slot]) hx_wr32(f_size(&hx_fil[slot]), HX_B_SIZE);
    return status;
}

/* ---- FMV runs ---------------------------------------------------------------- */
#define HX_B_FMV_USED  (HX_CMD_BLOCK + 28)
#define HX_B_FMV_STOP  (HX_CMD_BLOCK + 30)
#define HX_B_FMV_SUB   (HX_CMD_BLOCK + 20)
#define HX_B_FMV_ASEQ  (HX_CMD_BLOCK + 21)
#define HX_FMVBG       0x2bc0
#define HX_RETARGET_MARGIN 4096u

static FIL hx_fmv_fil;
static struct {
    uint32_t nsub, fstride, toff, aoff, alen, boff, blen;
} hx_fmv_trk;

struct hx_fmv_run {
    uint8_t active;
    uint32_t off, ring, rec, nring, total;
    uint32_t written, last_used;
    uint8_t last_sub, last_aseq;
    tick_t moved;
    uint64_t next_at;                 /* the card's time for the last record */
    int live;                         /* an `r3d_hxv -live` clip on the 3D core: the core renders the records */
    uint16_t a_used, a_stop, a_sub, a_aseq, a_aoff, a_done;
};
#define LIVE_AHEAD 3                  /* a live clip's records: this many past what the player has used, after its prefill */
static struct hx_fmv_run hx_fmv_fg, hx_fmv_bg;

static void hx_fmv_tracks(uint32_t rec) {
    uint32_t br;
    const uint8_t *h = hx_sbuf + 44;
    hx_fmv_trk.nsub = 1;
    hx_fmv_trk.fstride = rec;
    if (f_lseek(&hx_fmv_fil, 0) || f_read(&hx_fmv_fil, hx_sbuf, 300, &br) || br != 300) return;
    if (memcmp(hx_sbuf + 36, "hxfv", 4) || memcmp(h, "HXFV", 4) || (h[4] | (h[5] << 8)) < 4) return;
    if (h[224] < 2 || h[224] > 8) return;
    hx_fmv_trk.nsub = h[224];
    hx_fmv_trk.fstride = (uint32_t)(h[226] | (h[227] << 8)) * 512;
    hx_fmv_trk.toff = h[228] | (h[229] << 8) | ((uint32_t)h[230] << 16) | ((uint32_t)h[231] << 24);
    hx_fmv_trk.aoff = h[232] | (h[233] << 8);
    hx_fmv_trk.alen = h[234] | (h[235] << 8);
    hx_fmv_trk.boff = h[236] | (h[237] << 8);
    hx_fmv_trk.blen = h[238] | (h[239] << 8);
    if (hx_fmv_trk.fstride < rec || hx_fmv_trk.alen + hx_fmv_trk.blen > HX_SBUF
        || hx_fmv_trk.aoff + hx_fmv_trk.alen > rec || hx_fmv_trk.boff + hx_fmv_trk.blen > rec)
        hx_fmv_trk.nsub = 1, hx_fmv_trk.fstride = rec;
}

static int hx_fmv_put_sub(uint32_t at, uint32_t dst, uint32_t k) {
    uint32_t n = hx_fmv_trk.alen + hx_fmv_trk.blen, br;
    int fr;
    if (k == 0) {
        fr = f_lseek(&hx_fmv_fil, at + hx_fmv_trk.aoff);
        if (!fr) fr = f_read(&hx_fmv_fil, hx_sbuf, hx_fmv_trk.alen, &br);
        if (!fr) fr = f_lseek(&hx_fmv_fil, at + hx_fmv_trk.boff);
        if (!fr) fr = f_read(&hx_fmv_fil, hx_sbuf + hx_fmv_trk.alen, hx_fmv_trk.blen, &br);
    } else {
        fr = f_lseek(&hx_fmv_fil, at + hx_fmv_trk.toff + (k - 1) * n);
        if (!fr) fr = f_read(&hx_fmv_fil, hx_sbuf, n, &br);
    }
    if (fr) return fr;
    hx_sram2_write(dst + hx_fmv_trk.aoff, hx_sbuf, hx_fmv_trk.alen);
    hx_sram2_write(dst + hx_fmv_trk.boff, hx_sbuf + hx_fmv_trk.alen, hx_fmv_trk.blen);
    return FR_OK;
}

static void hx_lane_retarget(int ln, uint32_t noff) {
    struct hx_lane *L = &hx_lane[ln];
    uint32_t size, f, end, br;
    if (!L->open || L->loop_pos != HX_NO_LOOP || noff == L->data_off) return;
    hx_lane_fill(ln, 0);
    size = L->data_end - L->data_off;
    L->pos = noff + (L->pos - L->data_off);
    L->data_off = noff;
    L->data_end = noff + size;
    if (L->data_end > f_size(&L->fil)) L->data_end = f_size(&L->fil);
    if (L->pos > L->data_end) L->pos = L->data_end;
    f = L->rd_u + HX_RETARGET_MARGIN;
    if (f < L->start) f = L->start;
    end = L->wr_u;
    while (f < end && !L->ended) {
        uint32_t slot = ((f - L->start) % L->ring_frames) * L->fb;
        uint32_t n = (end - f) * L->fb, from = L->pos - (end - f) * L->fb;
        if (n > L->ring_bytes - slot) n = L->ring_bytes - slot;
        if (n > HX_SBUF) n = HX_SBUF;
        n -= n % L->fb;
        if (!n) break;
        if (f_lseek(&L->fil, from) || f_read(&L->fil, hx_sbuf, n, &br) || br != n) break;
        hx_sram2_write(L->ring_base + slot, hx_sbuf, n);
        f += n / L->fb;
    }
    f_lseek(&L->fil, L->pos);
    hx_log("stream %d -> track at %u", ln, noff);
}

static uint8_t hx_fmv_open(struct hx_fmv_run *F) {
    int fr;
    if (hx_fmv_fg.active || hx_fmv_bg.active) return HX_ST_BADSTRM;
    F->off = snescmd_readlong(HX_B_OFF);
    F->ring = hx_rd24(HX_B_ADDR);
    F->rec = hx_rd24(HX_B_LEN);
    F->nring = snescmd_readbyte(HX_B_SLOT);
    F->total = snescmd_readlong(HX_B_SIZE);
    F->written = 0;
    F->last_used = 0;
    F->moved = getticks();
    F->next_at = 0;
    if (!hx_resolve()) return HX_ST_BADPATH;
    if (!F->nring || !F->rec || F->rec % 512 || F->off % 512 || !F->total) return HX_ST_BADSTRM;
    if (F->ring >= 0x80000 || F->nring * F->rec > 0x80000 - F->ring) return HX_ST_RANGE;
    fr = f_open(&hx_fmv_fil, hx_path, FA_READ);
    if (fr) return (uint8_t)(HX_ST_FAT | fr);
    hx_fmv_tracks(F->rec);
    F->live = hx_sbuf[44 + 220] == 'L' && E.core == CORE_3D && F->rec == 38400;
    hx_log("fmv %s rec@%u x%u, ring %06X x%u of %u B, %u subtitle tracks%s%s", hx_path, F->off, F->total,
           F->ring, F->nring, F->rec, hx_fmv_trk.nsub, F == &hx_fmv_bg ? ", background" : "",
           F->live ? ", live: the 3D core renders it" : "");
    hx_wr24(0, F->a_done);
    F->last_sub = snescmd_readbyte(F->a_sub);
    F->last_aseq = snescmd_readbyte(F->a_aseq);
    F->active = 1;
    return HX_ST_OK;
}

static void hx_fmv_close(struct hx_fmv_run *F) {
    if (!F->active) return;
    f_close(&hx_fmv_fil);
    F->active = 0;
}

static uint8_t hx_fmv_step(struct hx_fmv_run *F) {
    uint32_t used, done, br;
    uint8_t s;
    int fr = FR_OK;
    used = snescmd_readshort(F->a_used);
    if (used != F->last_used) { F->last_used = used; F->moved = getticks(); }
    else if (getticks() - F->moved > 10 * HZ) return HX_ST_SHORT;
    if (used > F->written) used = F->written;

    s = snescmd_readbyte(F->a_sub);
    if (s != F->last_sub) {
        F->last_sub = s;
        if (hx_fmv_trk.nsub > 1 && s != 0xff) {
            if (s >= hx_fmv_trk.nsub) s = (uint8_t)(hx_fmv_trk.nsub - 1);
            for (uint32_t r = used; r < F->written; r++)
                if (hx_fmv_put_sub(F->off + r * hx_fmv_trk.fstride, F->ring + (r % F->nring) * F->rec, s)) break;
        }
    }
    s = snescmd_readbyte(F->a_aseq);
    if (s != F->last_aseq) {
        F->last_aseq = s;
        hx_lane_retarget(0, snescmd_readlong(F->a_aoff));
    }

    if (F->live) {                    /* the 3D core's frames, rendered as the picture needs them */
        if (F->written < F->total && (F->written < F->nring || F->written - used < LIVE_AHEAD)
            && F->written - used < F->nring) {
            static uint8_t rb[38400];
            if (r3d_live_record(F->written, rb)) {
                hx_sram2_write(F->ring + (F->written % F->nring) * F->rec, rb, F->rec);
                F->written++;
                hx_wr24(F->written, F->a_done);
            }
        }
        return HX_ST_OK;
    }
    if (F->written < F->total && F->written - used < F->nring && E.passes >= F->next_at) {
        uint32_t dst = F->ring + (F->written % F->nring) * F->rec;
        uint32_t at = F->off + F->written * hx_fmv_trk.fstride;
        uint8_t sub = snescmd_readbyte(F->a_sub);
        fr = f_lseek(&hx_fmv_fil, at);
        if (fr) return (uint8_t)(HX_ST_FAT | fr);
        for (done = 0; done < F->rec; done += br) {
            fr = f_read(&hx_fmv_fil, hx_sbuf, 512, &br);
            if (fr || br != 512) break;
            hx_sram2_write(dst + done, hx_sbuf, 512);
        }
        if (done < F->rec) return fr ? (uint8_t)(HX_ST_FAT | fr) : HX_ST_SHORT;
        if (hx_fmv_trk.nsub > 1 && sub != 0 && sub != 0xff) {
            if (sub >= hx_fmv_trk.nsub) sub = (uint8_t)(hx_fmv_trk.nsub - 1);
            fr = hx_fmv_put_sub(at, dst, sub);
            if (fr) return (uint8_t)(HX_ST_FAT | fr);
        }
        F->written++;
        hx_wr24(F->written, F->a_done);
        if (!(E.flags & HX422EMU_F_INSTANT))
            F->next_at = E.passes + (uint64_t)F->rec * HX422EMU_RATE / SD_BPS;
    }
    return HX_ST_OK;
}

static void hx_fmv_bg_service(void) {
    struct hx_fmv_run *F = &hx_fmv_bg;
    uint8_t status;
    if (!F->active) return;
    if (snescmd_readbyte(F->a_stop)) {
        hx_fmv_close(F);
        snescmd_writebyte(2, HX_FMVBG + 15);
        return;
    }
    status = hx_fmv_step(F);
    if (status != HX_ST_OK) {
        hx_fmv_close(F);
        snescmd_writebyte(0x80 | status, HX_FMVBG + 15);
    }
}

/* ---- op 20: the FPGA reconfigured ----------------------------------------------- */
static int core_kind(const char *name) {
    const char *b = strrchr(name, '/');
    b = b ? b + 1 : name;
    if (strstr(b, "_3d") || strstr(b, "_3D")) return CORE_3D;
    return CORE_2D;
}

static uint8_t hx_op_core(int *kind) {
    struct stat st;
    if (snescmd_readbyte(HX_B_PATH) == 0) { *kind = CORE_2D; hx_log("core: the game's own (2D)"); return HX_ST_OK; }
    if (!hx_resolve()) return HX_ST_BADPATH;
    *kind = core_kind(hx_path);
    if (stat(hx_path, &st) != 0)              /* the cart refuses a missing file; here a known core needs none */
        hx_log("core %s: not in the folder, using the emulator's %s core", hx_path, *kind == CORE_3D ? "3D" : "2D");
    else
        hx_log("core %s (%s)", hx_path, *kind == CORE_3D ? "3D" : "2D");
    return HX_ST_OK;
}

/* ---- the service ------------------------------------------------------------------- */
static void post_reply(void) {
    snescmd_writebyte(R.status, HX_CMD_BLOCK + 3);
    snescmd_writebyte(R.seq, HX_CMD_BLOCK + 2);
    if (!R.by_seq) snescmd_writebyte(HX_DONE, HX_B_SENTINEL);
    R.pending = 0;
}

static void schedule_reply(uint8_t status, uint8_t seq, int by_seq, uint64_t extra_passes) {
    uint64_t t = 0;
    if (!(E.flags & HX422EMU_F_INSTANT))
        t = MS_PASSES(1) / 5 + R.moved * HX422EMU_RATE / SD_BPS + extra_passes;
    R.status = status;
    R.seq = seq;
    R.by_seq = by_seq;
    R.at = E.passes + t;
    R.pending = 1;
    if (R.seize && !(E.flags & HX422EMU_F_LOOSE) && E.psram_seized_until < R.at) E.psram_seized_until = R.at;
    if (!t) post_reply();
}

static void clock_publish(void) {
    time_t now = clock_base + (time_t)(E.passes / HX422EMU_RATE);
    struct tm *t = localtime(&now);
    uint8_t s = snescmd_readbyte(HX_CLOCK_BLOCK + 0);
    snescmd_writebyte((uint8_t)(s + 1), HX_CLOCK_BLOCK + 0);
    snescmd_writebyte(1, HX_CLOCK_BLOCK + 1);
    snescmd_writeshort((uint16_t)(t->tm_year + 1900), HX_CLOCK_BLOCK + 2);
    snescmd_writebyte((uint8_t)(t->tm_mon + 1), HX_CLOCK_BLOCK + 4);
    snescmd_writebyte((uint8_t)t->tm_mday, HX_CLOCK_BLOCK + 5);
    snescmd_writebyte((uint8_t)t->tm_wday, HX_CLOCK_BLOCK + 6);
    snescmd_writebyte((uint8_t)t->tm_hour, HX_CLOCK_BLOCK + 7);
    snescmd_writebyte((uint8_t)t->tm_min, HX_CLOCK_BLOCK + 8);
    snescmd_writebyte((uint8_t)t->tm_sec, HX_CLOCK_BLOCK + 9);
    snescmd_writebyte((uint8_t)(s + 2), HX_CLOCK_BLOCK + 0);
}

void arm_service(void) {
    uint8_t seq, op, status = HX_ST_OK;
    int by_seq;

    if (R.pending && E.passes >= R.at) post_reply();

    /* op 16: the FMV run, the 65816 parked in WRAM until it says stop */
    if (hx_fmv_fg.active) {
        struct hx_fmv_run *F = &hx_fmv_fg;
        if (snescmd_readbyte(F->a_stop)) status = HX_ST_OK;
        else status = hx_fmv_step(F);
        if (snescmd_readbyte(F->a_stop) || status != HX_ST_OK) {
            hx_fmv_close(F);
            snescmd_writebyte(4, HX_B_STAGE);
            R.moved = 0; R.seize = 0;
            schedule_reply(status, R.seq, 0, 0);
        }
    } else if (!R.pending) {
        seq = snescmd_readbyte(HX_CMD_BLOCK + 0);
        op = snescmd_readbyte(HX_CMD_BLOCK + 1);
        by_seq = (op == HX_OP_PING || op == HX_OP_LOAD2 || op == HX_OP_SOPEN || op == HX_OP_SCLOSE
                  || op == HX_OP_SPAUSE || op == HX_OP_WAVINFO || op == HX_OP_SBURST || op == HX_OP_SOPENAT
                  || op == HX_OP_SOPENTK || op == HX_OP_FMVBG);
        if (by_seq ? (!hx_seq_valid || seq != hx_last_seq) : (snescmd_readbyte(HX_B_SENTINEL) == HX_BUSY)) {
            uint64_t extra = 0;
            int kind = -1;
            hx_last_seq = seq;
            hx_seq_valid = 1;
            R.moved = 0;
            R.seize = 0;
            if (op != HX_OP_PING) snescmd_writebyte(1, HX_B_STAGE);
            switch (op) {
            case HX_OP_PING: {
                uint16_t payload = snescmd_readshort(HX_CMD_BLOCK + 4), reply = (uint16_t)~payload;
                reply = (uint16_t)((reply >> 8) | (reply << 8));
                snescmd_writeshort(reply, HX_CMD_BLOCK + 6);
                status = HX_ST_OK;
                break;
            }
            case HX_OP_LOAD:    status = hx422_load(); break;
            case HX_OP_LOAD2:   status = hx422_load2(); break;
            case HX_OP_SOPEN: case HX_OP_SOPENAT: case HX_OP_SOPENTK:
                status = hx_op_sopen(op == HX_OP_SOPENAT ? 1 : op == HX_OP_SOPENTK ? 2 : 0);
                break;
            case HX_OP_WAVINFO: status = hx_op_wavinfo(); break;
            case HX_OP_SBURST: {
                uint32_t dst = hx_rd24(HX_B_ADDR), len = hx_rd24(HX_B_LEN), i;
                uint8_t sd = snescmd_readbyte(HX_B_OFF);
                if (len > sizeof hx_sbuf) { status = HX_ST_BADSTRM; break; }
                for (i = 0; i < len; i++) hx_sbuf[i] = (uint8_t)(sd + i * 7 + (i >> 8));
                hx_sram2_write(dst, hx_sbuf, len);
                status = HX_ST_OK;
                break;
            }
            case HX_OP_SCLOSE:
                if (snescmd_readbyte(HX_B_SLOT) >= HX_LANES) status = HX_ST_BADSLOT;
                else { hx_lane_close(snescmd_readbyte(HX_B_SLOT)); status = HX_ST_OK; }
                break;
            case HX_OP_SPAUSE: {
                int ln = snescmd_readbyte(HX_B_SLOT);
                uint32_t ms = hx_rd24(HX_B_LEN);
                if (ln >= HX_LANES) { status = HX_ST_BADSLOT; break; }
                if (ms > 10000) ms = 10000;
                hx_lane[ln].pause_until = getticks() + (ms * HZ + 999) / 1000;
                status = HX_ST_OK;
                break;
            }
            case HX_OP_FMV: {
                struct hx_fmv_run *F = &hx_fmv_fg;
                F->a_used = HX_B_FMV_USED; F->a_stop = HX_B_FMV_STOP; F->a_sub = HX_B_FMV_SUB;
                F->a_aseq = HX_B_FMV_ASEQ; F->a_aoff = HX_B_OFF; F->a_done = HX_B_DONE;
                status = hx_fmv_open(F);
                if (status == HX_ST_OK) { snescmd_writebyte(3, HX_B_STAGE); R.seq = seq; goto streams; }
                break;
            }
            case HX_OP_FMVBG: {
                struct hx_fmv_run *F = &hx_fmv_bg;
                F->a_used = HX_FMVBG + 0; F->a_stop = HX_FMVBG + 2; F->a_sub = HX_FMVBG + 3;
                F->a_aseq = HX_FMVBG + 4; F->a_aoff = HX_FMVBG + 8; F->a_done = HX_FMVBG + 12;
                status = hx_fmv_open(F);
                snescmd_writebyte(status == HX_ST_OK ? 1 : (0x80 | status), HX_FMVBG + 15);
                break;
            }
            case HX_OP_RELEASE: status = HX_ST_OK; break;
            case HX_OP_HOLD: {
                uint32_t ms = hx_rd24(HX_B_LEN);
                if (ms > 10000) ms = 10000;
                extra = MS_PASSES(ms);
                status = HX_ST_OK;
                break;
            }
            case HX_OP_OPEN: case HX_OP_READ: case HX_OP_WRITE: case HX_OP_CLOSE:
                status = hx_op_file(op);
                break;
            case HX_OP_SDLOCK:  status = hx_op_sdlock(); break;
            case HX_OP_CORE:
                status = hx_op_core(&kind);
                if (status == HX_ST_OK) extra = MS_PASSES(500);   /* fpga_pgm: ~500 ms measured (SW1) */
                break;
            default: status = HX_ST_BADOP; break;
            }
            if (kind >= 0) {                     /* everything in the FPGA starts over, then the reply */
                core_fpga_configured(kind);
                snescmd_writeshort(500, HX_CMD_BLOCK + 6);
                hx_seq_valid = 0;
                if (!(E.flags & HX422EMU_F_LOOSE)) E.psram_seized_until = 0;
            }
            schedule_reply(status, seq, by_seq, (E.flags & HX422EMU_F_INSTANT) ? 0 : extra);
        }
    }
streams:
    hx_stream_service();
    hx_fmv_bg_service();

    if (E.passes >= clock_next) {
        clock_publish();
        clock_next = E.passes + HX422EMU_RATE;
    }
}

/* hx422_game_start: a new ROM on this core */
void arm_power(void) {
    if (hx_fmv_bg.active) hx_fmv_close(&hx_fmv_bg);
    if (hx_fmv_fg.active) hx_fmv_close(&hx_fmv_fg);
    for (int ln = 0; ln < HX_LANES; ln++) {
        if (hx_lane[ln].open) f_close(&hx_lane[ln].fil);
        memset(&hx_lane[ln], 0, sizeof hx_lane[ln]);
    }
    hx_close_all();
    hx_sd_unlocked = 0;
    hx_seq_valid = 0;
    memset(&R, 0, sizeof R);
    clock_base = time(NULL);
    clock_next = 0;
}

void arm_shutdown(void) {
    arm_power();
}

void arm_status(char *buf, int n) {
    struct hx_fmv_run *F = hx_fmv_fg.active ? &hx_fmv_fg : hx_fmv_bg.active ? &hx_fmv_bg : NULL;
    if (F) snprintf(buf, n, "fmv %u/%u written, %u used", F->written, F->total, F->last_used);
    else snprintf(buf, n, "no fmv");
}
