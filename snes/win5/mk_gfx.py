# win5's folders, made from the templates: gfx isn't kept in the repo. One area:
# a pack of two zones with different tilemaps, and a zone with a pack of its own
# in the other VRAM layout, with a BG3 layer. Needs Pillow.
import os, shutil
from PIL import Image

D = os.path.dirname(os.path.abspath(__file__))
T = os.path.join(D, "..", "..", "devkit", "templates")
g = os.path.join(D, "gfx")
if os.path.exists(g):
    shutil.rmtree(g)
city = os.path.join(g, "areas", "city")
os.makedirs(city)
town = os.path.join(T, "maps", "gfx", "maps", "town")
shutil.copytree(os.path.join(T, "maps", "gfx", "chars"), os.path.join(g, "chars"))
shutil.copytree(os.path.join(T, "maps", "gfx", "actors"), os.path.join(g, "actors"))

# the pack: all but the layers
pack = os.path.join(city, "town")
os.makedirs(pack)
for f in os.listdir(town):
    if f not in ("bg1.png", "bg2.png"):
        shutil.copy(os.path.join(town, f), pack)

# streets: the whole town
streets = os.path.join(city, "streets")
os.makedirs(streets)
for f in ("bg1.png", "bg2.png"):
    shutil.copy(os.path.join(town, f), streets)

# north: a piece of it, so another size of tilemap on the same tiles
north = os.path.join(city, "north")
os.makedirs(north)
for f in ("bg1.png", "bg2.png"):
    Image.open(os.path.join(town, f)).crop((768, 512, 768 + 64 * 16, 512 + 48 * 16)).save(os.path.join(north, f))
open(os.path.join(north, "zone.txt"), "w", newline="\n").write("room 0 0 64 48\nroom 8 4 30 20\n")

# harbor: the zone template's map, a pack of its own
shutil.copytree(os.path.join(T, "zone", "gfx", "maps", "zone"), os.path.join(city, "harbor"))

open(os.path.join(city, "area.txt"), "w", newline="\n").write("""pack town
zone streets pack=town music=theme.wav,battle.wav,midboss.wav,boss.wav
zone north pack=town music=theme.wav
zone harbor music=harbor.wav
file hero.chr
""")
