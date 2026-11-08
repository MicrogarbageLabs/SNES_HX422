// ============================================================
//  hx422.hpp -- the HX-422 cart in bsnes-plus: a thin chip that hands the
//  cart's bus ranges, its audio and its time to hx422emu.dll (the HX-422
//  repo's emu/), loaded at run time.
//
//  Source of truth: SNES_HX_422/emu/bsnes-plus/. emu/build.ps1 copies it
//  into bsnes-plus/bsnes/snes/chip/hx422/ on every build.
//
//  A cart is HX-422 when its HiROM header says map $31, type $E3 (as the
//  firmware's smc.c decides); HX422_DISABLE=1 opts out. Other environment:
//    HX422_BRINGUP=1   the core built with -BringUp (test ROMs' read-backs)
//    HX422_NOTHREAD=1  mix on bsnes's thread (to compare, or debug)
//    HX422_INSTANT=1   SD operations take no time
//    HX422_LOOSE=1     don't poison PSRAM reads during a release
//
//  Public domain (CC0). No warranty.
// ============================================================
#define HX422EMU_STATIC
#include "hx422emu.h"

class Hx422 : public Memory, public MMIO, public Coprocessor, public Stream {
public:
  static void Enter();
  void enter();

  void init();
  void enable();
  void power();
  void reset();
  void unload();

  // Is the loaded image an HX-422 game? (the header, as smc.c reads it)
  static bool detect(const uint8_t *rom, unsigned size);
  bool try_load(const uint8_t *rom, unsigned size, const char *rom_path);
  bool is_loaded() const { return dll_handle != nullptr; }

  // Memory: PSRAM and the $30-$3F:6000-7FFF windows
  uint8 read(unsigned addr);
  void  write(unsigned addr, uint8 data);
  unsigned size() const { return 0x1000000; }

  // MMIO: $2800-$3FFF of the system banks
  uint8 mmio_read(unsigned addr);
  void  mmio_write(unsigned addr, uint8 data);

  void serialize(serializer&);

private:
  void *dll_handle = nullptr;
  bool powered = false;

  uint32_t    (*p_abi)() = nullptr;
  int         (*p_init)(const Hx422Config *) = nullptr;
  void        (*p_shutdown)() = nullptr;
  void        (*p_power)() = nullptr;
  void        (*p_reset)() = nullptr;
  int         (*p_read)(uint32_t, uint8_t *) = nullptr;
  int         (*p_peek)(uint32_t, uint8_t *) = nullptr;
  void        (*p_write)(uint32_t, uint8_t) = nullptr;
  void        (*p_tick)(int16_t *, int16_t *) = nullptr;
  const char *(*p_status)() = nullptr;

  uint8 bus_read(unsigned addr);
  unsigned status_count = 0;
};

extern Hx422 hx422;
