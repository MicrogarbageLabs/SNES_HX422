# win6's folders, made from the templates: gfx isn't kept in the repo. win5's
# area, with exits and hooks, and a second area to reach. Needs Pillow.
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
open(os.path.join(north, "zone.txt"), "w", newline="\n").write("""room 0 0 64 48
room 8 4 30 20
exit 20 6 1 20 room
exit 32 6 1 20 room0
exit 10 6 1 24 streets
""")
open(os.path.join(streets, "zone.txt"), "w", newline="\n").write("""exit 66 40 1 20 north
exit 56 40 1 20 harbor
exit 58 56 7 1 far
exit 58 44 7 1 locked
""")

# harbor: the zone template's map, a pack of its own
shutil.copytree(os.path.join(T, "zone", "gfx", "maps", "zone"), os.path.join(city, "harbor"))
open(os.path.join(city, "harbor", "zone.txt"), "w", newline="\n").write("exit 20 6 1 16 streets\nexit 10 6 1 16 streets\n")

open(os.path.join(city, "area.txt"), "w", newline="\n").write("""pack town
zone streets pack=town music=theme.wav,battle.wav,midboss.wav,boss.wav
zone north pack=town music=theme.wav
zone harbor music=harbor.wav
hook north zone=north at=13,18 face=right fade
hook harbor zone=harbor at=15,12
hook far area=far.hxa zone=0 at=15,12 fade
hook locked zone=north room=1 at=26,12 face=up fade
hook room room=1 at=26,12 fade
hook streets zone=streets at=61,50 fade
hook room0 room=0 at=26,14
hook t_north zone=north at=13,18
hook t_room room=1 at=26,12
hook t_far area=far.hxa zone=0 at=15,12
hook t_gone area=nothere.hxa zone=0 at=1,1
file hero.chr
""")

# the other area: the harbor's map on its own
far = os.path.join(g, "areas", "far")
os.makedirs(far)
shutil.copytree(os.path.join(T, "zone", "gfx", "maps", "zone"), os.path.join(far, "cove"))
open(os.path.join(far, "cove", "zone.txt"), "w", newline="\n").write("exit 20 6 1 16 home\nexit 10 6 1 16 home\n")
open(os.path.join(far, "area.txt"), "w", newline="\n").write("""zone cove music=harbor.wav
hook home area=city.hxa zone=0 at=61,50 fade
hook t_home area=city.hxa zone=0 at=61,50
file hero.chr
""")
