// ============================================================
//  hx422.cpp -- the HX-422 cart in bsnes-plus (see hx422.hpp).
//
//  Public domain (CC0). No warranty.
// ============================================================
#include <snes.hpp>
#include <stdlib.h>
#include <stdio.h>

#ifdef _WIN32
#  include <windows.h>
#else
#  include <dlfcn.h>
#endif

#define HX422_CPP
namespace SNES {

Hx422 hx422;

static bool env_on(const char *name) {
  const char *e = getenv(name);
  return e && e[0] && e[0] != '0';
}

static void hx422_log_line(const char *line) {
  fprintf(stderr, "hx422: %s\n", line);
  fflush(stderr);
}

bool Hx422::detect(const uint8_t *rom, unsigned size) {
  if(env_on("HX422_DISABLE")) return false;
  if(!rom || size < 0x10000) return false;
  return rom[0xFFD5] == 0x31 && rom[0xFFD6] == 0xE3;
}

template<typename T> static bool sym(void *h, const char *name, T &fn) {
#ifdef _WIN32
  fn = reinterpret_cast<T>(GetProcAddress((HMODULE)h, name));
#else
  fn = reinterpret_cast<T>(dlsym(h, name));
#endif
  if(!fn) fprintf(stderr, "hx422: hx422emu.dll has no %s\n", name);
  return fn != nullptr;
}

bool Hx422::try_load(const uint8_t *rom, unsigned rom_size, const char *rom_path) {
  if(dll_handle) unload();
#ifdef _WIN32
  // beside bsnes.exe, whatever the working folder
  char path[MAX_PATH];
  DWORD n = GetModuleFileNameA(NULL, path, MAX_PATH);
  while(n && path[n - 1] != '\\' && path[n - 1] != '/') n--;
  snprintf(path + n, MAX_PATH - n, "hx422emu.dll");
  void *h = (void *)LoadLibraryA(path);
  if(!h) h = (void *)LoadLibraryA("hx422emu.dll");
#else
  void *h = dlopen("./hx422emu.so", RTLD_NOW);
#endif
  if(!h) { fprintf(stderr, "hx422: an HX-422 game, but hx422emu.dll didn't load\n"); return false; }
  bool ok = sym(h, "hx422emu_abi", p_abi) && sym(h, "hx422emu_init", p_init)
         && sym(h, "hx422emu_shutdown", p_shutdown) && sym(h, "hx422emu_power", p_power)
         && sym(h, "hx422emu_reset", p_reset) && sym(h, "hx422emu_read", p_read)
         && sym(h, "hx422emu_peek", p_peek) && sym(h, "hx422emu_write", p_write)
         && sym(h, "hx422emu_tick", p_tick) && sym(h, "hx422emu_status", p_status);
  if(ok && (p_abi() >> 16) != HX422EMU_ABI_MAJOR) {
    fprintf(stderr, "hx422: ABI mismatch, chip %08x, dll %08x: refusing it\n", HX422EMU_ABI, p_abi());
    ok = false;
  }
  if(!ok) {
#ifdef _WIN32
    FreeLibrary((HMODULE)h);
#endif
    return false;
  }
  dll_handle = h;

  Hx422Config cfg = {};
  cfg.abi = HX422EMU_ABI;
  cfg.rom = rom;
  cfg.rom_size = rom_size;
  cfg.rom_path = rom_path;
  cfg.card_root = nullptr;
  cfg.flags = (env_on("HX422_BRINGUP") ? HX422EMU_F_BRINGUP : 0)
            | (env_on("HX422_NOTHREAD") ? HX422EMU_F_NOTHREAD : 0)
            | (env_on("HX422_INSTANT") ? HX422EMU_F_INSTANT : 0)
            | (env_on("HX422_LOOSE") ? HX422EMU_F_LOOSE : 0);
  cfg.log = hx422_log_line;
  if(p_init(&cfg) != 0) {
    fprintf(stderr, "hx422: hx422emu_init failed\n");
    unload();
    return false;
  }
  return true;
}

// ---- the bus ----------------------------------------------------------------
uint8 Hx422::bus_read(unsigned addr) {
  uint8_t d;
  if(!dll_handle) return cpu.regs.mdr;
  int driven = Memory::debugger_access() ? p_peek(addr & 0xffffff, &d) : p_read(addr & 0xffffff, &d);
  return driven ? d : cpu.regs.mdr;
}

uint8 Hx422::read(unsigned addr) { return bus_read(addr); }

void Hx422::write(unsigned addr, uint8 data) {
  if(dll_handle && !Memory::debugger_access()) p_write(addr & 0xffffff, data);
}

// MMIO hands over the offset in the bank only; every bank it serves has A22
// clear, which is all the core decodes there, so bank 0 stands for them all.
uint8 Hx422::mmio_read(unsigned addr) { return bus_read(addr & 0xffff); }

void Hx422::mmio_write(unsigned addr, uint8 data) {
  if(dll_handle && !Memory::debugger_access()) p_write(addr & 0xffff, data);
}

// ---- time and audio -------------------------------------------------------------
void Hx422::Enter() { hx422.enter(); }

void Hx422::enter() {
  while(true) {
    scheduler.synchronize();
    int16_t l = 0, r = 0;
    if(dll_handle) p_tick(&l, &r);
    sample(l, r);
    step(1);
    synchronize_cpu();
    if(dll_handle && ++status_count >= HX422EMU_RATE * 5) {   // every 5 s, for the log
      status_count = 0;
      fprintf(stderr, "hx422: %s\n", p_status());
      fflush(stderr);
    }
  }
}

// ---- lifecycle --------------------------------------------------------------------
void Hx422::init() {}

void Hx422::enable() {
  audio.add_stream(this);
  audio_frequency((double)HX422EMU_RATE);
  ignore_dsp_mute = true;              // the cart's DAC is mixed in whatever the SNES's DSP does
  memory::mmio.map(0x2800, 0x3fff, *this);
}

void Hx422::power() {
  create(Hx422::Enter, HX422EMU_RATE);
  if(dll_handle) {
    if(powered) p_power();             // the first power-on is the DLL's own init
    powered = true;
  }
}

void Hx422::reset() {
  create(Hx422::Enter, HX422EMU_RATE);
  if(dll_handle) p_reset();
}

void Hx422::unload() {
  if(dll_handle) {
    p_shutdown();
#ifdef _WIN32
    FreeLibrary((HMODULE)dll_handle);
#else
    dlclose(dll_handle);
#endif
    dll_handle = nullptr;
  }
  powered = false;
}

void Hx422::serialize(serializer &s) {
  // Save states aren't supported for HX-422 carts yet: the cart's state
  // (16 MB of PSRAM, the second bus, open files) isn't serialised.
  (void)s;
}

}
