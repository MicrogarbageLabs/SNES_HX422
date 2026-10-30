# HX-422 game API (C on PVSnesLib)

Status: **draft for discussion. Nothing here is built yet.** Each part of the API gets written, and
proven on the cart, in the task that builds the hardware under it ([plan.md](plan.md)). So the
header grows one task at a time instead of being designed top down.

## Toolchain

- **PVSnesLib 4.5 is the development base, not the runtime.** We use its `816-tcc`, WLA-DX,
  `816-opt`, its helper libraries and its asset tools. The game's start-up code, header, vblank
  handler, pads and OAM upload are ours (see *Runtime* below).
- **Build** with `HIROM=1 FASTROM=1`, which puts code at bank `$C0` and up.
- **The game's `hdr.asm`** sets map mode `$31` and cart type `$E3`, so the firmware loads
  `fpga_hx422.bi3`.
- **Language split:** game logic in C. Loops, and anything done once per item, in asm (`.asm`
  files).

## What the compiler does

Verified 2026-09-14 by compiling small test files with the installed 4.5 toolchain and reading the
`816-opt` output.

| Topic | Behaviour |
|---|---|
| Inline asm | **Not supported** (`inline asm() not supported`). Asm goes in `.asm` files. |
| Fastcall | **None.** `__attribute__((fastcall))` and `regparm(3)` are accepted but ignored: the code is identical to a plain call. |
| Sizes | `int` and `long` are 2 bytes; `long long` and pointers are 4. PVSnesLib's `u32` is `unsigned long long`. |
| Arguments | Pushed right to left. Calls use `jsl` and the caller pops the arguments afterwards. The first argument is at `4,s` on entry. **A `u8` argument is pushed as one byte**, which shifts every later offset. |
| Returns | 16-bit values in `tcc__r0`. Pointers in `tcc__r0` + `tcc__r0h` (bank). `u32` in `tcc__r0` + `tcc__r1`. |
| Registers | C runs with D = `$0000` (the `tcc__r*` pseudo-registers) and DB = `$7E`. |
| Pointer maths | Adds the low word only, so the bank never carries. With a `long long` index the bank byte is lost entirely and the read hits bank `$00`. |
| Constant addresses | `*(volatile u8 *)0x002B00 = v` compiles to `sta.l $002B00`, so plain register pokes can be C macros. |

## Calling convention

Every asm routine in the API has two entry points:

- **`hx_name_f`, the fast entry, for asm callers.**
  - 16-bit A/X/Y on entry.
  - Arguments in A, X, Y, then `tcc__r1`, `tcc__r2`, and so on.
  - Preserves D and DB.
  - Returns its status in both A and `tcc__r0` (0 = OK), so the same routine serves either caller.
- **`hx_name`, the C entry.** A shim that loads the stack arguments into registers and `jml`s to
  the fast entry. The fast entry's `rtl` then returns straight to the C caller, so the shim adds
  no stack frame.

```asm
; u16 hx_sfx_play(hx_addr sample, u16 vol, s16 pan)
; on entry: 4,s sample low word · 6,s sample bank · 8,s vol · 10,s pan
hx_sfx_play:
    lda 10,s
    sta.b tcc__r1       ; 4th argument goes through DP scratch
    lda 8,s
    tay
    lda 6,s
    tax
    lda 4,s
    jml hx_sfx_play_f   ; its rtl returns to the C caller
```

Rules that follow from the compiler:

- **Scalars are `u16` or `s16`.** No `u8` parameters.
- **Addresses are `hx_addr` (a `u32`), not pointers,** because pointer maths can't cross a bank.
  - `HX_ADDR(bank, off)` builds one.
  - `HX_PTR(a)` turns one into a C pointer for access inside that bank. Casting a constant works;
    casting a variable still has to be checked at T1.
- **Asm that touches the cart windows at `$00:2A00–$3FFF` uses long addressing,** or sets DB and
  restores it. With DB = `$7E`, `sta $2B00` silently writes WRAM.

### What a call costs

Cycles for a 4-argument routine, counted from the generated code:

| Call path | Cycles |
|---|---|
| C to asm: stack arguments, then the shim | about 83 |
| C to asm: arguments stored in globals first | about 84 (no cheaper; `816-tcc` writes globals with `sta.l`) |
| asm to asm through the fast entry | about 34 |
| C to asm with no arguments | 14 |

A C call costs about 50 cycles more than the asm version: about 0.1% of a frame per call. The
bigger cost is `816-tcc`'s code in general (one byte read through a pointer took about 30
instructions). So:

- **One call per job, not per item.** The game fills tables in memory and one call hands them
  over, as the collider's actor table, `hx_sort` and `hx_mix_update` do.
- **Loops go in asm as whole routines.**

## Runtime: what comes from PVSnesLib and what's ours

The game owns the NMI outright. PVSnesLib's start-up code calls `consoleInit()` before `main`, and
that turns NMI on with PVSnesLib's own handler (`nmiSet(consoleVblank)`). So we replace the
start-up code as well.

**Ours:**

- **Start-up code (crt0)**, derived from PVSnesLib's. It keeps what C needs:
  - the `tcc__r*` register page at `$0000`;
  - the memcpy/memmove stubs;
  - the `.data` copy and the `.bss` clear.

  Then it calls `hx_init()` and `main()`. It doesn't call `consoleInit()`.
- **`hdr.asm`:** map mode `$31`, cart type `$E3`, and RESET pointing at our crt0. NMI and IRQ point
  at a ROM stub that only returns. It's used only until `hx_init()` arms the BRAM vector table.
- **The vblank handler, the pads, the OAM upload, and the frame and lag counters** (below).

**From PVSnesLib, as is:**

- the compiler, assembler, linker and optimizer, plus the asset tools (`gfx4snes` and the rest);
- the compiler's helper library (`libtcc`), `libc` and `libm`;
- DMA, decompression and background helpers. Call them outside a release, since their sources are
  usually in ROM.

**From PVSnesLib, not used:**

- its vblank module (`VBlank`, `nmiSet`, `WaitForVBlank`);
- its pads (which read its handler's variables);
- its sprites (`oamSet` writes a buffer its handler uploads);
- its console (`consoleInit`);
- its fade, mosaic and screen-on helpers (they wait on its `WaitForVBlank`).

Some modules we keep refer to its vblank variables. For example, the HDMA wave helper in `dmas.asm`
reads `snes_vblank_count`. T1's link settles the exact module list. Where a kept module needs a
symbol, our runtime can export a compatible one; `WaitForVBlank` in particular is a few
instructions.

## Frame loop

```c
while (1) {
    game_update();      /* logic; queue copies, uploads, and the collider and sorter jobs */
    hx_frame();         /* commits the queued work, if any; blocks until DONE */
    hx_wait_vblank();   /* waits for the next vblank */
}
```

- **`hx_frame()` commits the frame's command buffer.**
  - If the game queued anything (copies, PPU uploads, the collider or sorter job), it enters the
    release: the CPU parks in the WRAM stub. It returns when the sentinel says DONE.
  - If nothing is queued, it returns at once.
  - It never waits for vblank.
- **`hx_wait_vblank()`** marks the game as waiting and spins until the handler has run. A vblank
  that arrives before the game gets here is a lag frame. It spins rather than `wai`: an NMI landing
  between the flag check and a `wai` would sleep through a whole extra frame.
- **Audio never needs pumping.** The mixer plays from BRAM queues that the FPGA's queue filler
  tops up from PSRAM on its own, both inside and outside releases. One-shot starts, volume and pan
  are register writes that take effect immediately, and stream commands go straight to the ARM.

## Vblank handler

**One handler serves every NMI, and it lives in the BRAM ISR block** (T4).
- **Arming:** `hx_init()` copies it in, writes the BRAM vector table and sets the armed bit.
- **After that,** the FPGA serves the NMI and IRQ vectors from BRAM whether or not a release is
  running.
- **Before that,** at boot, the ROM's own vectors point at the stub that only returns.
- **RESET always comes from ROM.**

Each vblank the handler:

1. **If STAGED is set:** uploads the staged BRAM data to VRAM and CGRAM, plus the sorter's OAM
   image if the frame ran `hx_sort`. Then it clears STAGED.
2. **If the game is waiting in `hx_wait_vblank()`:**
   - uploads the WRAM OAM buffer `hx_oam`, unless the sorter's image already went up;
   - reads the pads;
   - counts the frame.

   Otherwise it counts a lag frame and leaves the pads alone. Either way it stores the tick counter
   in `hx_vblank_ticks`.
3. **Outside a release,** calls the game's own callback (`hx_nmi_set()`). First it switches the
   direct page to its own register page, so the interrupted C code's `tcc__r*` registers survive.
   PVSnesLib's handler did the same.

**It never reads PSRAM,** because it may run during a release: its code is in BRAM and its
variables are in WRAM. OAM therefore goes up at most once per frame.

Rules:

- **Keep HDMA tables and DMA sources in WRAM or the BRAM scratch,** not ROM, whenever a release
  might be running. A release takes PSRAM away from the SNES, and that includes HDMA reading its
  tables during active display.
- **The handler's uploads use general-purpose DMA channels** fixed at T5, which HDMA must not use.
- **The game's callback is ROM code,** so it doesn't run during a release.

## Code during a release

A release parks the 65816 in WRAM rather than stopping it, so WRAM-resident code keeps running: an
FMV overlay, a loading animation, or anything else that doesn't touch PSRAM.

- **The routine has to be WRAM-resident,** assembled for its WRAM address and copied there before
  the release. Compiled C lives in ROM, so it can't run.
- **The release stub calls it once per frame.** (The FMV player was going to take one; it went the
  other way: `hx_fmv_start` needs no release, so the game's own code runs under a clip.)
- **It can reach** WRAM (including `hx_oam` and the pad and mouse variables the handler fills), the
  FPGA registers (mixer voices, math unit, tick counter) and BRAM (the scratch, the job list).
- **It can't reach** PSRAM, anything in ROM, or the file API.
- **Release-safe subset:** `hx_init()` copies a few routines into WRAM so the overlay can call them
  instead of poking registers: `hx_w_sfx_play`, `hx_w_voice_mix`, `hx_w_ticks` and `hx_w_copy`.
- **Sound works normally.** Triggers and panning are register writes, and the queue filler reads
  PSRAM as an engine, which is what the release hands it. Samples must be loaded before the release
  starts.

## The T1 blocks, as built

Both live in the snescmd BRAM, which the ARM reaches through the stock path. The firmware keeps
`$2B00-$2B9F` clear for HX-422 carts ([file-api.md](file-api.md)).

**Command block, `$2B00`.** T3 extends this with the file operations.

| Offset | Field |
|---|---|
| +0 | sequence: the 65816 bumps it to submit |
| +1 | op (1 = PING) |
| +2 | ack: the ARM echoes the sequence when the command is done |
| +3 | status from the ARM: 0 = OK |
| +4..5 | payload |
| +6..7 | reply. PING returns the payload inverted with its bytes swapped, so a stale or echoed value can't pass for a real answer. |

**Clock block, `$2B40`,** published once a second.

| Offset | Field |
|---|---|
| +0 | sequence, bumped before and after the update: an odd value means a write is in flight |
| +1 | valid: 0 when the RTC has never been set |
| +2..3 | year |
| +4..6 | month, day, weekday |
| +7..9 | hour, minute, second |

## Time

**Wall clock (T1).**
- **Source:** the ARM publishes the STM32 RTC's date and time into the `$2A00` window once a
  second, with a valid flag. The RTC runs on the board's 32.768 kHz crystal; the firmware starts
  that crystal at boot and waits for it.
- **Power-off:** the time survives only if the board has a backup battery. The valid flag says
  whether the clock has been set since it was last lost.
- **Reading:** `hx_time_get()` reads the time. The ARM bumps a sequence byte before and after each
  update, so a read that catches an update midway is simply retried.
- **Setting:** `hx_time_set()` posts a set command.

**Tick counter, the stopwatch (T4).** A free-running 64-bit counter in the FPGA, counting
microseconds.
- **Accuracy:** the FPGA's clock input is the MCU's 8 MHz crystal, sent over on MCO1. The PLL
  multiplies it to 96 MHz, and dividing by 96 gives exact 1 µs ticks, as accurate as that crystal
  (typically tens of ppm).
- **Readable any time,** including during a release. It's at `$3C08-$3C0F`, and reading the lowest
  byte latches all eight, so a multi-byte read is consistent. The vblank handler latches it too, so
  `hx_ticks()` retries if the handler ran in the middle of its read: the handler bumps a generation
  count each time.
- **Deltas:** `hx_ticks()` returns the low 32 bits, and `hx_ticks() - start` is correct for spans up
  to 71.6 minutes, wrap included. For longer spans, `hx_ticks64()` reads all 64 bits, which never
  wrap in practice.
- **Frame timing:** the vblank handler stores the count at every vblank in `hx_vblank_ticks`, so
  frame times and lag can be measured exactly.
- **Cost, measured at T4:** the whole system block (the counter, the 1 KB ISR block, the intercept
  and the registers) took the core from 928 to 1,123 LE plus one M9K.

## Memory

| Region | Use |
|---|---|
| `$C0–$C7` (low 512 KB) | Read-only to the SNES. Code and constant data go here, protected from stray writes. |
| `$C8` (cart RAM) | With the fork (the default), every C global lives here, and DB points here. See "Cart RAM" below. |
| `$C8–$FF` (0.5–4 MB) | Writable at FastROM speed. Whatever the ROM image and cart RAM don't use is game RAM. |
| `$40–$7D` (4–8 MB) | Writable, but always SlowROM speed, since FastROM only applies at `$80` and up. For bulk data that the engines or DMA read, not the CPU. |
| `$00:3400–$3BFF` (2 KB BRAM scratch, T5) | FPGA block RAM at 3.58 MHz, readable and writable any time, releases included. Every engine accepts it as a source or destination and reaches it at full speed. A good home for HDMA tables and small engine results. |
| WRAM | Laid out by our crt0 the way PVSnesLib's is: `tcc__r*` registers at `$0000`, stack at `$1FFF`, bss from `$7E:2000`, heap in `$7F`. The handler's register page, `hx_oam` and the release stub live in RAM sections, so the linker places them. Without cart RAM, the C globals are here too. With it, only `HX_WRAM` variables are. |

C objects must each fit inside one 64 KB bank. The ROM is 128 KB unless `devkit\build.ps1 -RomSize`
sets it, up to 2 MB, and a `const` table of 4 KB or more can go in any of its banks
(`devkit/README.md`). Past 512 KB the ROM isn't write-protected, and cart RAM moves up to the bank
after it.

**Cart RAM** (the 816-tcc fork's `-mcartram`; `build-rom.ps1` and `devkit\build.ps1` turn it on
unless `-NoCartRam`): every C global lives in PSRAM bank `$C8`. `-CartRam` names another bank and
`-CartRamSize` limits how many bytes from its start the globals may use (hex).
- **What changes at start-up:** `crt0` sets DB to that bank, clears the area, and copies the
  initialised globals into it. The vblank handler sets the same DB before calling the game's C
  callback.
- **Speed:** a file's own globals are read DB-relative at FastROM speed, 30 master cycles a 16-bit
  load against 34 from WRAM (40 for initialised globals, which used to need long addressing).
  Externs and `const` data stay long, so they can live anywhere.
- **What must stay in WRAM:** a release takes PSRAM away from the SNES, so anything a release
  touches gets `HX_WRAM` (`u8 HX_WRAM table[64];`). That means HDMA tables and DMA sources read
  during a release. Such variables start zeroed and take no initial value.
- **The allocator:** `hx_psram_alloc`'s fast stack starts at the bank after cart RAM, `$09:0000`
  for `$C8` (`HX_PSRAM_FAST_BASE`).
- **The helper library:** the build assembles the fork's copy of `libtcc` instead of PVSnesLib's.
  Its divide routine read the direct page through DB, which was only right while DB was `$7E`.

**Using the scratch:** it's plain memory from C, and engines take the same addresses the 65816
uses (`HX_SCRATCH`). The only rule is that the 65816 and an engine mustn't write the same bytes at
the same moment. Engines mostly run while the CPU is parked, so in practice that rarely comes up.

## Sound

### Voices

The mixer has **16 voices, and every voice is mono** with its own volume and pan. A stereo stream
is just two voices panned hard left and right, so every voice is handled the same way.

- **The mixer's config window is FPGA fabric, not PSRAM,** so these writes work outside releases
  and take effect at the next output sample. The game can change any voice's volume and pan every
  frame if it wants.
- **One-shots:** `hx_sfx_play()` picks a free one-shot voice and returns its number. When none is
  free it returns `HX_NO_VOICE`, and the 65816 decides what to evict with `hx_voice_evict()`.
- **Volume and pan:** volume runs 0–255 and pan −128 (left) to +127 (right). The asm turns pan into
  the mixer's left and right gains; the pan law (linear or constant-power) is chosen at T8.

### Segment chains

Each voice plays a chain of up to four entries, one after another, with no software help. The
queue filler moves to the next entry the moment the current one ends. An entry is one of:

- **a PSRAM span**, played once, or repeated if it's the last entry;
- **the slot's ring for a given number of samples**, or forever. The ring's read position carries
  over from one ring entry to the next.

| Use | Chain |
|---|---|
| One-shot | sample (once) |
| One-shot with a sustain loop | attack → loop (repeats) |
| Stream | primed head → ring (to the end of the stream, or forever if it loops) |
| Intro + loop | intro head → ring (the rest of the intro) → loop head → ring (forever) |

- **The intro can be any length.** Both the intro and the loop just need primed heads. An intro
  shorter than its head simply has an empty ring entry.
- **The mixer makes the handoff, and it never waits on SD.** At the seam the filler plays the loop
  head from PSRAM. Behind it, the ARM writes the rest of the intro into the ring and then the loop
  from just past its head, so the ring picks up exactly where the loop head ends.

Every handoff is sample-exact. The chains live in the queue filler's block RAM (T8; about one M9K,
estimate).

### Loading: the 65816 owns all audio memory

Nothing is allocated on the game's behalf. Every load takes a destination address, and the game
decides what's resident and where it goes.

- **`hx_load_sfx(path, dst, &len)`** loads a sound effect (a small header plus mono 16-bit PCM) to
  `dst` in one release.
- **`hx_load_stream(&s, path, head, head_len)`** reads a mono stream's header into a descriptor, and
  its first `head_len` bytes into PSRAM at `head`. That's the primed head.
- **`hx_load_2ch(&s, path, head, head_len)`** does the same for a stereo stream. The two heads sit
  back to back at `head`: left, then right, `head_len` bytes each.
- **`hx_stream_link(&intro, &loop)`**: when the intro ends, the mixer carries on seamlessly into the
  loop, which then repeats. Both are loaded with primed heads and must have the same rate and
  channel count. The intro can be any length.
- **`hx_stream_ring(slot, ring, len)`** says where a slot's refills go. A stereo stream splits it
  into two rings of `len / 2`.
- **`hx_music(slot, &s, flags)`** starts playback at once from the head. A stereo stream starts both
  voices in one write, so they stay sample-aligned. The ARM opens the file and fills the ring while
  the head plays.

**Head size:** the head only has to cover the ARM opening the file and delivering its first chunk.
0.25 s is a safe default: 22 KB per channel at 44.1 kHz, or 11 KB at 22.05 kHz.

**Asset files** are written by the asset tool: a header (rate, channels, length, loop start, block
size), then 16-bit PCM.
- Stereo streams are block-interleaved (a block of left, then a block of right), so every refill
  splits cleanly into the two mono rings.
- An intro and its loop are separate files.

## Header draft

```c
typedef u32 hx_addr;                        /* 24-bit address */
#define HX_ADDR(bank, off) (((hx_addr)(bank) << 16) | (u16)(off))

/* System */
void hx_init(void);                         /* run by our crt0 before main; stops with a message if the HX-422 core isn't loaded */
void hx_frame(void);                        /* commits the frame's command buffer, if any; blocks until DONE */
void hx_wait_vblank(void);                  /* waits for the next vblank */
void hx_nmi_set(void (*fn)(void));          /* the game's own vblank callback (outside releases) */
extern u16 hx_frames, hx_lag_frames;        /* counted by the vblank handler */
extern u16 hx_pad_held[4], hx_pad_new[4];   /* read by the vblank handler */
extern u8  hx_oam[544];                     /* OAM buffer, uploaded each frame unless hx_sort ran */
extern s16 hx_mouse_dx[2], hx_mouse_dy[2];  /* mouse, read by the vblank handler, per port */
extern u16 hx_mouse_buttons[2], hx_mouse_present[2];

/* Release-safe subset: copied into WRAM by hx_init, for an overlay to call during a release */
u16  hx_w_sfx_play(hx_addr sample, u16 vol, s16 pan);
void hx_w_voice_mix(u16 voice, u16 vol, s16 pan);
u32  hx_w_ticks(void);
void hx_w_copy(hx_addr dst, hx_addr src, u16 len);

/* BRAM scratch (T5): 2 KB the 65816 and every engine can use, releases included */
#define HX_SCRATCH       HX_ADDR(0x00, 0x3400)
#define HX_SCRATCH_SIZE  2048

/* Time */
typedef struct { u16 year, month, day, weekday, hour, minute, second; } hx_time;
u16  hx_time_get(hx_time *t);               /* the ARM-published RTC time; returns 0 if it isn't valid */
void hx_time_set(const hx_time *t);         /* posted to the ARM */
u32  hx_ticks(void);                        /* microseconds: the low 32 bits of the FPGA counter */
void hx_ticks64(u32 *hi, u32 *lo);          /* all 64 bits */
extern u32 hx_vblank_ticks;                 /* the count at the latest vblank */

/* Files: 2 slots, blocking, one release per call */
u16  hx_open(u16 slot, const char *path, u16 mode);
u16  hx_read(u16 slot, u32 offset, hx_addr dst, u32 len);
u16  hx_write(u16 slot, u32 offset, hx_addr src, u32 len);
u16  hx_close(u16 slot);
u32  hx_size(u16 slot);

/* Copy engine and staged PPU uploads: queued, committed by the next hx_frame().
   Sources and destinations can be PSRAM or the BRAM scratch. */
void hx_copy(hx_addr dst, hx_addr src, u16 len);
void hx_fill(hx_addr dst, u16 value, u16 len);
void hx_vram(u16 vaddr, hx_addr src, u16 len);
void hx_cgram(u16 index, hx_addr src, u16 len);

/* Sound: 16 mono voices. The 65816 owns all audio memory. */
typedef struct { u16 vol; s16 pan; } hx_mix;

typedef struct hx_stream_s {
    const char *path;                /* reopened by the ARM when the stream plays */
    u32  data_off;                   /* file offset of the audio data */
    u32  length;                     /* samples per channel */
    u32  loop_start;                 /* sample the loop returns to, or HX_NO_LOOP */
    hx_addr head;                    /* primed head; for 2 channels, left then right */
    u32  head_len;                   /* head bytes per channel */
    u16  rate;                       /* 44100 or 22050 */
    u16  channels;                   /* 1 or 2 */
    const struct hx_stream_s *next;  /* linked loop, or 0 */
} hx_stream;

u16  hx_load_sfx(const char *path, hx_addr dst, u32 *len);
u16  hx_load_stream(hx_stream *s, const char *path, hx_addr head, u32 head_len);
u16  hx_load_2ch(hx_stream *s, const char *path, hx_addr head, u32 head_len);
void hx_stream_link(hx_stream *intro, const hx_stream *loop);

u16  hx_sfx_play(hx_addr sample, u16 vol, s16 pan);         /* free one-shot voice, or HX_NO_VOICE */
void hx_voice_evict(u16 voice);                             /* stop it now and free it */
void hx_voice_mix(u16 voice, u16 vol, s16 pan);             /* one voice, any time */
void hx_mix_update(const hx_mix *mix, u16 first, u16 count);/* a run of voices in one call */

void hx_stream_ring(u16 slot, hx_addr ring, u32 len);       /* where the slot's refills go */
u16  hx_music(u16 slot, const hx_stream *s, u16 flags);     /* starts at once from the head */
void hx_music_stop(u16 slot);

/* Collider: actor table in PSRAM; contacts available the next frame */
void hx_collide(hx_addr table, u16 count);
const hx_contact *hx_contacts(u16 *count);  /* record layout fixed at T11 */

/* Actor sorter (T14): depth-sorted OAM with per-line flicker; queued, run by hx_frame() */
void hx_sort(hx_addr table, u16 count);

/* Math unit (T13): FPGA registers, usable any time. Macros, so there's no call overhead. */
#define HX_SIN(a)       (HX_MATH_ANGLE = (a), HX_MATH_SIN)       /* angle: 65536 = one turn; Q1.14 */
#define HX_COS(a)       (HX_MATH_ANGLE = (a), HX_MATH_COS)
#define HX_ATAN2(y, x)  (HX_MATH_X = (x), HX_MATH_Y = (y), HX_MATH_ATAN)   /* writing Y starts it */
#define HX_MAG(x, y)    (HX_MATH_X = (x), HX_MATH_Y = (y), HX_MATH_MAG)
/* rotate, multiply and divide follow the same pattern; the register map is fixed at T13 */

/* Image scaler (T15, optional): scale and rotate a chunky image into SNES tiles; queued, run by hx_frame() */
typedef struct {
    hx_addr src;              /* chunky source, one byte per pixel */
    u16 src_w, src_h;         /* source size in pixels */
    u16 src_shift;            /* log2 of the source stride in pixels */
    s16 pivot_x, pivot_y;     /* rotation centre in the source */
    hx_addr dst;              /* SNES tiles out (PSRAM or the BRAM scratch), tile rows back to back */
    u16 dst_tw, dst_th;       /* destination box in tiles; pixels outside the source come out transparent */
    u16 bpp;                  /* 4 or 8 */
    u16 angle;                /* 65536 = one turn */
    s16 scale_x, scale_y;     /* 8.8 fixed point: 256 = 1.0; negative flips */
} hx_blit;
void hx_scale_rotate(const hx_blit *b);

/* FMV (built: hxaudio/hx_fmv.h, docs/fmv-2layer.md). One .hxv in either mode, 200 (sprites
   free) or 192hq (a gray layer and subtitles), chosen by the file.
   hx_fmv_play blocks to the end (START quits); hx_fmv_start plays it UNDER the game, which
   keeps its loop (hx_wait_vblank, pads, and in the 200 mode hx_oam) and owns every button. */
u16  hx_fmv_play(const char *path, u16 sub, u16 audio);
u16  hx_fmv_start(const char *path, u16 sub, u16 audio);
u16  hx_fmv_running(void);
void hx_fmv_stop(void);
void hx_fmv_set_audio(u16 track);          /* another soundtrack, from the same moment */
void hx_fmv_set_sub(u16 track);            /* 192hq: another subtitle track, or HX_FMV2_SUBS_OFF */
```

`hx_sfx_play`'s `sample` points at a loaded sound effect: the asset tool's small header (length,
loop point, rate) followed by mono sample data. That keeps the call to three arguments.

## What each task adds

| Task | API |
|---|---|
| T1 | The game-side skeleton on PVSnesLib's compiler (our crt0, `hdr.asm` and link rules), the `hx_init()` signature check, the command block with a ping for the test ROM, and the published clock: `hx_time_get`, `hx_time_set` |
| T2 | `hx_frame()`: the WRAM stub and the sentinel |
| T3 | `hx_open`, `hx_read`, `hx_write`, `hx_close`, `hx_size` ([file-api.md](file-api.md)) |
| T4 | The vblank handler in the BRAM ISR block (`hx_wait_vblank`, the frame and lag counters, the pads, the mouse, the `hx_oam` upload, `hx_nmi_set`), and the tick counter (`hx_ticks`, `hx_ticks64`, `hx_vblank_ticks`) |
| T5 | `hx_copy`, `hx_fill`, `hx_vram`, `hx_cgram`, the handler's staged uploads, and the 2 KB BRAM scratch (`HX_SCRATCH`) |
| T8 | `hx_load_sfx`, `hx_sfx_play`, `hx_voice_evict`, `hx_voice_mix`, `hx_mix_update`, and segment chains |
| T9 | `hx_load_stream`, `hx_load_2ch`, `hx_stream_link`, `hx_stream_ring`, `hx_music`, `hx_music_stop` |
| T10 | FMV, as built: `hx_fmv_play`, and under a game `hx_fmv_start` / `running` / `stop` / `set_audio` / `set_sub` ([fmv-2layer.md](fmv-2layer.md)); the release-safe subset (`hx_w_*`) |
| T11 | `hx_collide`, `hx_contacts` |
| T12 | The metatile fetcher; its shape is settled then |
| T13 | The math macros: `HX_SIN`, `HX_COS`, `HX_ATAN2`, `HX_MAG`, plus rotate, multiply and divide ([math-unit.md](math-unit.md)) |
| T14 | The actor engine: the table as `extern hx_actor hx_act[128]`, `HX_AE_CMD = HX_AE_GO`, `hx_ae_init`, `hx_ae_oam` ([actor-engine.md](actor-engine.md), "The C API") |

| T15 | `hx_scale_rotate` ([scaler.md](scaler.md)); optional, built last if the budget allows |

The T1–T3 test ROMs are C programs built this way. Before T4 they poll the vblank flag
(`$4212`) instead of taking NMI. Each part of the API is proven on the cart when it's written.

## Decisions

All from John: 2026-09-14, except the NMI, time and scratch decisions (2026-09-15) and the last
item.

- **The game owns the NMI outright.** PVSnesLib is the development base (compiler, assembler,
  linker, helper libraries and asset tools), not the runtime.
- **Time comes from two sources, with no FPGA RTC logic.** The ARM publishes the wall clock once a
  second. A 64-bit microsecond counter in the FPGA serves as the stopwatch.
- **A 2 KB BRAM scratch** at `$3400–$3BFF` is shared by the 65816 and every engine.
- **`hx_frame()` is the name.** It commits the frame's command buffer when anything is queued and
  returns at once when nothing is. Waiting for vblank is a separate call. Audio is never pumped.
- **File calls block, one release per call.** Loads happen at scene changes, and PSRAM is big
  enough to hold whole areas, so there's no need for asynchronous loads. The screen stays alive
  during a long load because the vblank handler runs from BRAM.
- **The 65816 owns all audio memory.** Sound effects, primed heads and rings all go where the game
  says.
- **Streams start from primed heads.** An intro and its loop link for an automatic handoff that the
  mixer makes seamless. The intro can be any length; it just needs to be primed.
- **One-shots: `hx_sfx_play` allocates, and the 65816 evicts** when it needs a voice back. Every
  voice's volume and pan can change every frame.
- **No compiler fork.** Making `816-tcc` honour `regparm` would save about 50 cycles a call and
  isn't worth maintaining.

## Open

Nothing at the API level. Register addresses, record layouts and the pan law are fixed by the
tasks that build them.
