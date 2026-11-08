/* ============================================================
 *  mixer.c -- hx_mix (rev 0.60) for the emulator: the voices, streams,
 *  sound handles, envelopes, steering, echo and reverb are ref/mix_ref.c
 *  itself, included below, so the emulator's mixer is the specification
 *  the RTL is co-simulated against, bit for bit. This file adds the
 *  65816's register pages as hx_mix.v decodes them, and a worker thread.
 *
 *  Threads (John, 2026-11-08: the audio must not choke the emulator's
 *  loop, as it did in the FMV work). The worker owns the mixer's state and
 *  runs passes up to the frontier, the pass the emulator has reached. The
 *  emulator thread never mixes: it moves the frontier on (mx_advance) and
 *  takes the frame HX422EMU_LATENCY passes back, which the worker finished
 *  long ago. Anything that reads or changes the mixer's state (a register,
 *  the ARM's lane positions) first waits for the worker to reach the
 *  frontier (mx_sync), so it sees exactly the state the hardware would at
 *  that pass. Then the worker is idle until the frontier moves again, and
 *  the change is safe. The worker spins a little after catching up, so a
 *  burst of register writes doesn't wait on a wake-up each time.
 *
 *  The second bus is mix_ref's array. The emulator thread writes it
 *  without a sync (stream refills, LOAD2, the mover, the FMV ring): the
 *  ARM only refills ring slots the mixer has already read, by a read
 *  position it got through a sync, as on the cart.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#define MIX_REF_LIB
#include "../fpga/hx422_lean/ref/mix_ref.c"

#include <stdatomic.h>
#include <windows.h>
#include "hx_emu.h"

#define RING 8192                    /* output frames kept: > LATENCY, a power of two */

static int threaded;
static HANDLE worker_h, wake_ev;
static atomic_int running, sleeping;
static _Atomic uint64_t frontier, done;
static int16_t outl[RING], outr[RING];

/* the 65816's side of the registers (hx_mix.v) */
static uint8_t r_va, d0, d1, d2, m_lat_on, m_lat_off, vh_sel;
static int m_en;
static uint32_t wlat[2];

/* one pass, on whichever thread mixes */
static void run_pass(uint64_t n) {
    int16_t l, r;
    pass(&l, &r);
    if (!m_en) l = r = 0;            /* the DAC stage starts on the enable */
    outl[n & (RING - 1)] = l;
    outr[n & (RING - 1)] = r;
}

static DWORD WINAPI worker(LPVOID arg) {
    (void)arg;
    while (atomic_load(&running)) {
        uint64_t f = atomic_load(&frontier), d = atomic_load(&done);
        if (d < f) {
            while (d < f) { run_pass(d); d++; atomic_store(&done, d); }
            continue;
        }
        /* caught up: spin a while for the next pass, then sleep */
        int spins;
        for (spins = 0; spins < 20000 && atomic_load(&frontier) == f && atomic_load(&running); spins++)
            YieldProcessor();
        if (atomic_load(&frontier) != f) continue;
        atomic_store(&sleeping, 1);
        if (atomic_load(&frontier) == f) WaitForSingleObject(wake_ev, 2);
        atomic_store(&sleeping, 0);
    }
    return 0;
}

static void wake(void) {
    if (threaded && atomic_load(&sleeping)) SetEvent(wake_ev);
}

void mx_sync(void) {
    uint64_t f = atomic_load(&frontier);
    unsigned spins = 0;
    if (!threaded) return;
    while (atomic_load(&done) != f) {
        wake();
        if (++spins > 64) SwitchToThread(); else YieldProcessor();
    }
}

int mx_init(int thr) {
    make_rom();
    make_exp();
    threaded = thr;
    atomic_store(&frontier, 0);
    atomic_store(&done, 0);
    if (!threaded) return 0;
    wake_ev = CreateEventA(NULL, FALSE, FALSE, NULL);
    atomic_store(&running, 1);
    worker_h = CreateThread(NULL, 0, worker, NULL, 0, NULL);
    if (!worker_h) return -1;
    SetThreadPriority(worker_h, THREAD_PRIORITY_ABOVE_NORMAL);
    return 0;
}

void mx_shutdown(void) {
    if (!threaded || !worker_h) return;
    atomic_store(&running, 0);
    SetEvent(wake_ev);
    WaitForSingleObject(worker_h, INFINITE);
    CloseHandle(worker_h); worker_h = NULL;
    CloseHandle(wake_ev);
}

uint8_t *mx_sram(void) { return sram; }

/* The FPGA configured: every register and every voice back to its reset
 * value. The SRAM is a chip of its own and keeps its contents. */
void mx_power(void) {
    mx_sync();
    memset(cfg, 0, sizeof cfg);
    active = pend_on = pend_off = 0;
    memset(lane_wr, 0, sizeof lane_wr); memset(lane_rd, 0, sizeof lane_rd);
    memset(lane_wlat, 0, sizeof lane_wlat); memset(lane_under, 0, sizeof lane_under);
    memset(htab, 0, sizeof htab);
    memset(vhand, 0, sizeof vhand); tg_last = 0xFF; vhand_ok = 0;
    dropped = tg_volo_on = tg_pano_on = tg_pito_on = tg_h = tg_w = 0;
    tg_volo = tg_pito = 0; memset(tg_lat, 0, sizeof tg_lat); tg_pano = 0;
    master = 0; master_tgt = 256;
    envv = venv = relq = 0; npass = 0;
    memset(fxp, 0, sizeof fxp); fx_n = 0; memset(fx_lat, 0, sizeof fx_lat);
    tg_sendo = 0; tg_sendo_on = 0;
    st_vol = st_rat = 0; st_h = st_pan = 0; st_last = 0;
    epos = efill = 0; memset(ehl, 0, sizeof ehl); memset(ehr, 0, sizeof ehr);
    rptr[0] = rptr[1] = 0; rfill = 0; memset(rcf, 0, sizeof rcf);
    rwet[0] = rwet[1] = 0; rprev = 0; rphase = 0;
    r_va = d0 = d1 = d2 = m_lat_on = m_lat_off = vh_sel = 0;
    m_en = 0;
    wlat[0] = wlat[1] = 0;
}

void mx_advance(int16_t *l, int16_t *r) {
    uint64_t f = atomic_load(&frontier) + 1, want;
    atomic_store(&frontier, f);
    if (!threaded) run_pass(f - 1), atomic_store(&done, f);
    else if (!(f & 31)) wake();
    if (f <= HX422EMU_LATENCY) { *l = *r = 0; return; }
    want = f - HX422EMU_LATENCY;     /* frame want - 1 is done once done >= want */
    if (threaded) {
        unsigned spins = 0;
        while (atomic_load(&done) < want) {
            wake();
            if (++spins > 64) SwitchToThread(); else YieldProcessor();
        }
    }
    *l = outl[(want - 1) & (RING - 1)];
    *r = outr[(want - 1) & (RING - 1)];
}

uint32_t mx_lane_rd(int lane) {
    mx_sync();
    return lane_rd[lane & 1] & 0xFFFFF;
}

void mx_lane_publish(int lane, uint32_t wr) {
    mx_sync();
    lane_wr[lane & 1] = wr & 0xFFFFF;
}

/* ---- the registers ----------------------------------------------------- */
uint8_t mx_read(uint16_t a) {
    int r = a & 15, bu = (E.flags & HX422EMU_F_BRINGUP) != 0;
    mx_sync();
    switch (a & 0xFFF0) {
    case 0x3C60:                                 /* the handles */
        if (r == 0x0) return tg_last;
        if (r == 0x7) return (uint8_t)dropped;
        if (r == 0xF) return bu ? vhand[vh_sel & 15] : 0;
        return 0;
    case 0x3C90:                                 /* the mixer */
        switch (r) {
        case 0x0: return r_va;
        case 0x1: case 0x2: case 0x3: case 0x4:
            return bu ? (uint8_t)(cfg[r_va >> 4][r_va & 15] >> (8 * (r - 1))) : 0;
        case 0x5: return (uint8_t)(active | pend_on);
        case 0x6: return (uint8_t)((active | pend_on) >> 8);
        case 0x9: return (uint8_t)m_en;          /* bit 1, mid-pass: never seen between passes */
        case 0xA: return (uint8_t)master_tgt;
        case 0xB: return (uint8_t)((master_tgt >> 8) & 1);
        case 0xC: return 0;                      /* overruns: a pass always fits here */
        case 0xD: return bu ? 0x00 : 0;
        case 0xE: return bu ? 0x04 : 0;          /* the last pass's clocks: ~1,024 of 2,048 */
        case 0xF: return bu ? (uint8_t)npass : 0;
        default:  return 0;
        }
    case 0x3CA0:                                 /* the stream lanes */
        switch (r) {
        case 0x0: return bu ? (uint8_t)lane_wr[0] : 0;
        case 0x1: return bu ? (uint8_t)(lane_wr[0] >> 8) : 0;
        case 0x2: return bu ? (uint8_t)((lane_wr[0] >> 16) & 15) : 0;
        case 0x3: return (uint8_t)lane_rd[0];
        case 0x4: return (uint8_t)(lane_rd[0] >> 8);
        case 0x5: return (uint8_t)((lane_rd[0] >> 16) & 15);
        case 0x6: return (uint8_t)lane_under[0];
        case 0x8: return bu ? (uint8_t)lane_wr[1] : 0;
        case 0x9: return bu ? (uint8_t)(lane_wr[1] >> 8) : 0;
        case 0xA: return bu ? (uint8_t)((lane_wr[1] >> 16) & 15) : 0;
        case 0xB: return (uint8_t)lane_rd[1];
        case 0xC: return (uint8_t)(lane_rd[1] >> 8);
        case 0xD: return (uint8_t)((lane_rd[1] >> 16) & 15);
        case 0xE: return (uint8_t)lane_under[1];
        default:  return 0;
        }
    case 0x3CE0:                                 /* the effects; steering's result */
        return r == 0xF ? (uint8_t)st_last : 0;
    }
    return 0;
}

static void keyon_mask(uint16_t m) {             /* mix_ref's keyon(): the 65816's own key-on */
    pend_on |= m;
    vhand_ok &= (uint16_t)~m;
    envv &= (uint16_t)~m; venv &= (uint16_t)~m; relq &= (uint16_t)~m;
}

void mx_write(uint16_t a, uint8_t d) {
    int r = a & 15;
    mx_sync();
    switch (a & 0xFFF0) {
    case 0x3C60:                                 /* the handles: mix_ref's treg_w */
        switch (r) {
        case 0x0: trigger(d); break;
        case 0x1: tg_volo = (tg_volo & 0x100) | d; break;
        case 0x2: tg_volo = (tg_volo & 0xFF) | ((uint32_t)(d & 1) << 8); tg_volo_on = 1; break;
        case 0x3: tg_pano = (int8_t)d; tg_pano_on = 1; break;
        case 0x4:
            for (int v = 0; v < NV; v++)
                if (((vhand_ok >> v) & 1) && vhand[v] == d) {
                    if ((venv >> v) & 1) relq |= (uint16_t)(1u << v);
                    else pend_off |= (uint16_t)(1u << v);
                }
            break;
        case 0x5: tg_pito = (tg_pito & 0xFF00) | d; break;
        case 0x6: tg_pito = (tg_pito & 0x00FF) | ((uint32_t)d << 8); tg_pito_on = 1; break;
        case 0x7: dropped = 0; break;
        case 0x8: tg_h = d; break;
        case 0x9: tg_w = d & 7; break;
        case 0xA: case 0xB: case 0xC:
            tg_lat[r - 0xA] = d;
            sram[HT_BASE + tg_h * 32 + tg_w * 4 + (r - 0xA)] = d;
            break;
        case 0xD:
            sram[HT_BASE + tg_h * 32 + tg_w * 4 + 3] = d;
            htab[tg_h][tg_w] = tg_lat[0] | (tg_lat[1] << 8) | (tg_lat[2] << 16) | ((uint32_t)d << 24);
            if (++tg_w == 8) { tg_w = 0; tg_h = (tg_h + 1) & 0xFF; }
            break;
        case 0xE: vh_sel = d & 15; break;
        default: break;
        }
        break;
    case 0x3C90:                                 /* the mixer */
        switch (r) {
        case 0x0: r_va = d; break;
        case 0x1: d0 = d; break;
        case 0x2: d1 = d; break;
        case 0x3: d2 = d; break;
        case 0x4:
            cfg[r_va >> 4][r_va & 15] = d0 | ((uint32_t)d1 << 8) | ((uint32_t)d2 << 16) | ((uint32_t)d << 24);
            r_va++;
            break;
        case 0x5: m_lat_on = d; break;
        case 0x6: keyon_mask((uint16_t)(m_lat_on | (d << 8))); break;
        case 0x7: m_lat_off = d; break;
        case 0x8: pend_off |= (uint16_t)(m_lat_off | (d << 8)); break;
        case 0x9: m_en = d & 1; break;
        case 0xA: master_tgt = (master_tgt & 0x100) | d; break;
        case 0xB: master_tgt = (master_tgt & 0xFF) | ((d & 1) << 8); break;
        default: break;
        }
        break;
    case 0x3CA0:                                 /* the lanes: the 65816 publishes only with bring-up */
        if (!(E.flags & HX422EMU_F_BRINGUP)) break;
        {
            int ln = (r >> 3) & 1, k = r & 7;
            if (k == 0) wlat[ln] = (wlat[ln] & 0xFF00) | d;
            else if (k == 1) wlat[ln] = (wlat[ln] & 0x00FF) | ((uint32_t)d << 8);
            else if (k == 2) lane_wr[ln] = (wlat[ln] & 0xFFFF) | ((uint32_t)(d & 15) << 16);
        }
        break;
    case 0x3CE0:                                 /* the effects and steering: mix_ref's freg_w */
        switch (r) {
        case 0x0: fx_n = d & 15; break;
        case 0x1: case 0x2: case 0x3: fx_lat[r - 1] = d; break;
        case 0x4:
            fx_param(fx_n, fx_lat[0] | (fx_lat[1] << 8) | (fx_lat[2] << 16) | ((uint32_t)d << 24));
            fx_n = (fx_n + 1) & 15;
            break;
        case 0x5: tg_sendo = d; tg_sendo_on = 1; break;
        case 0x8: st_h = d; break;
        case 0x9: st_pan = (int8_t)d; break;
        case 0xA: st_vol = (st_vol & 0x100) | d; break;
        case 0xB: st_vol = (st_vol & 0xFF) | ((uint32_t)(d & 1) << 8); break;
        case 0xC: st_rat = (st_rat & 0xFF00) | d; break;
        case 0xD: st_rat = (st_rat & 0x00FF) | ((uint32_t)d << 8); break;
        case 0xF: steer(d); break;
        default: break;
        }
        break;
    }
}

void mx_status(char *buf, int n) {
    int v, on = 0;
    mx_sync();
    for (v = 0; v < NV; v++) on += (active >> v) & 1;
    snprintf(buf, n, "mixer %s, %d voices, master %d, lanes %05X/%05X under %d/%d, dropped %d",
             m_en ? "on" : "off", on, (int)master, (unsigned)lane_rd[0], (unsigned)lane_rd[1],
             lane_under[0], lane_under[1], dropped);
}
