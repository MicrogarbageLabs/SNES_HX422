/* ============================================================
 *  core.c -- the HX-422 lean core (rev 0.60) as the SNES sees it: the bus
 *  decode of main.v, the signature, the command block, the system block
 *  (hx_sys.v), the window (hx_win.v), the multiplier (hx_mul.v), the mover
 *  (hx_mover.v), the second bus's register page (hx_sram2.v) and the
 *  stream port (hx_fstream.v). The mixer is mixer.c, the ARM arm.c.
 *
 *  Each device follows its RTL's header and read mux; where the shipping
 *  core (BRINGUP = 0) reads a register as 0, so does this, unless the host
 *  asks for HX422EMU_F_BRINGUP.
 *
 *  Not modelled: the actor engine and the mode 7 unit (the 2D side; the
 *  table at $3400 is plain RAM, their registers read 0, $3CC0 reads $80,
 *  "not built in"), cycle timing inside a pass.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "hx_emu.h"

HxEmu E;

#define ARM_EVERY   16               /* passes between firmware loop passes: 0.34 ms */
#define MOVER_BPS   13170000u        /* the mover's measured rate under load (rev 0.38) */

/* HX422_TRACE=<file>: every log line, and the first bus accesses and ticks,
 * to that file, flushed at once (for a host that dies or hangs) */
static FILE *trace_f;
static int trace_n;

/* HX422_WAV=<file>: the DAC's output, every frame, as a 46,875 Hz WAV */
static FILE *wav_f;
static uint32_t wav_frames;
static void wav_header(void);

void hx_log(const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (trace_f) { fprintf(trace_f, "[%llu] %s\n", (unsigned long long)E.passes, buf); fflush(trace_f); }
    if (E.log) E.log(buf);
    else { fprintf(stderr, "hx422: %s\n", buf); fflush(stderr); }
}

#define TRACE(...) do { if (trace_f && trace_n < 400) { trace_n++; hx_log(__VA_ARGS__); } } while (0)

uint64_t hx_us(void) { return E.passes * PASS_US_NUM / PASS_US_DEN; }

static int bringup(void) { return (E.flags & HX422EMU_F_BRINGUP) != 0; }

/* ---- the stream port ----------------------------------------------------- */
static void fs_fill(void) {
    while (E.fs_level < sizeof E.fs_fifo - 1) {
        if (!E.fs_in_rec) {
            if (E.fs_started == E.fs_grant || !E.fs_len) return;
            E.fs_rec = E.fs_next;
            E.fs_pos = 0;
            E.fs_in_rec = 1;
            E.fs_started++;
            E.fs_next = (E.fs_next + E.fs_stride >= E.fs_end) ? E.fs_base : E.fs_next + E.fs_stride;
            E.fs_next &= 0x7FFFF;
        }
        E.fs_fifo[(E.fs_rd + E.fs_level) & 2047] = mx_sram()[(E.fs_rec + E.fs_pos) & 0x7FFFF];
        E.fs_level++;
        if (++E.fs_pos >= E.fs_len) E.fs_in_rec = 0;
    }
}

static uint8_t fs_pop(void) {
    uint8_t b;
    fs_fill();
    if (!E.fs_level) {
        E.fs_under = 1;
        if (E.fs_unders != 0xFFFF) E.fs_unders++;
        return 0;
    }
    b = E.fs_fifo[E.fs_rd];
    E.fs_rd = (E.fs_rd + 1) & 2047;
    E.fs_level--;
    E.fs_pops++;
    if (E.fs_level < E.fs_low) E.fs_low = E.fs_level;
    fs_fill();
    return b;
}

static void fs_reset(void) {
    E.fs_base = E.fs_end = E.fs_next = E.fs_seek_lat = 0;
    E.fs_stride = E.fs_len = 0;
    E.fs_grant = E.fs_started = 0;
    E.fs_in_rec = 0;
    E.fs_rd = E.fs_level = 0;
    E.fs_low = 2048;
    E.fs_under = 0;
    E.fs_unders = 0;
    E.fs_pops = 0;
}

static uint8_t fs_reg_read(int r) {
    uint32_t lvl = E.fs_level;
    if (r == 0x0E) return (uint8_t)((E.fs_in_rec ? 4 : 0) | (E.fs_under ? 1 : 0));
    if (r == 0x14) return (uint8_t)E.fs_unders;
    if (r == 0x15) return (uint8_t)(E.fs_unders >> 8);
    if (!bringup()) return 0;
    switch (r) {
    case 0x00: return (uint8_t)E.fs_base;  case 0x01: return (uint8_t)(E.fs_base >> 8);
    case 0x02: return (uint8_t)(E.fs_base >> 16);
    case 0x03: return (uint8_t)E.fs_end;   case 0x04: return (uint8_t)(E.fs_end >> 8);
    case 0x05: return (uint8_t)(E.fs_end >> 16);
    case 0x06: return (uint8_t)E.fs_stride; case 0x07: return (uint8_t)(E.fs_stride >> 8);
    case 0x08: return (uint8_t)E.fs_len;   case 0x09: return (uint8_t)(E.fs_len >> 8);
    case 0x0A: return (uint8_t)E.fs_seek_lat; case 0x0B: return (uint8_t)(E.fs_seek_lat >> 8);
    case 0x0C: return (uint8_t)(E.fs_seek_lat >> 16);
    case 0x0D: return E.fs_started;
    case 0x0F: return (uint8_t)(lvl / 8 > 255 ? 255 : lvl / 8);
    case 0x10: return (uint8_t)lvl;        case 0x11: return (uint8_t)(lvl >> 8);
    case 0x12: return (uint8_t)E.fs_low;   case 0x13: return (uint8_t)(E.fs_low >> 8);
    case 0x16: return (uint8_t)E.fs_pops;  case 0x17: return (uint8_t)(E.fs_pops >> 8);
    case 0x18: return (uint8_t)(E.fs_pops >> 16);
    default: return 0;
    }
}

static void fs_reg_write(int r, uint8_t d) {
    switch (r) {
    case 0x0: E.fs_base = (E.fs_base & 0x7FF00) | d; break;
    case 0x1: E.fs_base = (E.fs_base & 0x700FF) | ((uint32_t)d << 8); break;
    case 0x2: E.fs_base = (E.fs_base & 0x0FFFF) | ((uint32_t)(d & 7) << 16); break;
    case 0x3: E.fs_end = (E.fs_end & 0x7FF00) | d; break;
    case 0x4: E.fs_end = (E.fs_end & 0x700FF) | ((uint32_t)d << 8); break;
    case 0x5: E.fs_end = (E.fs_end & 0x0FFFF) | ((uint32_t)(d & 7) << 16); break;
    case 0x6: E.fs_stride = (uint16_t)((E.fs_stride & 0xFF00) | d); break;
    case 0x7: E.fs_stride = (uint16_t)((E.fs_stride & 0x00FF) | (d << 8)); break;
    case 0x8: E.fs_len = (uint16_t)((E.fs_len & 0xFF00) | d); break;
    case 0x9: E.fs_len = (uint16_t)((E.fs_len & 0x00FF) | (d << 8)); break;
    case 0xA: E.fs_seek_lat = (E.fs_seek_lat & 0x7FF00) | d; break;
    case 0xB: E.fs_seek_lat = (E.fs_seek_lat & 0x700FF) | ((uint32_t)d << 8); break;
    case 0xC:                                     /* the seek: empty, start over there */
        E.fs_seek_lat = (E.fs_seek_lat & 0x0FFFF) | ((uint32_t)(d & 7) << 16);
        E.fs_next = E.fs_seek_lat;
        E.fs_rd = E.fs_level = 0;
        E.fs_in_rec = 0;
        E.fs_started = 0;
        break;
    case 0xD: E.fs_grant = d; break;
    case 0xE:
        if (d & 1) { E.fs_under = 0; E.fs_unders = 0; E.fs_low = E.fs_level; }
        break;
    default: break;
    }
}

/* ---- the mover --------------------------------------------------------- */
static void mover_start(void) {
    uint32_t len = E.mv_len & 0xFFFE, src = E.mv_src & 0xFFFFFE, i;
    uint8_t *sr = mx_sram();
    uint64_t dur;
    if (E.passes < E.mv_until) return;           /* busy: ignored */
    if (!len) return;
    mx_sync();
    for (i = 0; i < len; i++) sr[(E.mv_dst + i) & 0x7FFFF] = E.psram[(src + i) & (PSRAM_SIZE - 1)];
    dur = ((uint64_t)len * HX422EMU_RATE + MOVER_BPS - 1) / MOVER_BPS;
    E.mv_until = E.passes + (dur ? dur : 1);
    if (!(E.flags & HX422EMU_F_LOOSE) && E.psram_seized_until < E.mv_until)
        E.psram_seized_until = E.mv_until;      /* the mover owns PSRAM while it runs */
}

/* ---- the second bus's checksum (bring-up) ---------------------------------- */
static void checksum_run(void) {
    uint32_t i, s1 = 0, s2 = 0;
    uint8_t *sr = mx_sram();
    if (!bringup()) return;
    mx_sync();
    for (i = 0; i < E.ck_len; i++) {
        s1 = (s1 + sr[(E.ck_start + i) & 0x7FFFF]) & 0xFFFF;
        s2 = (s2 + s1) & 0xFFFF;
    }
    E.ck_s1 = s1; E.ck_s2 = s2;
}

/* ---- the register page, $3C00-$3CFF ------------------------------------------ */
static int page_read(int a, uint8_t *d) {      /* a = the low byte */
    uint64_t t;
    if (a < 0x10) {                              /* the system block */
        switch (a) {
        case 0x0: *d = (uint8_t)E.armed; return 1;
        case 0x1: *d = (uint8_t)E.armed_at_reset; return 1;
        default:
            if (a >= 8 && a <= 0xD) { t = E.tick_snap; *d = (uint8_t)(t >> (8 * (a - 8))); }
            else *d = 0;
            return 1;
        }
    }
    if (a < 0x20) {                              /* the mover */
        switch (a) {
        case 0x10: *d = (uint8_t)E.mv_src; break;
        case 0x11: *d = (uint8_t)(E.mv_src >> 8); break;
        case 0x12: *d = (uint8_t)(E.mv_src >> 16); break;
        case 0x13: *d = (uint8_t)E.mv_dst; break;
        case 0x14: *d = (uint8_t)(E.mv_dst >> 8); break;
        case 0x15: *d = (uint8_t)(E.mv_dst >> 16); break;
        case 0x16: *d = (uint8_t)E.mv_len; break;
        case 0x17: *d = (uint8_t)(E.mv_len >> 8); break;
        case 0x18: *d = E.passes < E.mv_until ? 1 : 0; break;
        default:   *d = 0; break;                /* the instruments: bring-up only, and not modelled */
        }
        return 1;
    }
    if (a < 0x30) {                              /* the actor engine (2D), or the 3D core's page */
        if (E.core == CORE_3D) return r3d_read(0x3C00 + a, d);
        *d = 0; return 1;
    }
    if (a < 0x40) {                              /* the multiplier */
        uint32_t pu = (uint32_t)E.mul_a * E.mul_b;
        int32_t ps = (int32_t)(int16_t)E.mul_a * (int16_t)E.mul_b;
        switch (a & 15) {
        case 0x0: *d = (uint8_t)E.mul_a; break;
        case 0x1: *d = (uint8_t)(E.mul_a >> 8); break;
        case 0x2: *d = (uint8_t)E.mul_b; break;
        case 0x3: *d = (uint8_t)(E.mul_b >> 8); break;
        case 0x4: case 0x5: case 0x6: case 0x7: *d = (uint8_t)(pu >> (8 * ((a & 15) - 4))); break;
        case 0x8: case 0x9: case 0xA: case 0xB: *d = (uint8_t)((uint32_t)ps >> (8 * ((a & 15) - 8))); break;
        default:  *d = 0; break;
        }
        return 1;
    }
    if (a < 0x60) { *d = fs_reg_read(a - 0x40); return 1; }
    if (a < 0x70) { *d = mx_read((uint16_t)(0x3C00 + a)); return 1; }
    if (a < 0x80) {                              /* the second bus's page */
        switch (a & 15) {
        case 0x2: *d = E.sr2_len; break;
        case 0x3: *d = bringup() ? 1 : 0; break;
        default:  *d = 0; break;                 /* the self-test: bring-up, not modelled */
        }
        return 1;
    }
    if (a < 0x90) { *d = 0; return 1; }          /* SD instruments */
    if (a < 0xB0) { *d = mx_read((uint16_t)(0x3C00 + a)); return 1; }
    if (a < 0xC0) {                              /* the checksum */
        if (!bringup()) { *d = 0; return 1; }
        switch (a & 15) {
        case 0x0: *d = (uint8_t)E.ck_start; break; case 0x1: *d = (uint8_t)(E.ck_start >> 8); break;
        case 0x2: *d = (uint8_t)(E.ck_start >> 16); break;
        case 0x3: *d = (uint8_t)E.ck_len; break;   case 0x4: *d = (uint8_t)(E.ck_len >> 8); break;
        case 0x5: *d = (uint8_t)(E.ck_len >> 16); break;
        case 0x8: *d = (uint8_t)E.ck_s1; break;    case 0x9: *d = (uint8_t)(E.ck_s1 >> 8); break;
        case 0xA: *d = (uint8_t)E.ck_s2; break;    case 0xB: *d = (uint8_t)(E.ck_s2 >> 8); break;
        default:  *d = 0; break;
        }
        return 1;
    }
    if (a == 0xC0) { *d = 0x80; return 1; }      /* the mode 7 unit: not built in */
    if (a == 0xD0) { *d = E.win_top; return 1; }
    if (a >= 0xE0 && a < 0xF0) { *d = mx_read((uint16_t)(0x3C00 + a)); return 1; }
    if (a >= 0xF0 && E.core == CORE_3D) return r3d_read(0x3C00 + a, d);   /* the 3D page's upper half (r3d.c) */
    return 0;                                    /* nothing drives the rest */
}

static void page_write(int a, uint8_t d) {
    if (a == 0x00) {
        E.armed = d & 1;
        if (d & 1) E.armed_at_reset = 0;
        return;
    }
    if (a < 0x10) return;
    if (a < 0x20) {
        switch (a) {
        case 0x10: E.mv_src = (E.mv_src & 0xFFFF00) | d; break;
        case 0x11: E.mv_src = (E.mv_src & 0xFF00FF) | ((uint32_t)d << 8); break;
        case 0x12: E.mv_src = (E.mv_src & 0x00FFFF) | ((uint32_t)d << 16); break;
        case 0x13: E.mv_dst = (E.mv_dst & 0x7FF00) | d; break;
        case 0x14: E.mv_dst = (E.mv_dst & 0x700FF) | ((uint32_t)d << 8); break;
        case 0x15: E.mv_dst = (E.mv_dst & 0x0FFFF) | ((uint32_t)(d & 7) << 16); break;
        case 0x16: E.mv_len = (E.mv_len & 0xFF00) | d; break;
        case 0x17: E.mv_len = (E.mv_len & 0x00FF) | ((uint32_t)d << 8); break;
        case 0x18: if (d & 1) mover_start(); break;
        default: break;
        }
        return;
    }
    if (a < 0x30) { if (E.core == CORE_3D) r3d_write(0x3C00 + a, d); return; }
    if (a < 0x40) {
        switch (a & 15) {
        case 0x0: E.mul_a = (uint16_t)((E.mul_a & 0xFF00) | d); break;
        case 0x1: E.mul_a = (uint16_t)((E.mul_a & 0x00FF) | (d << 8)); break;
        case 0x2: E.mul_b = (uint16_t)((E.mul_b & 0xFF00) | d); break;
        case 0x3: E.mul_b = (uint16_t)((E.mul_b & 0x00FF) | (d << 8)); break;
        default: break;
        }
        return;
    }
    if (a < 0x60) { fs_reg_write(a - 0x40, d); return; }
    if (a < 0x70) { mx_write((uint16_t)(0x3C00 + a), d); return; }
    if (a < 0x80) {
        if ((a & 15) == 2) E.sr2_len = (uint8_t)((d & 15) < 3 ? 3 : (d & 15));
        return;
    }
    if (a < 0x90) return;
    if (a < 0xB0) { mx_write((uint16_t)(0x3C00 + a), d); return; }
    if (a < 0xC0) {
        switch (a & 15) {
        case 0x0: E.ck_start = (E.ck_start & 0x7FF00) | d; break;
        case 0x1: E.ck_start = (E.ck_start & 0x700FF) | ((uint32_t)d << 8); break;
        case 0x2: E.ck_start = (E.ck_start & 0x0FFFF) | ((uint32_t)(d & 7) << 16); break;
        case 0x3: E.ck_len = (E.ck_len & 0xFFFF00) | d; break;
        case 0x4: E.ck_len = (E.ck_len & 0xFF00FF) | ((uint32_t)d << 8); break;
        case 0x5: E.ck_len = (E.ck_len & 0x00FFFF) | ((uint32_t)d << 16); break;
        case 0x6: if (d & 1) checksum_run(); break;
        default: break;
        }
        return;
    }
    if (a == 0xD0) { E.win_top = (d & 4) ? (d & 7) : 1; return; }
    if (a >= 0xD1 && a <= 0xD6 && E.core == CORE_3D) { r3d_cmd_write(a, d); return; }   /* the 3D command block */
    if (a >= 0xE0 && a < 0xF0) { mx_write((uint16_t)(0x3C00 + a), d); return; }
    if (a >= 0xF0 && E.core == CORE_3D) r3d_write(0x3C00 + a, d);
}

/* ---- PSRAM: P = {0, ~A23 & A22, A[21:0]}, the window over $E0-$FF ------------- */
static int psram_addr(uint32_t addr, uint32_t *p) {
    uint32_t bank = addr >> 16, off = addr & 0xFFFF;
    int sys = !(addr & 0x400000);
    if (sys && off < 0x8000) return 0;           /* $00-$3F/$80-$BF:0000-7FFF: not ROMSEL */
    if (bank == 0x7E || bank == 0x7F) return 0;  /* WRAM */
    if ((addr & 0xE00000) == 0xE00000) *p = ((uint32_t)E.win_top << 21) | (addr & 0x1FFFFF);
    else *p = (((~addr >> 23) & (addr >> 22) & 1) << 22) | (addr & 0x3FFFFF);
    return 1;
}

static int psram_writable(uint32_t addr) {
    return ((~addr >> 23) & (addr >> 22) & 1) || (addr & 0x380000);
}

/* ---- the bus ----------------------------------------------------------------- */
static int bus_read(uint32_t addr, uint8_t *d, int side) {
    uint32_t off = addr & 0xFFFF, p;
    int sys = !(addr & 0x400000);
    addr &= 0xFFFFFF;

    if (sys && off >= 0x2800 && off < 0x4000) {
        if (off < 0x2808) {
            static const uint8_t sig[8] = { 'H', 'X', '4', '2', '2', REV_MAJOR, REV_MINOR, 0xA5 };
            *d = sig[off & 7];
            return 1;
        }
        if (off >= 0x2A00 && off < 0x3000) {
            if (E.core == CORE_3D && r3d_mbox_read(off, d)) return 1;   /* the core answers the player's mailbox */
            *d = E.cmd[off & 0x3FF];
            return 1;
        }
        if (off < 0x2810 && E.core == CORE_3D) {             /* the 3D core's mark (main.v ID3): '3' 'D', its interface 0.1 */
            static const uint8_t id[8] = { '3', 'D', 0, 1, 0, 0, 0, 0 };
            *d = id[off & 7];
            return 1;
        }
        if (off < 0x2A00) return 0;
        if (off < 0x3400) { *d = E.isr[off & 0x3FF]; return 1; }
        if (off < 0x3C00) {
            if (E.core == CORE_3D) return r3d_read(off, d);
            *d = E.table[off - 0x3400];
            return 1;
        }
        if (off < 0x3D00) {
            if (side && off == 0x3C08) E.tick_snap = hx_us();
            return page_read(off & 0xFF, d);
        }
        return 0;
    }
    if (sys && off >= 0x6000 && off < 0x8000 && ((addr >> 16) & 0x3F) >= 0x30) {
        uint32_t b = (addr >> 16) & 0x3F;
        if (b == 0x33) {                         /* the stream port: every read pops */
            if (!side) { *d = E.fs_level ? E.fs_fifo[E.fs_rd] : 0; return 1; }
            *d = fs_pop();
            return 1;
        }
        if (E.core == CORE_3D) return r3d_read(addr, d);
        if (b == 0x32) { *d = 0; return 1; }     /* the actor engine's images: not modelled */
        return 0;
    }

    /* PSRAM, and the vector intercept in front of it */
    if (addr >= 0x00FFE0 && addr <= 0x00FFFF) {
        if (side && (addr == 0x00FFFC)) {        /* the RESET fetch disarms */
            if (E.armed) E.armed_at_reset = 1;
            E.armed = 0;
        }
        if (E.armed && addr != 0x00FFFC && addr != 0x00FFFD) {
            *d = E.isr[0x3E0 + (addr & 0x1F)];
            return 1;
        }
    }
    if (!psram_addr(addr, &p)) return 0;
    if (side && E.passes < E.psram_seized_until) {
        if (!E.seize_warned) {
            hx_log("WARNING: the 65816 read PSRAM ($%06X) while the bus was released: garbage on the cart", addr);
            E.seize_warned = 1;
        }
        *d = (uint8_t)(0x55 ^ (p * 167) ^ (uint8_t)E.passes);
        return 1;
    }
    *d = E.psram[p];
    return 1;
}

HX422EMU_API int hx422emu_read(uint32_t addr, uint8_t *data) {
    int r = bus_read(addr, data, 1);
    TRACE("read %06X -> %d %02X", addr, r, *data);
    return r;
}
HX422EMU_API int hx422emu_peek(uint32_t addr, uint8_t *data) { return bus_read(addr, data, 0); }

HX422EMU_API void hx422emu_write(uint32_t addr, uint8_t d) {
    uint32_t off = addr & 0xFFFF, p;
    int sys = !(addr & 0x400000);
    addr &= 0xFFFFFF;
    TRACE("write %06X <- %02X", addr, d);

    if (sys && off >= 0x2800 && off < 0x4000) {
        if (off >= 0x2A00 && off < 0x3000) {
            E.cmd[off & 0x3FF] = d;
            if (E.core == CORE_3D) r3d_mbox_write(off, d);   /* the player's count, which the core watches */
            return;
        }
        if (off >= 0x3000 && off < 0x3400) { E.isr[off & 0x3FF] = d; return; }
        if (off >= 0x3400 && off < 0x3C00) {
            if (E.core == CORE_3D) { r3d_write(off, d); return; }
            E.table[off - 0x3400] = d;
            return;
        }
        if (off >= 0x3C00 && off < 0x3D00) page_write(off & 0xFF, d);
        return;
    }
    if (sys && off >= 0x6000 && off < 0x8000 && ((addr >> 16) & 0x3F) >= 0x30) {
        if (E.core == CORE_3D) r3d_write(addr, d);
        return;
    }
    if (!psram_addr(addr, &p)) return;
    if (!psram_writable(addr)) return;           /* the code region: read-only to the SNES */
    if (E.passes < E.psram_seized_until) return; /* the mover owns the bus: dropped */
    E.psram[p] = d;
}

/* ---- the FPGA configured (power-on, or op 20) --------------------------------- */
void core_fpga_configured(int core) {
    E.core = core;
    memset(E.cmd, 0, sizeof E.cmd);
    memset(E.isr, 0, sizeof E.isr);
    memset(E.table, 0, sizeof E.table);
    E.armed = 0;
    E.armed_at_reset = 0;
    E.win_top = 1;
    E.mul_a = E.mul_b = 0;
    E.mv_src = E.mv_dst = E.mv_len = 0;
    E.mv_until = 0;
    E.sr2_len = 7;
    E.ck_start = E.ck_len = E.ck_s1 = E.ck_s2 = 0;
    fs_reset();
    mx_power();
    r3d_power();
}

/* ---- the API -------------------------------------------------------------------- */
static uint8_t *rom_copy;
static uint32_t rom_copy_size;

HX422EMU_API uint32_t hx422emu_abi(void) { return HX422EMU_ABI; }

HX422EMU_API int hx422emu_init(const Hx422Config *cfg) {
    const char *s;
    size_t n;
    if (!cfg || (cfg->abi >> 16) != HX422EMU_ABI_MAJOR) return -1;
    memset(&E, 0, sizeof E);
    if (getenv("HX422_TRACE") && !trace_f) trace_f = fopen(getenv("HX422_TRACE"), "w");
    trace_n = 0;
    if (getenv("HX422_WAV") && !wav_f && (wav_f = fopen(getenv("HX422_WAV"), "wb"))) { wav_frames = 0; wav_header(); }
    E.flags = cfg->flags;
    E.log = cfg->log;
    s = cfg->rom_path ? cfg->rom_path : "";
    n = strlen(s);
    while (n && s[n - 1] != '/' && s[n - 1] != '\\') n--;
    if (n >= sizeof E.rom_dir) return -2;
    memcpy(E.rom_dir, s, n);
    E.rom_dir[n] = 0;
    for (char *c = E.rom_dir; *c; c++) if (*c == '\\') *c = '/';
    snprintf(E.card_root, sizeof E.card_root, "%s", cfg->card_root ? cfg->card_root : E.rom_dir);
    E.psram = (uint8_t *)calloc(PSRAM_SIZE, 1);
    if (!E.psram) return -3;
    rom_copy_size = cfg->rom_size > PSRAM_SIZE ? PSRAM_SIZE : cfg->rom_size;
    rom_copy = (uint8_t *)malloc(rom_copy_size ? rom_copy_size : 1);
    if (!rom_copy) return -3;
    if (rom_copy_size) memcpy(rom_copy, cfg->rom, rom_copy_size);
    if (mx_init(!(E.flags & HX422EMU_F_NOTHREAD))) return -4;
    hx_log("HX-422 emulator, core %d.%02d, game folder %s%s%s", REV_MAJOR, REV_MINOR, E.rom_dir,
           (E.flags & HX422EMU_F_BRINGUP) ? ", bring-up build" : "",
           (E.flags & HX422EMU_F_NOTHREAD) ? ", mixer on the emulator's thread" : "");
    hx422emu_power();
    return 0;
}

HX422EMU_API void hx422emu_shutdown(void) {
    if (wav_f) { wav_header(); fclose(wav_f); wav_f = NULL; }
    r3d_shutdown();                       /* the render thread first: it must not run once the DLL is unloaded */
    arm_shutdown();
    mx_shutdown();
    free(E.psram); E.psram = NULL;
    free(rom_copy); rom_copy = NULL;
}

/* Power: the menu loads the game into PSRAM, the FPGA gets its core, the
 * firmware starts the game (hx422_game_start). PSRAM past the image is
 * whatever it held; on a fresh power-on, zeroes. */
HX422EMU_API void hx422emu_power(void) {
    if (!E.psram) return;
    E.passes = 0;
    E.psram_seized_until = 0;
    memset(E.psram, 0, PSRAM_SIZE);
    memcpy(E.psram, rom_copy, rom_copy_size);
    memset(mx_sram(), 0, SRAM2_SIZE);
    core_fpga_configured(CORE_2D);
    arm_power();
}

/* The RESET button: the CPU restarts (its RESET fetch disarms the intercept,
 * in bus_read); the FPGA and the firmware carry on. */
HX422EMU_API void hx422emu_reset(void) {
    E.psram_seized_until = 0;
}

static void wav_header(void) {
    uint32_t bytes = wav_frames * 4, rate = HX422EMU_RATE;
    uint8_t h[44] = { 'R','I','F','F', 0,0,0,0, 'W','A','V','E', 'f','m','t',' ', 16,0,0,0, 1,0, 2,0,
                      0,0,0,0, 0,0,0,0, 4,0, 16,0, 'd','a','t','a', 0,0,0,0 };
    uint32_t v[4] = { 36 + bytes, rate, rate * 4, bytes };
    int at[4] = { 4, 24, 28, 40 };
    for (int k = 0; k < 4; k++) for (int b = 0; b < 4; b++) h[at[k] + b] = (uint8_t)(v[k] >> (8 * b));
    fseek(wav_f, 0, SEEK_SET);
    fwrite(h, 1, 44, wav_f);
    fseek(wav_f, 0, SEEK_END);
}

HX422EMU_API void hx422emu_tick(int16_t *l, int16_t *r) {
    if (E.passes < 3 || E.passes == 1000 || E.passes == 100000) TRACE("tick %llu", (unsigned long long)E.passes);
    E.passes++;
    mx_advance(l, r);
    if (wav_f) {
        uint8_t fr[4] = { (uint8_t)*l, (uint8_t)(*l >> 8), (uint8_t)*r, (uint8_t)(*r >> 8) };
        fwrite(fr, 1, 4, wav_f);
        if (!(++wav_frames % HX422EMU_RATE)) wav_header();   /* a valid file every second */
    }
    if (!(E.passes % ARM_EVERY)) arm_service();
    if (E.core == CORE_3D) r3d_tick();
}

HX422EMU_API const char *hx422emu_status(void) {
    static char buf[320];
    static uint64_t last_ms, last_passes;
    char mx[160], arm[80], r3[80];
    uint64_t now = GetTickCount64();
    double speed = 0;
    if (last_ms && now > last_ms)
        speed = (double)(E.passes - last_passes) / HX422EMU_RATE / ((now - last_ms) / 1000.0);
    last_ms = now;
    last_passes = E.passes;
    mx_status(mx, sizeof mx);
    arm_status(arm, sizeof arm);
    r3d_status(r3, sizeof r3);
    snprintf(buf, sizeof buf, "HX-422 %s core | %.2fx real time | %s | %s | %s | %.1f s", E.core == CORE_3D ? "3D" : "2D",
             speed, mx, arm, r3, (double)E.passes / HX422EMU_RATE);
    return buf;
}
