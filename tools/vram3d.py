# tools/vram3d.py: check the 3D core's VRAM layout (docs/3d-core.md). Public domain (CC0).
# One static tilemap for BG1 and BG3, both parities; the flip moves the two char bases.

TILES = 720                 # 30 x 24
B1, B3 = 32, 16             # bytes a tile: BG1 4bpp, BG3 2bpp
OFF = 512                   # odd frames' tile numbers are slot - 512
POOL = OFF + TILES          # slots 0 .. 1231
SHARED = range(OFF, TILES)  # in both frames: written in the flip window
WINDOW = 11450              # bytes, a 70-line blanked window (62 lines measured 10,135)
SIPHON = 24 * 192           # bytes a TV frame, the HDMA siphon

P1, P3, MAP = 0x0000, 0xA000, 0xF000
bases = {"even": (P1, P3, 0), "odd": (P1 + B1 * OFF, P3 + B3 * OFF, OFF)}
ok = True
def check(cond, msg):
    global ok
    print(("OK   " if cond else "FAIL ") + msg)
    ok &= cond

for name, (b1, b3, o) in bases.items():
    check(b1 % 8192 == 0, f"{name}: BG1 base ${b1:04X} on an 8 KB step (BG12NBA nibble {b1 // 8192})")
    check(b3 % 8192 == 0, f"{name}: BG3 base ${b3:04X} on an 8 KB step (BG34NBA nibble {b3 // 8192})")
    slots = range(o, o + TILES)
    tmax = max(s - o for s in slots)
    check(0 <= min(s - o for s in slots) and tmax <= 1023, f"{name}: tile numbers 0..{tmax} fit 10 bits")
    # tile t (= screen position) reaches its slot in both layers
    for t in range(TILES):
        s = o + t
        assert b1 + B1 * t == P1 + B1 * s and b3 + B3 * t == P3 + B3 * s

end1, end3 = P1 + B1 * POOL, P3 + B3 * POOL
regions = [("BG1 pool", P1, end1), ("BG3 pool", P3, end3), ("tilemap", MAP, MAP + 2048)]
for i, (n, a, e) in enumerate(regions):
    check(e <= 0x10000, f"{n} ${a:04X}-${e - 1:04X} inside 64 KB")
    for m, a2, e2 in regions[i + 1:]:
        check(e <= a2 or e2 <= a, f"{n} and {m} don't overlap")
check(MAP % 2048 == 0, f"tilemap ${MAP:04X} on a 2 KB step (BG1SC = BG3SC = ${(MAP // 2048) << 2:02X})")

even, odd = set(range(0, TILES)), set(range(OFF, OFF + TILES))
check(even & odd == set(SHARED), f"the frames share slots {OFF}..{TILES - 1} only ({len(SHARED)} tiles)")

shared_b = len(SHARED) * (B1 + B3)
check(shared_b <= WINDOW, f"the shared slots fit the flip window: {shared_b} of {WINDOW} B")
rest_b = (TILES - len(SHARED)) * (B1 + B3)
cap = 2 * WINDOW + 3 * SIPHON
check(rest_b <= cap, f"the rest fits two windows and three siphons: {rest_b} of {cap} B")
nosiph = 2 * WINDOW + (WINDOW - shared_b)
print(f"     (without the siphon: {rest_b} of {nosiph} B: {'fits' if rest_b <= nosiph else 'short by %d' % (rest_b - nosiph)})")

used = (end1 - P1) + (end3 - P3) + 2048
print(f"     VRAM used {used} B, free {65536 - used} B "
      f"(${end1:04X}-${P3 - 1:04X}, ${end3:04X}-${MAP - 1:04X}, ${MAP + 2048:04X}-$FFFF, + map rows 24-31)")
print("ALL OK" if ok else "FAILED")
