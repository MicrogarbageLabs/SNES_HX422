# win4's folders, made from the maps template: gfx and assets aren't kept in the repo
import os, shutil
D = os.path.dirname(os.path.abspath(__file__))
T = os.path.join(D, "..", "..", "devkit", "templates", "maps", "gfx")
g = os.path.join(D, "gfx")
if os.path.exists(g):
    shutil.rmtree(g)
os.makedirs(os.path.join(g, "areas", "city"))
shutil.copytree(os.path.join(T, "chars"), os.path.join(g, "chars"))
shutil.copytree(os.path.join(T, "actors"), os.path.join(g, "actors"))
for z in ("streets", "north"):
    shutil.copytree(os.path.join(T, "maps", "town"), os.path.join(g, "areas", "city", z))
open(os.path.join(g, "areas", "city", "area.txt"), "w", newline="\n").write(
    "zone streets music=theme.wav,battle.wav,midboss.wav,boss.wav\nzone north music=theme.wav\nfile hero.chr\n")
os.makedirs(os.path.join(D, "assets"), exist_ok=True)
for i in range(1, 7):
    a = os.path.join(g, "areas", "a%d" % i)
    os.makedirs(a)
    open(os.path.join(a, "area.txt"), "w", newline="\n").write("file mark%d.bin\n" % i)
    open(os.path.join(D, "assets", "mark%d.bin" % i), "wb").write(bytes([0x40 + i]) * 16)
