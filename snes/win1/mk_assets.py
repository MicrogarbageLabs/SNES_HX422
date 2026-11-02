# win1's test data, too big to keep in the repo: writes assets\w1.bin and assets\big.bin
import os, struct
D = os.path.join(os.path.dirname(os.path.abspath(__file__)), "assets")
os.makedirs(D, exist_ok=True)
open(os.path.join(D, "w1.bin"), "wb").write(b"".join(struct.pack("<H", i ^ 0xA5C3) for i in range(0x8000)))
big = bytearray(0x200000)
struct.pack_into("<H", big, 0, 0xCAFE)
struct.pack_into("<H", big, 0x1FFFFE, 0xBEEF)
open(os.path.join(D, "big.bin"), "wb").write(big)
