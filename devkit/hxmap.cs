/*
 * hxmap.cs -- the map tool's work: an area's PNGs into one .hxm file, and
 * the dialogue box's fonts, faces and scripts.
 * hx-map.ps1 compiles this with what comes with Windows. docs\map-format.md
 * has the file format and the art rules.
 *
 * Public domain (CC0). No warranty.
 */
using System;
using System.Collections.Generic;
using System.Drawing;
using System.Drawing.Imaging;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;

public class HxMapException : Exception {
    public HxMapException(string m) : base(m) { }
}

public class HxImage {
    public string Name;
    public int W, H;
    public byte[] Px;       // colour indices
    public Color[] Pal;

    public static HxImage Load(string path) {
        using (Bitmap b = new Bitmap(path)) {
            int bpp;
            if (b.PixelFormat == PixelFormat.Format8bppIndexed) bpp = 8;
            else if (b.PixelFormat == PixelFormat.Format4bppIndexed) bpp = 4;
            else if (b.PixelFormat == PixelFormat.Format1bppIndexed) bpp = 1;
            else throw new HxMapException(Path.GetFileName(path) + ": it must be an indexed PNG");
            HxImage m = new HxImage();
            m.Name = Path.GetFileName(path);
            m.W = b.Width;
            m.H = b.Height;
            m.Px = new byte[m.W * m.H];
            m.Pal = b.Palette.Entries;
            BitmapData d = b.LockBits(new Rectangle(0, 0, m.W, m.H), ImageLockMode.ReadOnly, b.PixelFormat);
            try {
                byte[] row = new byte[Math.Abs(d.Stride)];
                for (int y = 0; y < m.H; y++) {
                    Marshal.Copy(new IntPtr(d.Scan0.ToInt64() + y * d.Stride), row, 0, row.Length);
                    for (int x = 0; x < m.W; x++) {
                        int v;
                        if (bpp == 8) v = row[x];
                        else if (bpp == 4) v = (row[x >> 1] >> ((x & 1) == 0 ? 4 : 0)) & 15;
                        else v = (row[x >> 3] >> (7 - (x & 7))) & 1;
                        m.Px[y * m.W + x] = (byte) v;
                    }
                }
            } finally { b.UnlockBits(d); }
            return m;
        }
    }
}

public class HxTile {
    public byte[] Nib = new byte[256];     // the 16x16's colours, 0-15
    public int Pal;                        // -1: nothing but colour 0
    public bool Empty { get { return Pal < 0; } }
    public string Key { get { return Encoding.ASCII.GetString(Nib); } }

    public static HxTile Cut(HxImage m, int px, int py) {
        HxTile t = new HxTile();
        t.Pal = -1;
        for (int y = 0; y < 16; y++)
            for (int x = 0; x < 16; x++) {
                int v = m.Px[(py + y) * m.W + px + x];
                if (v >= 128) throw new HxMapException(m.Name + ": colour " + v + " at (" + (px + x) + "," + (py + y) + "): the backgrounds have 128, 8 palettes of 16");
                t.Nib[y * 16 + x] = (byte) (v & 15);
                if ((v & 15) == 0) continue;       // see-through, in every palette
                if (t.Pal >= 0 && t.Pal != v >> 4)
                    throw new HxMapException(m.Name + ": the 16x16 at (" + px + "," + py + ") uses palettes " + t.Pal + " and " + (v >> 4) + ": a tile has one");
                t.Pal = v >> 4;
            }
        return t;
    }

    public HxTile Flip(bool h, bool v) {
        HxTile t = new HxTile();
        t.Pal = Pal;
        for (int y = 0; y < 16; y++)
            for (int x = 0; x < 16; x++)
                t.Nib[y * 16 + x] = Nib[(v ? 15 - y : y) * 16 + (h ? 15 - x : x)];
        return t;
    }

    // Written where a 16x16 tile's four 8x8s sit: top left at off, the next
    // 32 bytes on, and the lower two a row of 16 characters (512 bytes) after.
    public void Write(byte[] o, int off) {
        for (int q = 0; q < 4; q++) {
            int c = off + (q & 1) * 32 + (q >> 1) * 512;
            for (int y = 0; y < 8; y++) {
                int p0 = 0, p1 = 0, p2 = 0, p3 = 0;
                for (int x = 0; x < 8; x++) {
                    int v = Nib[(y + (q >> 1) * 8) * 16 + x + (q & 1) * 8];
                    p0 |= (v & 1) << (7 - x);
                    p1 |= ((v >> 1) & 1) << (7 - x);
                    p2 |= ((v >> 2) & 1) << (7 - x);
                    p3 |= ((v >> 3) & 1) << (7 - x);
                }
                o[c + y * 2] = (byte) p0;
                o[c + y * 2 + 1] = (byte) p1;
                o[c + 16 + y * 2] = (byte) p2;
                o[c + 17 + y * 2] = (byte) p3;
            }
        }
    }
}

// Collision, baked for the runtime to look up. Everything solid is first grown
// by the footprint, an oval around a body's feet, so a body is one point: if
// that point is outside the grown shapes, the whole oval is clear. Every cell
// with something solid after that gets a cell type, which is its solid pixels
// with those of the 8 cells around it, so a wall knows it's a wall and a corner
// knows it's a corner. A type has two 256-byte pages, by y << 4 | x. Each pixel's byte is 0 if it's
// free, or what to add to the other axis when a move is blocked there, in 13.3:
// horizontal for a blocked vertical move, vertical for a blocked horizontal one.
// $80 is solid with nothing to add.
public class HxShape {
    public const int None = 0x80;
    const int Reach = 5;                   // how far past the nearest free pixel to look
    const int Flat = 0;                    // a slope this slight (of 7) is a flat wall
    const int Speed = 16;                  // the slide's speed: 2 pixels a frame, in 13.3
    const int Least = 4;                   // half a pixel a frame, so a glance still creeps
    const int Clip = 3;                    // clip a corner by this much and ease around it
    const int Ease = 8;                    // at a pixel a frame

    static int Side(int n, bool freeUp, bool freeDown) {
        if (n != 0) {
            int v = Math.Max(Least, Speed * Math.Abs(n) / 8);
            return n > 0 ? v : -v;
        }
        if (freeUp) return Ease;
        if (freeDown) return -Ease;
        return 0;
    }

    // region: 48x48, this cell in the middle
    public static void Bake(bool[] region, byte[] outH, byte[] outV) {
        for (int y = 0; y < 16; y++)
            for (int x = 0; x < 16; x++) {
                int rx = x + 16, ry = y + 16;
                if (!region[ry * 48 + rx]) continue;
                double best = double.MaxValue;
                for (int v = 0; v < 48; v++)
                    for (int u = 0; u < 48; u++) {
                        if (region[v * 48 + u]) continue;
                        double d = Math.Sqrt((u - rx) * (u - rx) + (v - ry) * (v - ry));
                        if (d < best) best = d;
                    }
                if (best == double.MaxValue) { outH[y * 16 + x] = None; outV[y * 16 + x] = None; continue; }
                double gx = 0, gy = 0;
                for (int v = 0; v < 48; v++)
                    for (int u = 0; u < 48; u++) {
                        if (region[v * 48 + u]) continue;
                        double d = Math.Sqrt((u - rx) * (u - rx) + (v - ry) * (v - ry));
                        if (d > best + Reach) continue;
                        gx += (u - rx) / (d * d * d);
                        gy += (v - ry) / (d * d * d);
                    }
                double len = Math.Sqrt(gx * gx + gy * gy);
                int nx = 0, ny = 0;
                if (len > 0) {
                    nx = (int) Math.Round(gx / len * 7);
                    ny = (int) Math.Round(gy / len * 7);
                }
                if (Math.Abs(nx) <= Flat) nx = 0;
                if (Math.Abs(ny) <= Flat) ny = 0;
                // a corner clipped by a few pixels has free space just along it
                bool right = false, left = false, down = false, up = false;
                for (int k = 1; k <= Clip; k++) {
                    right |= !region[ry * 48 + rx + k];
                    left |= !region[ry * 48 + rx - k];
                    down |= !region[(ry + k) * 48 + rx];
                    up |= !region[(ry - k) * 48 + rx];
                }
                int h = Side(nx, right, left), w = Side(ny, down, up);
                outH[y * 16 + x] = h == 0 ? (byte) None : (byte) h;
                outV[y * 16 + x] = w == 0 ? (byte) None : (byte) w;
            }
    }

    // A cell's pixels where a body's feet can't go. region: 48x48, this cell in
    // the middle. The oval's bottom edge is footUp pixels above the feet
    public static bool[] Grow(bool[] region, int footW, int footH, int footUp) {
        double rx = footW / 2.0, ry = footH / 2.0;
        List<int> ox = new List<int>(), oy = new List<int>();
        for (int j = -footH; j <= 0; j++)
            for (int i = -footW; i <= footW; i++) {
                double u = (i + 0.5) / rx, v = (j + ry - 0.5) / ry;
                if (u * u + v * v <= 1) { ox.Add(i); oy.Add(j - footUp); }
            }
        bool[] o = new bool[256];
        for (int y = 0; y < 16; y++)
            for (int x = 0; x < 16; x++)
                for (int n = 0; n < ox.Count; n++)
                    if (region[(y + 16 + oy[n]) * 48 + x + 16 + ox[n]]) { o[y * 16 + x] = true; break; }
        return o;
    }

    public static bool[] Flip(bool[] m, bool h, bool v) {
        bool[] o = new bool[256];
        for (int y = 0; y < 16; y++)
            for (int x = 0; x < 16; x++)
                o[y * 16 + x] = m[(v ? 15 - y : y) * 16 + (h ? 15 - x : x)];
        return o;
    }
}

public struct HxUse {
    public int Tile;
    public bool H, V;
    public HxUse(int t, bool h, bool v) { Tile = t; H = h; V = v; }
}

public class HxAnim {
    public string Name;
    public int[] Holds;                    // vblanks each frame shows
    public List<HxTile[]> Slots = new List<HxTile[]>();     // for each tile: its frames
    public List<int> Placed = new List<int>();              // the animated slots it took
    public int Cycle { get { int s = 0; foreach (int h in Holds) s += h; return s; } }
}

// An animation as the game plays it: its own timeline, and the DMAs of a frame,
// on one of four turns. Holds count turns of its own, each 4 vblanks
public class HxAnimBake {
    public List<int[]> Spans = new List<int[]>();       // offset in the block, offset in a frame, bytes
    public List<byte[]> Frames = new List<byte[]>();    // each different frame once
    public List<int> Frame = new List<int>(), Hold = new List<int>();
    public int Bytes, LargeBytes, Bank, Index;
    public long[] FrameAt;
    public int Cost { get { return Bytes + HxMap.DmaCost * Spans.Count; } }
}

// A character sheet: 16x24 frames, left to right then down, 192 bytes each in
// the three rows of two 8x8s that hx_map_char sends. Colour 0 is see-through.
public class HxChars {
    public static string Build(string png, string outChr, string outPal) {
        HxImage m = HxImage.Load(png);
        if (m.W % 16 != 0 || m.H % 24 != 0) throw new HxMapException(m.Name + ": " + m.W + "x" + m.H + " isn't whole frames of 16x24");
        int frames = (m.W / 16) * (m.H / 24);
        if (frames > 341) throw new HxMapException(m.Name + ": more than the 341 frames that fit in a bank");
        byte[] o = new byte[frames * 192];
        for (int f = 0; f < frames; f++) {
            int fx = (f % (m.W / 16)) * 16, fy = (f / (m.W / 16)) * 24;
            for (int cy = 0; cy < 3; cy++)
                for (int cx = 0; cx < 2; cx++) {
                    int c = f * 192 + cy * 64 + cx * 32;
                    for (int y = 0; y < 8; y++) {
                        int p0 = 0, p1 = 0, p2 = 0, p3 = 0;
                        for (int x = 0; x < 8; x++) {
                            int v = m.Px[(fy + cy * 8 + y) * m.W + fx + cx * 8 + x];
                            if (v > 15) throw new HxMapException(m.Name + ": a character has 16 colours, and this uses colour " + v);
                            p0 |= (v & 1) << (7 - x);
                            p1 |= ((v >> 1) & 1) << (7 - x);
                            p2 |= ((v >> 2) & 1) << (7 - x);
                            p3 |= ((v >> 3) & 1) << (7 - x);
                        }
                        o[c + y * 2] = (byte) p0;
                        o[c + y * 2 + 1] = (byte) p1;
                        o[c + 16 + y * 2] = (byte) p2;
                        o[c + 17 + y * 2] = (byte) p3;
                    }
                }
        }
        File.WriteAllBytes(outChr, o);
        byte[] p = new byte[32];
        for (int i = 0; i < 16 && i < m.Pal.Length; i++) {
            Color c = m.Pal[i];
            int v = (c.R >> 3) | ((c.G >> 3) << 5) | ((c.B >> 3) << 10);
            p[i * 2] = (byte) v;
            p[i * 2 + 1] = (byte) (v >> 8);
        }
        File.WriteAllBytes(outPal, p);
        // the actor engine's frames for a character's pieces, no masks: a 16x16
        // on its feet, then two 8x8s side by side
        File.WriteAllBytes(Path.ChangeExtension(outChr, ".frm"), new byte[] {
            16, 16, 0, 0xF8, 0xF0, 0xF8, 0xF0, 0,
            8, 8, 0, 0xF8, 0xF8, 0xF8, 0xF8, 0,
            8, 8, 0, 0, 0xF8, 0, 0xF8, 0 });
        return m.Name + ": " + frames + " frames, " + o.Length + " bytes";
    }
}

// Bodies against bodies. Three 16 KB tables by (dy + 64) * 128 + dx + 64, for dx
// and dy from -64 to 63 pixels, from the other body to this one: the distance,
// sqrt(dx^2 + dy^2), then what to add to x when a vertical move is blocked,
// and to y when a horizontal one is, in 13.3. The same slide as the map's.
public class HxBodies {
    const int Speed = 16, Least = 4;

    static int Side(double n) {
        int k = (int) Math.Round(n * 7);
        if (k == 0) return 0;
        int v = Math.Max(Least, Speed * Math.Abs(k) / 8);
        return k > 0 ? v : -v;
    }

    public static void Build(string outFile) {
        byte[] o = new byte[3 * 0x4000];
        for (int dy = -64; dy < 64; dy++)
            for (int dx = -64; dx < 64; dx++) {
                int i = (dy + 64) * 128 + dx + 64;
                double d = Math.Sqrt(dx * dx + dy * dy);
                o[i] = (byte) Math.Min(255, (int) Math.Round(d));
                if (d == 0) continue;
                // Dead centre has no side to slide to, and two characters on
                // one row is common, so they pick: each keeps to its own right
                int h = Side(dx / d), w = Side(dy / d);
                if (dx == 0) h = dy > 0 ? -Speed / 2 : Speed / 2;
                if (dy == 0) w = dx > 0 ? Speed / 2 : -Speed / 2;
                o[0x4000 + i] = (byte) h;
                o[0x8000 + i] = (byte) w;
            }
        File.WriteAllBytes(outFile, o);
    }
}

// A group of colours animated together: a BG3 palette, or whatever else there is
public class HxPalGroup {
    public List<int[]> Cycles = new List<int[]>(), Sparkles = new List<int[]>();
    public Dictionary<int, List<int[]>> Seqs = new Dictionary<int, List<int[]>>();
    public List<int[]> States = new List<int[]>();
    public List<int> Frame = new List<int>(), Hold = new List<int>();
    public int First = 128, Last = -1, Bytes;
    public long Total = 1, OffStates, OffSteps;

    static int Gcd(int a, int b) { while (b != 0) { int t = a % b; a = b; b = t; } return a; }

    static int Mix(int a, int b, int num, int den) {
        int o = 0;
        for (int sh = 0; sh < 15; sh += 5) {
            int x = (a >> sh) & 31, y = (b >> sh) & 31;
            o |= ((x + (y - x) * num / den) & 31) << sh;
        }
        return o;
    }

    public void Bake(int[] baseCol) {
        foreach (int[] q in Cycles) {
            First = Math.Min(First, q[0]); Last = Math.Max(Last, q[1]);
            int per = (q[1] - q[0] + 1) * q[2];
            Total = Total / Gcd((int) (Total % per), per) * per;
        }
        foreach (int[] q in Sparkles) {
            First = Math.Min(First, q[0]); Last = Math.Max(Last, q[0]);
            Total = Total / Gcd((int) (Total % q[2]), q[2]) * q[2];
        }
        foreach (KeyValuePair<int, List<int[]>> q in Seqs) {
            int per = 0;
            foreach (int[] f in q.Value) per += f[0] + f[1];
            int n = q.Value[0].Length - 2;
            First = Math.Min(First, q.Key); Last = Math.Max(Last, q.Key + n - 1);
            Total = Total / Gcd((int) (Total % per), per) * per;
        }
        if (Total > 2000000) throw new HxMapException("a palette cycle is past 2,000,000 vblanks: shorten one");
        Bytes = (Last - First + 1) * 2;
        Dictionary<string, int> at = new Dictionary<string, int>();
        string last = null;
        for (long t = 0; t < Total; t++) {
            int[] now = new int[128];
            Array.Copy(baseCol, now, 128);
            foreach (KeyValuePair<int, List<int[]>> q in Seqs) {
                List<int[]> fr = q.Value;
                int per = 0;
                foreach (int[] f in fr) per += f[0] + f[1];
                int at2 = (int) (t % per), idx = 0;
                while (at2 >= fr[idx][0] + fr[idx][1]) { at2 -= fr[idx][0] + fr[idx][1]; idx++; }
                int[] cur = fr[idx], prev = fr[(idx + fr.Count - 1) % fr.Count];
                for (int i = 0; i < cur.Length - 2; i++)
                    now[q.Key + i] = at2 < cur[1] ? Mix(prev[2 + i], cur[2 + i], at2 + 1, cur[1] + 1) : cur[2 + i];
            }
            foreach (int[] q in Cycles) {
                int n = q[1] - q[0] + 1, st = (int) ((t / q[2]) % n);
                for (int i = 0; i < n; i++) now[q[0] + i] = baseCol[q[0] + (i + st) % n];
            }
            foreach (int[] q in Sparkles) {
                int ph = (int) (t % q[2]), hold = q[3], fade = q[4];
                // a rise, the hold, then a fall, from whatever the colour was
                if (ph < fade) now[q[0]] = Mix(now[q[0]], q[1], ph + 1, fade + 1);
                else if (ph < fade + hold) now[q[0]] = q[1];
                else if (ph < fade + hold + fade) now[q[0]] = Mix(q[1], now[q[0]], ph - fade - hold + 1, fade + 1);
            }
            StringBuilder k = new StringBuilder();
            for (int i = First; i <= Last; i++) k.Append(now[i]).Append(',');
            string key = k.ToString();
            if (key == last) { Hold[Hold.Count - 1]++; continue; }
            last = key;
            int index;
            if (!at.TryGetValue(key, out index)) {
                index = States.Count;
                at[key] = index;
                States.Add(now);
            }
            Frame.Add(index);
            Hold.Add(1);
        }
        // the end can match the start: one timeline entry would do, but it's harmless
    }
}

// One tilemap, built against a pack
public class HxZoneOut {
    public string Dir, Name = "";
    public string[] Music = new string[4];
    public int Width, Height;
    public bool Has1, Has2;
    public int[] C1, C2, C3;
    public byte[] Collide;
    public List<int[]> Rooms = new List<int[]>();
    public List<int> RoomLines = new List<int>();
    public List<int[]> Exits = new List<int[]>();      // x, y, width, height, in cells
    public List<string> ExitHooks = new List<string>();
    public List<int> ExitLines = new List<int>();
    public byte[] ExitMap;                     // a byte a cell: its hook, 0 for none
    public int[] Meta;                         // each cell's metatile
    public long Hdr, OffMap, OffRooms, End;
    public long MapBytes { get { return Width * (long) Height * 2; } }
}

// Where a hook goes. The game gets it as a number: the first hook line is 1
public class HxHook {
    public string Name, Area, Zone;
    public int Room = -1, X = -1, Y = -1, Face, Fade, Line;
}

// Where sections go. Loose, every section that has to start a bank starts one
// and the rest follow, as a .hxm is laid out. Tight (a .hxa), what fits in a gap
// a bank-aligned section left goes there.
public class HxPlace {
    public long Top;
    public bool Tight;
    List<long[]> gaps = new List<long[]>();
    public HxPlace(bool tight) { Tight = tight; }
    static long NextBank(long a) { return (a + 0xFFFF) & ~0xFFFFL; }
    public long Take(long n) { long at = Top; Top += n; return at; }
    public long Bank(long n) {
        long a = NextBank(Top);
        if (Tight && a > Top) gaps.Add(new long[] { Top, a });
        Top = a + n;
        return a;
    }
    // doesn't cross a bank: 64 KB at most
    public long NoCross(long n) {
        if (Tight)
            for (int i = 0; i < gaps.Count; i++) {
                long a = gaps[i][0];
                if ((a & 0xFFFF) + n > 0x10000) a = NextBank(a);
                if (a + n <= gaps[i][1]) {
                    gaps[i][0] = a + n;
                    return a;
                }
            }
        if ((Top & 0xFFFF) + n > 0x10000) {
            long a = NextBank(Top);
            if (Tight) gaps.Add(new long[] { Top, a });
            Top = a;
        }
        return Take(n);
    }
    // a section of a tilemap: anywhere under a bank's size, or on banks
    public long Fit(long n) { return !Tight || n > 0x10000 ? Bank(n) : NoCross(n); }
}

public class HxMap {
    public const int MaxTiles = 232;
    public const int MaxZoneTiles = 295;   // 63 + 167 + 64, and the empty tile
    const int AnimId = 2000;               // a tile's number here, before it's placed
    public const int MaxAnim = 24;
    public const int FirstAnim = 232;
    public const int BlockRowBytes = 1024;
    public const int DmaCost = 26;         // what setting up a DMA takes from vblank, in bytes
    public const int BankBudget = 3098;    // what a turn's animations may cost: the 3 KB block and a DMA

    public List<string> Log = new List<string>();
    string dir;
    Color?[] pal = new Color?[128];
    string[] palFrom = new string[128];

    List<HxTile> tiles = new List<HxTile>();
    Dictionary<string, HxUse> known = new Dictionary<string, HxUse>();
    List<HxAnim> anims = new List<HxAnim>();
    List<HxTile[]> animSlots = new List<HxTile[]>();
    bool zone;                             // the 64 + 192 + 64 layout, not one shared 256
    List<int[]> cycles = new List<int[]>();     // first, last, hold
    List<int[]> sparkles = new List<int[]>();   // colour, BGR555, every, hold, fade
    Dictionary<int, List<int[]>> palSeqs = new Dictionary<int, List<int[]>>();  // by first colour: hold, fade, colours
    int[] attr = new int[AnimId + 32];
    bool[][] maskOf = new bool[AnimId + 32][];
    int[] gOf = new int[AnimId + 32];      // where each tile goes: see Place
    List<HxTile> tiles3 = new List<HxTile>();
    Dictionary<string, HxUse> known3 = new Dictionary<string, HxUse>();
    int footW = 12, footH = 8, footUp = 0;
    const int MaxRooms = 256;
    List<byte[]> pagesH = new List<byte[]>(), pagesV = new List<byte[]>();
    Dictionary<string, int> pageAt = new Dictionary<string, int>();
    public List<HxZoneOut> Zones = new List<HxZoneOut>();
    public const int MaxMeta = 8192;       // a bank of 8-byte records
    List<int[]> metas = new List<int[]>(); // BG1, BG2, BG3 entries, collision type, attribute, action
    Dictionary<string, int> metaAt = new Dictionary<string, int>();
    int blockLen, holdsRounded, animSteps, chrLen, offPal, offChr;
    long offBlock, offAnims, offH, offV, offMetaA, offMetaB, palAt, animBytes, palBytes, frameBytes;
    byte[] firstBlock;
    List<HxAnimBake> bakes;
    int[] bankCount;
    List<HxPalGroup> palList;
    int cellsSeen, cellsEmpty, flipsSaved;

    static int Gcd(int a, int b) { while (b != 0) { int t = a % b; a = b; b = t; } return a; }

    HxImage Open(string file) {
        string p = Path.Combine(dir, file);
        if (!File.Exists(p)) throw new HxMapException("no " + file);
        HxImage m = HxImage.Load(p);
        for (int i = 0; i < m.Px.Length; i++) {
            int v = m.Px[i];
            if (v >= 128 || (v & 15) == 0) continue;
            Color c = m.Pal[v];
            if (pal[v] == null) { pal[v] = c; palFrom[v] = m.Name; }
            else if (pal[v].Value.ToArgb() != c.ToArgb())
                throw new HxMapException("colour " + v + " differs between " + palFrom[v] + " and " + m.Name + ": every PNG of an area shares one palette");
        }
        return m;
    }

    void Remember(HxTile t, int index) {
        string k;
        k = t.Key; if (!known.ContainsKey(k)) known[k] = new HxUse(index, false, false);
        k = t.Flip(true, false).Key; if (!known.ContainsKey(k)) known[k] = new HxUse(index, true, false);
        k = t.Flip(false, true).Key; if (!known.ContainsKey(k)) known[k] = new HxUse(index, false, true);
        k = t.Flip(true, true).Key; if (!known.ContainsKey(k)) known[k] = new HxUse(index, true, true);
    }

    // "anim water.png size=32x16 fps=6" or "... holds=8,12,6,10"
    void ReadAnim(string[] w, int line) {
        if (w.Length < 3) throw new HxMapException("map.txt line " + line + ": anim <png> [size=WxH] fps=<n> or holds=<a,b,...>");
        HxImage m = Open(w[1]);
        int fw = 16, fh = 16;
        int fps = 0;
        int[] holds = null;
        for (int i = 2; i < w.Length; i++) {
            if (w[i].StartsWith("size=")) {
                string[] s = w[i].Substring(5).Split('x');
                if (s.Length != 2 || !int.TryParse(s[0], out fw) || !int.TryParse(s[1], out fh))
                    throw new HxMapException("map.txt line " + line + ": size=WxH");
            } else if (w[i].StartsWith("fps=")) {
                if (!int.TryParse(w[i].Substring(4), out fps) || fps < 1 || fps > 60)
                    throw new HxMapException("map.txt line " + line + ": fps is 1 to 60");
            } else if (w[i].StartsWith("holds=")) {
                string[] s = w[i].Substring(6).Split(',');
                holds = new int[s.Length];
                for (int j = 0; j < s.Length; j++)
                    if (!int.TryParse(s[j], out holds[j]) || holds[j] < 1)
                        throw new HxMapException("map.txt line " + line + ": holds are vblanks, 1 or more");
            } else throw new HxMapException("map.txt line " + line + ": what's " + w[i] + "?");
        }
        if (fw <= 0 || fh <= 0 || fw % 16 != 0 || fh % 16 != 0) throw new HxMapException("map.txt line " + line + ": an animation's size is in 16s");
        if (m.W % fw != 0 || m.H % fh != 0) throw new HxMapException(m.Name + ": " + m.W + "x" + m.H + " isn't whole frames of " + fw + "x" + fh);
        int frames = (m.W / fw) * (m.H / fh);
        if (holds == null) {
            if (fps == 0) throw new HxMapException("map.txt line " + line + ": give fps= or holds=");
            holds = new int[frames];
            int hold = (60 + fps / 2) / fps;
            for (int i = 0; i < frames; i++) holds[i] = hold;
        }
        if (holds.Length != frames) throw new HxMapException(m.Name + ": " + frames + " frames and " + holds.Length + " holds");

        HxAnim a = new HxAnim();
        a.Name = m.Name;
        a.Holds = holds;
        for (int ty = 0; ty < fh / 16; ty++)
            for (int tx = 0; tx < fw / 16; tx++) {
                HxTile[] slot = new HxTile[frames];
                for (int f = 0; f < frames; f++) {
                    int fx = (f % (m.W / fw)) * fw, fy = (f / (m.W / fw)) * fh;
                    slot[f] = HxTile.Cut(m, fx + tx * 16, fy + ty * 16);
                    if (slot[f].Pal >= 0 && slot[0].Pal >= 0 && slot[f].Pal != slot[0].Pal)
                        throw new HxMapException(m.Name + ": frame " + f + " changes palette");
                }
                a.Slots.Add(slot);
            }
        anims.Add(a);
    }

    void PlaceAnims() {
        // largest first: a whole row of tiles is one DMA
        for (int i = 1; i < anims.Count; i++) {
            HxAnim m = anims[i];
            int j = i;
            for (; j > 0 && anims[j - 1].Slots.Count < m.Slots.Count; j--) anims[j] = anims[j - 1];
            anims[j] = m;
        }
        foreach (HxAnim a in anims)
            foreach (HxTile[] slot in a.Slots) {
                if (slot[0].Empty) continue;   // shows nothing on the map at rest: no way to place it
                string k = slot[0].Key;
                if (known.ContainsKey(k)) {
                    Log.Add("note: " + a.Name + " repeats a first frame already animated, so that copy is skipped");
                    continue;
                }
                if (animSlots.Count == MaxAnim)
                    throw new HxMapException("more than " + MaxAnim + " animated tiles: " + a.Name + " is past the limit");
                Remember(slot[0], AnimId + animSlots.Count);
                a.Placed.Add(animSlots.Count);
                animSlots.Add(slot);
            }
    }

    int[] MakeLayer(HxImage m, int priority) {
        if (m.W % 16 != 0 || m.H % 16 != 0) throw new HxMapException(m.Name + ": " + m.W + "x" + m.H + " isn't a multiple of 16");
        int w = m.W / 16, h = m.H / 16;
        int[] cells = new int[w * h];
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                HxTile t = HxTile.Cut(m, x * 16, y * 16);
                cellsSeen++;
                if (t.Empty) { cellsEmpty++; continue; }    // tile 0, palette 0
                string k = t.Key;
                HxUse u;
                if (!known.TryGetValue(k, out u)) {
                    int most = zone ? MaxZoneTiles : MaxTiles;
                    if (tiles.Count == most)
                        throw new HxMapException(m.Name + ": more than " + most + " different tiles, at cell (" + x + "," + y + "): the area needs fewer, or splitting");
                    u = new HxUse(tiles.Count, false, false);
                    tiles.Add(t);
                    Remember(t, u.Tile);
                } else if (u.H || u.V) flipsSaved++;
                cells[y * w + x] = Pack(u.Tile, t.Pal, priority, u.H, u.V);
            }
        return cells;
    }

    // "attr 1 solid.png": every tile in the sheet gets bit 1 in its attribute
    void ReadAttr(string[] w, int line) {
        int bits;
        string s = w.Length == 3 ? w[1] : "";
        if (s.StartsWith("0x")) { if (!int.TryParse(s.Substring(2), System.Globalization.NumberStyles.HexNumber, null, out bits)) bits = -1; }
        else if (!int.TryParse(s, out bits)) bits = -1;
        if (bits < 1 || bits > 255) throw new HxMapException("map.txt line " + line + ": attr <1-255> <png>");
        HxImage m = Open(w[2]);
        if (m.W % 16 != 0 || m.H % 16 != 0) throw new HxMapException(m.Name + ": " + m.W + "x" + m.H + " isn't a multiple of 16");
        int hit = 0, miss = 0;
        for (int y = 0; y < m.H; y += 16)
            for (int x = 0; x < m.W; x += 16) {
                HxTile t = HxTile.Cut(m, x, y);
                if (t.Empty) continue;
                HxUse u;
                if (known.TryGetValue(t.Key, out u)) { attr[u.Tile] |= bits; hit++; }
                else miss++;
            }
        Log.Add("attr " + bits + ": " + hit + " tiles from " + m.Name + (miss > 0 ? ", " + miss + " in it aren't on the map" : ""));
    }

    // "shape rock.png": the tiles in the sheet collide on their opaque pixels.
    // "shape rock.png mask=rock_mask.png": on the opaque pixels of a sheet of
    // the same layout, for when collision isn't the art
    void ReadShape(string[] w, int line) {
        if (w.Length < 2 || w.Length > 3 || (w.Length == 3 && !w[2].StartsWith("mask=")))
            throw new HxMapException("map.txt line " + line + ": shape <png> [mask=<png>]");
        HxImage m = Open(w[1]);
        HxImage k = null;
        if (w.Length == 3) {
            string p = Path.Combine(dir, w[2].Substring(5));
            if (!File.Exists(p)) throw new HxMapException("no " + w[2].Substring(5));
            k = HxImage.Load(p);
            if (k.W != m.W || k.H != m.H) throw new HxMapException(k.Name + " isn't the size of " + m.Name);
        }
        if (m.W % 16 != 0 || m.H % 16 != 0) throw new HxMapException(m.Name + ": " + m.W + "x" + m.H + " isn't a multiple of 16");
        int hit = 0, miss = 0;
        for (int y = 0; y < m.H; y += 16)
            for (int x = 0; x < m.W; x += 16) {
                HxTile t = HxTile.Cut(m, x, y);
                if (t.Empty) continue;
                HxUse u;
                if (!known.TryGetValue(t.Key, out u)) { miss++; continue; }
                bool[] solid = new bool[256];
                bool any = false;
                for (int v = 0; v < 16; v++)
                    for (int h = 0; h < 16; h++) {
                        bool s = k != null ? k.Px[(y + v) * k.W + x + h] != 0 : t.Nib[v * 16 + h] != 0;
                        solid[v * 16 + h] = s;
                        any |= s;
                    }
                if (!any) continue;
                // the sheet's block may be a flip of the tile as stored
                bool[] stored = HxShape.Flip(solid, u.H, u.V);
                if (maskOf[u.Tile] != null) {
                    bool same = true;
                    for (int i = 0; i < 256; i++) same &= maskOf[u.Tile][i] == stored[i];
                    if (!same) throw new HxMapException(m.Name + ": the tile at (" + x + "," + y + ") already has a different shape");
                }
                maskOf[u.Tile] = stored;
                hit++;
            }
        Log.Add("shapes: " + hit + " tiles from " + m.Name + (miss > 0 ? ", " + miss + " in it aren't on the map" : ""));
    }

    // A cell before the tiles have places: tile, palette, priority, flips
    static int Pack(int tile, int pal, int pri, bool h, bool v) {
        return tile | (pal << 12) | (pri << 15) | (h ? 1 << 16 : 0) | (v ? 1 << 17 : 0);
    }
    static int TileOf(int packed) { return packed & 4095; }
    static bool FlipH(int packed) { return (packed & (1 << 16)) != 0; }
    static bool FlipV(int packed) { return (packed & (1 << 17)) != 0; }

    // Slot g: the tile's place in the tile memory, in 16x16 tiles. In the world
    // layout it's the tile number for both layers. In a zone, BG2's window starts
    // at slot 0 and BG1's at slot 64, so: 0-63 BG2 only, 64-255 shared, 256-319
    // BG1 only. Slot 0 is BG2's empty tile, slot 64 BG1's, and animated tiles are
    // slots 232-255 either way, where both layers can use them.
    void Place(int bg3Rows) {
        for (int s = 0; s < 32; s++) gOf[AnimId + s] = 232 + s;
        if (!zone) { for (int t = 0; t < tiles.Count; t++) gOf[t] = t; return; }
        bool[] in1 = new bool[tiles.Count], in2 = new bool[tiles.Count];
        foreach (HxZoneOut z in Zones) {
            if (z.C1 != null) foreach (int v in z.C1) if (v != 0 && TileOf(v) < tiles.Count) in1[TileOf(v)] = true;
            if (z.C2 != null) foreach (int v in z.C2) if (v != 0 && TileOf(v) < tiles.Count) in2[TileOf(v)] = true;
        }
        Queue<int> own2 = new Queue<int>(), own1 = new Queue<int>(), shared = new Queue<int>();
        // rows 6 and 7 of BG2's own are the dialogue box's text (docs/dialogue.md)
        for (int g = 1; g < 48; g++) if ((g >> 3) < 1 || (g >> 3) > bg3Rows) own2.Enqueue(g);
        for (int g = 65; g < 232; g++) shared.Enqueue(g);
        for (int g = 256; g < 320; g++) own1.Enqueue(g);
        int nOwn1 = 0, nOwn2 = 0, nShared = 0;
        for (int t = 1; t < tiles.Count; t++) {
            Queue<int> q = in1[t] && in2[t] ? shared : in1[t] ? own1 : own2;
            if (q != shared && q.Count == 0) q = shared;
            if (q.Count == 0) throw new HxMapException("the zone's tiles don't fit: " + (tiles.Count - 1) + " different tiles, and too many of them on both layers");
            gOf[t] = q.Dequeue();
            if (q == own1) nOwn1++; else if (q == own2) nOwn2++; else nShared++;
        }
        Log.Add(nShared + " of 167 shared tiles, " + nOwn1 + " of 64 BG1, " + nOwn2 + " of " + (47 - bg3Rows * 8) + " BG2");
    }

    // what the PPU reads: this layer's number for the tile. BG1's window is 64 on
    int Hw(int packed, bool bg1) {
        if (packed == 0) return 0;
        int g = gOf[TileOf(packed)], n = zone && bg1 ? g - 64 : g;
        int ch = ((n & 7) << 1) | ((n >> 3) << 5);
        return ch | (((packed >> 12) & 7) << 10) | (((packed >> 15) & 1) << 13) | (FlipH(packed) ? 0x4000 : 0) | (FlipV(packed) ? 0x8000 : 0);
    }

    // bg3.png: 16x16 tiles of 4 colours, colours 0-15 in palettes of 4, a third
    // scrolling layer. Its tiles take rows from the head of BG2's own, past row
    // 0, where BG2's empty tile is: 16 tiles a row. The first is empty.
    public const int Bg3Char = 576;        // VRAM word $1200, in 2-bpp characters
    int[] MakeBg3(HxImage m, int width, int height) {
        if (m.W != width * 16 || m.H != height * 16) throw new HxMapException(m.Name + " isn't the size of the other layers");
        tiles3.Add(new HxTile());
        tiles3[0].Pal = -1;
        int[] cells = new int[width * height];
        for (int y = 0; y < height; y++)
            for (int x = 0; x < width; x++) {
                HxTile t = new HxTile();
                t.Pal = -1;
                for (int v = 0; v < 16; v++)
                    for (int u = 0; u < 16; u++) {
                        int i = m.Px[(y * 16 + v) * m.W + x * 16 + u];
                        if (i >= 12) throw new HxMapException(m.Name + ": colour " + i + ": BG3 has 12 here, 3 palettes of 4, and the last is the dialogue box's");
                        t.Nib[v * 16 + u] = (byte) (i & 3);
                        if ((i & 3) == 0) continue;
                        if (t.Pal >= 0 && t.Pal != i >> 2) throw new HxMapException(m.Name + ": the 16x16 at cell (" + x + "," + y + ") uses two palettes");
                        t.Pal = i >> 2;
                        if (pal[i] == null) pal[i] = m.Pal[i];
                    }
                bool h = false, w = false;
                int tile = 0, pl = 0;
                if (!t.Empty) {
                    pl = t.Pal;
                    HxUse u;
                    if (!known3.TryGetValue(t.Key, out u)) {
                        if (tiles3.Count == 80) throw new HxMapException(m.Name + ": more than 78 different tiles: BG2 gives up 5 rows of its own at most, beside the dialogue box's 2");
                        // tile 15 is the dialogue box's border
                        if (tiles3.Count == 15) { HxTile hole = new HxTile(); hole.Pal = -1; tiles3.Add(hole); }
                        u = new HxUse(tiles3.Count, false, false);
                        tiles3.Add(t);
                        string k;
                        k = t.Key; if (!known3.ContainsKey(k)) known3[k] = u;
                        k = t.Flip(true, false).Key; if (!known3.ContainsKey(k)) known3[k] = new HxUse(u.Tile, true, false);
                        k = t.Flip(false, true).Key; if (!known3.ContainsKey(k)) known3[k] = new HxUse(u.Tile, false, true);
                        k = t.Flip(true, true).Key; if (!known3.ContainsKey(k)) known3[k] = new HxUse(u.Tile, true, true);
                    }
                    tile = u.Tile; h = u.H; w = u.V;
                }
                int ch = Bg3Char + (((tile & 7) << 1) | ((tile >> 3) << 5));
                cells[y * width + x] = ch | (pl << 10) | (1 << 13) | (h ? 0x4000 : 0) | (w ? 0x8000 : 0);
            }
        return cells;
    }

    // a 2-bpp 16x16 tile: four 16-byte characters, the lower two 256 bytes on
    static void Write2(HxTile t, byte[] o, int off) {
        for (int q = 0; q < 4; q++) {
            int c = off + (q & 1) * 16 + (q >> 1) * 256;
            for (int y = 0; y < 8; y++) {
                int p0 = 0, p1 = 0;
                for (int x = 0; x < 8; x++) {
                    int v = t.Nib[(y + (q >> 1) * 8) * 16 + x + (q & 1) * 8];
                    p0 |= (v & 1) << (7 - x);
                    p1 |= ((v >> 1) & 1) << (7 - x);
                }
                o[c + y * 2] = (byte) p0;
                o[c + y * 2 + 1] = (byte) p1;
            }
        }
    }

    // every cell's solid pixels, from both layers, then a type for each
    // different neighbourhood
    void BakeCollision(HxZoneOut z) {
        int[] c1 = z.C1, c2 = z.C2;
        int width = z.Width, height = z.Height;
        byte[] collide = new byte[height * 1024L];
        z.Collide = collide;
        List<bool[]> masks = new List<bool[]>();
        Dictionary<string, int> maskAt = new Dictionary<string, int>();
        int[] maskIdx = new int[width * height];        // -1 = nothing solid
        for (int i = 0; i < maskIdx.Length; i++) {
            bool[] m = null;
            foreach (int[] layer in new int[][] { c2, c1 }) {
                if (layer == null || layer[i] == 0) continue;
                bool[] t = maskOf[TileOf(layer[i])];
                if (t == null) continue;
                bool[] f = HxShape.Flip(t, FlipH(layer[i]), FlipV(layer[i]));
                if (m == null) m = f;
                else { bool[] o2 = new bool[256]; for (int k = 0; k < 256; k++) o2[k] = m[k] | f[k]; m = o2; }
            }
            if (m == null) { maskIdx[i] = -1; continue; }
            StringBuilder k2 = new StringBuilder();
            foreach (bool b in m) k2.Append(b ? '1' : '0');
            string key = k2.ToString();
            int n;
            if (!maskAt.TryGetValue(key, out n)) { n = masks.Count; masks.Add(m); maskAt[key] = n; }
            maskIdx[i] = n;
        }
        // grow by the footprint: each cell from the raw pixels around it
        List<bool[]> grown = new List<bool[]>();
        Dictionary<string, int> grownAt = new Dictionary<string, int>();
        int[] grownIdx = new int[width * height];
        Dictionary<string, int> rawAt = new Dictionary<string, int>();
        for (int cy = 0; cy < height; cy++)
            for (int cx = 0; cx < width; cx++) {
                StringBuilder k4 = new StringBuilder();
                bool any = false;
                for (int dy = -1; dy <= 1; dy++)
                    for (int dx = -1; dx <= 1; dx++) {
                        int ox = cx + dx, oy = cy + dy;
                        bool off = ox < 0 || oy < 0 || ox >= width || oy >= height;
                        int mi = off ? -2 : maskIdx[oy * width + ox];
                        any |= mi != -1;
                        k4.Append(mi).Append(',');
                    }
                if (!any) { grownIdx[cy * width + cx] = -1; continue; }
                string rk = k4.ToString();
                int g;
                if (!rawAt.TryGetValue(rk, out g)) {
                    bool[] region = new bool[48 * 48];
                    for (int dy = -1; dy <= 1; dy++)
                        for (int dx = -1; dx <= 1; dx++) {
                            int ox = cx + dx, oy = cy + dy;
                            bool off = ox < 0 || oy < 0 || ox >= width || oy >= height;
                            int mi = off ? -2 : maskIdx[oy * width + ox];
                            for (int v = 0; v < 16; v++)
                                for (int u = 0; u < 16; u++)
                                    region[((dy + 1) * 16 + v) * 48 + (dx + 1) * 16 + u] = off || (mi >= 0 && masks[mi][v * 16 + u]);
                        }
                    bool[] gm = HxShape.Grow(region, footW, footH, footUp);
                    bool some = false;
                    StringBuilder gk = new StringBuilder();
                    foreach (bool b in gm) { some |= b; gk.Append(b ? '1' : '0'); }
                    if (!some) g = -1;
                    else if (!grownAt.TryGetValue(gk.ToString(), out g)) {
                        g = grown.Count;
                        grown.Add(gm);
                        grownAt[gk.ToString()] = g;
                    }
                    rawAt[rk] = g;
                }
                grownIdx[cy * width + cx] = g;
            }
        maskIdx = grownIdx;
        masks = grown;

        if (pagesH.Count == 0) {
            pagesH.Add(new byte[256]);         // type 0: nothing solid, never read
            pagesV.Add(new byte[256]);
        }
        Dictionary<string, int> typeAt = new Dictionary<string, int>();
        for (int cy = 0; cy < height; cy++)
            for (int cx = 0; cx < width; cx++) {
                if (maskIdx[cy * width + cx] < 0) continue;
                StringBuilder k3 = new StringBuilder();
                bool[] region = new bool[48 * 48];
                for (int dy = -1; dy <= 1; dy++)
                    for (int dx = -1; dx <= 1; dx++) {
                        int ox = cx + dx, oy = cy + dy;
                        bool off = ox < 0 || oy < 0 || ox >= width || oy >= height;
                        int mi = off ? -2 : maskIdx[oy * width + ox];       // past the map is solid
                        k3.Append(mi).Append(',');
                        for (int v = 0; v < 16; v++)
                            for (int u = 0; u < 16; u++)
                                region[((dy + 1) * 16 + v) * 48 + (dx + 1) * 16 + u] = off || (mi >= 0 && masks[mi][v * 16 + u]);
                    }
                string key = k3.ToString();
                int ty;
                if (!typeAt.TryGetValue(key, out ty)) {
                    byte[] h = new byte[256], w = new byte[256];
                    HxShape.Bake(region, h, w);
                    // different neighbourhoods often bake to the same tables
                    string baked = Convert.ToBase64String(h) + Convert.ToBase64String(w);
                    if (!pageAt.TryGetValue(baked, out ty)) {
                        if (pagesH.Count == 65536) throw new HxMapException("more than 65,535 kinds of cell to collide with");
                        ty = pagesH.Count;
                        pagesH.Add(h);
                        pagesV.Add(w);
                        pageAt[baked] = ty;
                    }
                    typeAt[key] = ty;
                }
                collide[cy * 1024L + cx * 2] = (byte) ty;
                collide[cy * 1024L + cx * 2 + 1] = (byte) (ty >> 8);
            }
    }

    static void Put16(byte[] b, int o, int v) { b[o] = (byte) v; b[o + 1] = (byte) (v >> 8); }
    static void Put32(byte[] b, int o, long v) { Put16(b, o, (int) (v & 0xFFFF)); Put16(b, o + 2, (int) ((v >> 16) & 0xFFFF)); }

    // Everything of a pack and its zones, up to where it goes: tiles from all of
    // the zones' layers, collision into one set of tables, the animations.
    public void Prepare(string packDir, List<HxZoneOut> zones, bool ownRooms) {
        Zones = zones;
        dir = packDir;
        HxZoneOut only = zones[0];
        tiles.Add(new HxTile());               // tile 0: empty, for the layer behind
        tiles[0].Pal = -1;

        List<string[]> lines = new List<string[]>();
        List<int> numbers = new List<int>();
        string cfg = Path.Combine(dir, "map.txt");
        if (File.Exists(cfg)) {
            int n = 0;
            foreach (string raw in File.ReadAllLines(cfg)) {
                n++;
                string l = raw;
                int c = l.IndexOf('#');
                if (c >= 0) l = l.Substring(0, c);
                string[] w = l.Split(new char[] { ' ', '\t' }, StringSplitOptions.RemoveEmptyEntries);
                if (w.Length == 0) continue;
                if (w[0] == "layout") {
                    if (w.Length != 2 || (w[1] != "shared" && w[1] != "world")) throw new HxMapException("map.txt line " + n + ": layout shared, or layout world");
                    zone = w[1] == "shared";
                    continue;
                }
                if (w[0] == "frame") {
                    // frame 5 hold=30 fade=45 C84010 F07818 C84010: from colour 5, these
                    // colours, reached over 45 vblanks from the frame before, then held for
                    // 30. A run of them loops
                    int firstCol, h = 0, f = 0, at = 2;
                    if (w.Length < 4 || !int.TryParse(w[1], out firstCol) || firstCol < 1 || firstCol > 127) throw new HxMapException("map.txt line " + n + ": frame <first colour> hold=<vblanks> [fade=<vblanks>] <RRGGBB> ...");
                    if (!w[at].StartsWith("hold=") || !int.TryParse(w[at].Substring(5), out h) || h < 0) throw new HxMapException("map.txt line " + n + ": frame needs hold=<vblanks>");
                    at++;
                    if (w[at].StartsWith("fade=")) {
                        if (!int.TryParse(w[at].Substring(5), out f) || f < 0) throw new HxMapException("map.txt line " + n + ": fade=<vblanks>");
                        at++;
                    }
                    if (h + f < 1 || at >= w.Length) throw new HxMapException("map.txt line " + n + ": a frame needs colours, and some time");
                    int[] fr = new int[2 + w.Length - at];
                    fr[0] = h;
                    fr[1] = f;
                    for (int i = at; i < w.Length; i++) {
                        int rgb;
                        if (!int.TryParse(w[i], System.Globalization.NumberStyles.HexNumber, null, out rgb)) throw new HxMapException("map.txt line " + n + ": " + w[i] + " isn't RRGGBB");
                        fr[2 + i - at] = ((rgb >> 19) & 31) | (((rgb >> 11) & 31) << 5) | (((rgb >> 3) & 31) << 10);
                    }
                    if (!palSeqs.ContainsKey(firstCol)) palSeqs[firstCol] = new List<int[]>();
                    if (palSeqs[firstCol].Count > 0 && palSeqs[firstCol][0].Length != fr.Length) throw new HxMapException("map.txt line " + n + ": every frame from a colour needs the same number of colours");
                    palSeqs[firstCol].Add(fr);
                    continue;
                }
                if (w[0] == "cycle") {
                    // cycle 1 3 hold=20: colours 1-3 turn round, a step each 20 vblanks
                    int a, b, h = 0;
                    if (w.Length != 4 || !int.TryParse(w[1], out a) || !int.TryParse(w[2], out b) || !w[3].StartsWith("hold=") || !int.TryParse(w[3].Substring(5), out h)
                        || a < 1 || b <= a || b > 127 || h < 1)
                        throw new HxMapException("map.txt line " + n + ": cycle <first> <last> hold=<vblanks>");
                    cycles.Add(new int[] { a, b, h });
                    continue;
                }
                if (w[0] == "sparkle") {
                    // sparkle 3 A8C8F0 every=70 hold=3 fade=6: colour 3 rises to this over 6
                    // vblanks, holds for 3 and falls over 6, once in each 70
                    int i, rgb, every = 0, h = 0, fade = 0;
                    if (w.Length < 5 || w.Length > 6 || !int.TryParse(w[1], out i) || !int.TryParse(w[2], System.Globalization.NumberStyles.HexNumber, null, out rgb)
                        || !w[3].StartsWith("every=") || !int.TryParse(w[3].Substring(6), out every) || !w[4].StartsWith("hold=") || !int.TryParse(w[4].Substring(5), out h)
                        || (w.Length == 6 && (!w[5].StartsWith("fade=") || !int.TryParse(w[5].Substring(5), out fade)))
                        || i < 1 || i > 127 || every < 2 || h < 1 || fade < 0 || h + fade * 2 >= every)
                        throw new HxMapException("map.txt line " + n + ": sparkle <colour> <RRGGBB> every=<vblanks> hold=<vblanks> [fade=<vblanks>]");
                    sparkles.Add(new int[] { i, ((rgb >> 19) & 31) | (((rgb >> 11) & 31) << 5) | (((rgb >> 3) & 31) << 10), every, h, fade });
                    continue;
                }
                if (w[0] == "footprint") {
                    if (w.Length < 3 || w.Length > 4 || !int.TryParse(w[1], out footW) || !int.TryParse(w[2], out footH) || footW < 1 || footH < 1 || footW > 16
                        || (w.Length == 4 && !int.TryParse(w[3], out footUp)) || footUp < 0 || footH + footUp > 16)
                        throw new HxMapException("map.txt line " + n + ": footprint <width> <height> [<pixels above the feet>]: up to 16 wide, and height and offset up to 16 together");
                    continue;
                }
                if (w[0] == "room") {
                    int[] r = new int[4];
                    if (w.Length != 5) throw new HxMapException("map.txt line " + n + ": room <x> <y> <width> <height>, in cells");
                    for (int i = 0; i < 4; i++)
                        if (!int.TryParse(w[i + 1], out r[i]) || r[i] < 0 || (i >= 2 && r[i] < 1))
                            throw new HxMapException("map.txt line " + n + ": room <x> <y> <width> <height>, in cells");
                    if (!ownRooms) throw new HxMapException("map.txt line " + n + ": a pack's rooms go in each zone's zone.txt");
                    only.Rooms.Add(r);
                    only.RoomLines.Add(n);
                    continue;
                }
                if (w[0] != "anim" && w[0] != "attr" && w[0] != "shape") throw new HxMapException("map.txt line " + n + ": anim, attr, shape, layout, cycle, sparkle, frame or footprint, not " + w[0]);
                lines.Add(w);
                numbers.Add(n);
            }
        }
        for (int i = 0; i < lines.Count; i++)
            if (lines[i][0] == "anim") ReadAnim(lines[i], numbers[i]);
        PlaceAnims();


        foreach (HxZoneOut z in zones) {
            ReadZoneTxt(z, ownRooms);
            dir = z.Dir;
            bool has1 = File.Exists(Path.Combine(dir, "bg1.png")), has2 = File.Exists(Path.Combine(dir, "bg2.png"));
            if (!has1 && !has2) throw new HxMapException("no bg1.png or bg2.png in " + dir);
            HxImage m1 = has1 ? Open("bg1.png") : null, m2 = has2 ? Open("bg2.png") : null;
            if (has1 && has2 && (m1.W != m2.W || m1.H != m2.H)) throw new HxMapException("bg1.png and bg2.png are different sizes");
            HxImage first = has1 ? m1 : m2;
            int width = first.W / 16, height = first.H / 16;
            z.Width = width;
            z.Height = height;
            z.Has1 = has1;
            z.Has2 = has2;
            if (z.Rooms.Count > MaxRooms) throw new HxMapException(z.Rooms.Count + " rooms: " + MaxRooms + " at most");
            for (int i = 0; i < z.Rooms.Count; i++) {
                int[] r = z.Rooms[i];
                if (r[0] + r[2] > width || r[1] + r[3] > height)
                    throw new HxMapException("line " + z.RoomLines[i] + ": that room runs off the " + width + "x" + height + " map");
            }
            if (first.W % 16 != 0 || first.H % 16 != 0) throw new HxMapException(first.Name + ": " + first.W + "x" + first.H + " isn't whole 16x16 cells");
            if (width < 32 || height < 32 || width > 512 || height > 512) throw new HxMapException("a map is 32 to 512 cells a side");
            // bg1 draws over the characters, bg2 under them
            z.C1 = has1 ? MakeLayer(m1, 1) : null;
            z.C2 = has2 ? MakeLayer(m2, 0) : null;
        }
        dir = packDir;
        for (int i = 0; i < lines.Count; i++)
            if (lines[i][0] == "attr") ReadAttr(lines[i], numbers[i]);
            else if (lines[i][0] == "shape") ReadShape(lines[i], numbers[i]);
        foreach (HxZoneOut z in zones) {
            BakeCollision(z);
            if (File.Exists(Path.Combine(z.Dir, "bg3.png"))) {
                if (!zone) throw new HxMapException("bg3.png needs layout shared in map.txt");
                z.C3 = MakeBg3(HxImage.Load(Path.Combine(z.Dir, "bg3.png")), z.Width, z.Height);
            }
        }
        int bg3Rows = zone ? Math.Max(1, (tiles3.Count + 15) / 16) : 0;     // the box's border needs the first
        Place(bg3Rows);

        // Each animation plays on its own: a timeline, and its frames once each.
        // A frame is the runs of the block its tiles fill, top half then bottom,
        // joined where they touch, so the fewest DMAs send it.
        int rows = (animSlots.Count + 7) / 8;
        blockLen = rows * BlockRowBytes;
        firstBlock = new byte[blockLen];
        for (int s = 0; s < animSlots.Count; s++)
            animSlots[s][0].Write(firstBlock, (s >> 3) * BlockRowBytes + (s & 7) * 64);
        bakes = new List<HxAnimBake>();
        holdsRounded = 0;
        foreach (HxAnim a in anims) {
            if (a.Placed.Count == 0) continue;
            List<int[]> raw = new List<int[]>();
            for (int i = 0; i < a.Placed.Count; ) {
                int s0 = a.Placed[i], n = 1;
                while (i + n < a.Placed.Count && a.Placed[i + n] == s0 + n && (s0 + n) >> 3 == s0 >> 3) n++;
                int at0 = (s0 >> 3) * BlockRowBytes + (s0 & 7) * 64;
                raw.Add(new int[] { at0, n * 64 });
                raw.Add(new int[] { at0 + BlockRowBytes / 2, n * 64 });
                i += n;
            }
            raw.Sort((x, y) => x[0] - y[0]);
            HxAnimBake b = new HxAnimBake();
            foreach (int[] r in raw) {
                int[] prev = b.Spans.Count > 0 ? b.Spans[b.Spans.Count - 1] : null;
                if (prev != null && prev[0] + prev[2] == r[0]) prev[2] += r[1];
                else b.Spans.Add(new int[] { r[0], b.Bytes, r[1] });
                b.Bytes += r[1];
            }
            int large = 0;
            foreach (int[] r in b.Spans) if (r[2] >= 256) large++;
            if (large > 6) throw new HxMapException(a.Name + " takes " + large + " large DMAs a frame: 6 at most");
            b.LargeBytes = large * 24;
            Dictionary<string, int> seen = new Dictionary<string, int>();
            for (int f = 0; f < a.Holds.Length; f++) {
                byte[] t = new byte[blockLen], fr = new byte[b.Bytes];
                foreach (int s in a.Placed)
                    animSlots[s][f].Write(t, (s >> 3) * BlockRowBytes + (s & 7) * 64);
                foreach (int[] r in b.Spans) Array.Copy(t, r[0], fr, r[1], r[2]);
                string key = Convert.ToBase64String(fr);
                int index;
                if (!seen.TryGetValue(key, out index)) {
                    index = b.Frames.Count;
                    seen[key] = index;
                    b.Frames.Add(fr);
                }
                if (b.Frame.Count > 0 && b.Frame[b.Frame.Count - 1] == index) {
                    b.Hold[b.Hold.Count - 1] += a.Holds[f];
                    continue;
                }
                b.Frame.Add(index);
                b.Hold.Add(a.Holds[f]);
            }
            foreach (int h in b.Hold) if (h > 65535) throw new HxMapException(a.Name + " holds one frame for more than 65,535 vblanks");
            if (b.Frame.Count > 1) bakes.Add(b);        // a frame that never changes is just a tile
            for (int i = 0; i < b.Hold.Count; i++) {
                int h = Math.Max(1, (b.Hold[i] + 2) / 4);
                if (h * 4 != b.Hold[i]) holdsRounded++;
                b.Hold[i] = h;
            }
        }
        // Each animation takes a turn of the four, the heaviest first, so no
        // vblank has much more than another
        bakes.Sort((x, y) => y.Cost - x.Cost);
        int[] bankCost = new int[4], bankLarge = new int[4];
        bankCount = new int[4];
        foreach (HxAnimBake b in bakes) {
            int best = -1;
            for (int t = 0; t < 4; t++)
                if (bankCount[t] < 12 && (best < 0 || bankCost[t] < bankCost[best])) best = t;
            b.Bank = best;
            b.Index = bankCount[best]++;
            bankCost[best] += b.Cost;
            bankLarge[best] += b.LargeBytes;
        }
        for (int t = 0; t < 4; t++) {
            if (bankCost[t] > BankBudget) throw new HxMapException("animations on one vblank cost " + bankCost[t] + ", past " + BankBudget + ": shrink the largest");
            if (bankLarge[t] > 6 * 24) throw new HxMapException("animations on one vblank take more than 6 large DMAs");
        }

        // Palette animation, baked as the block is: each different state of the
        // colours once, and a timeline. Only a change costs a DMA. Each BG3
        // palette has a timeline of its own, so a liquid's rhythm doesn't
        // multiply with another's. Other colours share a fourth, last.
        Dictionary<int, HxPalGroup> groups = new Dictionary<int, HxPalGroup>();
        int[] baseCol = new int[128];
        for (int i = 0; i < 128; i++)
            if (pal[i] != null) baseCol[i] = (pal[i].Value.R >> 3) | ((pal[i].Value.G >> 3) << 5) | ((pal[i].Value.B >> 3) << 10);
        foreach (int[] q in cycles) {
            int g = q[0] < 12 ? q[0] >> 2 : 9;
            if (!groups.ContainsKey(g)) groups[g] = new HxPalGroup();
            groups[g].Cycles.Add(q);
        }
        foreach (int[] q in sparkles) {
            int g = q[0] < 12 ? q[0] >> 2 : 9;
            if (!groups.ContainsKey(g)) groups[g] = new HxPalGroup();
            groups[g].Sparkles.Add(q);
        }
        foreach (KeyValuePair<int, List<int[]>> q in palSeqs) {
            int g = q.Key < 12 ? q.Key >> 2 : 9;
            if (!groups.ContainsKey(g)) groups[g] = new HxPalGroup();
            groups[g].Seqs[q.Key] = q.Value;
        }
        if (groups.Count > 3) throw new HxMapException("palette animation: 3 groups at most, each BG3 palette being one");
        foreach (HxPalGroup g in groups.Values) g.Bake(baseCol);
        palList = new List<HxPalGroup>(groups.Values);


        int lastRow = 0;
        for (int t = 0; t < tiles.Count; t++) lastRow = Math.Max(lastRow, gOf[t] >> 3);
        chrLen = zone ? 40 * BlockRowBytes : (lastRow + 1) * BlockRowBytes;
        animBytes = 48 * 16L;                  // 12 records a turn, whether used or not
        foreach (HxAnimBake b in bakes) animBytes += b.Spans.Count * 6L + b.Frame.Count * 6L;
        if (animBytes > 0x10000) throw new HxMapException("the animations' timelines need more than a bank: shorten them");
        animSteps = 0;
        foreach (HxAnimBake b in bakes) animSteps += b.Frame.Count;
        palBytes = 0;
        foreach (HxPalGroup g in palList) palBytes += g.States.Count * (long) g.Bytes + g.Frame.Count * 6L;
        if (palBytes > 0x10000) throw new HxMapException("the palette animation needs more than a bank: shorten it");
    }

    // BG3's entry for an empty cell: its tile 0, which isn't character 0
    int Bg3Empty { get { return tiles3.Count > 0 ? Bg3Char | (1 << 13) : 0; } }

    // Every cell of every zone on the pack becomes a metatile: what each layer
    // draws, its collision type, its tiles' attributes and its action, and each
    // different set once. Metatile 0 is the empty cell. After the exits are
    // known, since a cell's action makes it a metatile of its own.
    public void BuildMetas() {
        metas.Clear();
        metaAt.Clear();
        Meta(new int[] { 0, 0, Bg3Empty, 0, 0, 0 });
        foreach (HxZoneOut z in Zones) {
            int n = z.Width * z.Height;
            z.Meta = new int[n];
            for (int i = 0; i < n; i++) {
                int x = i % z.Width, y = i / z.Width;
                int c1 = z.C1 != null ? z.C1[i] : 0, c2 = z.C2 != null ? z.C2[i] : 0;
                int a = (c1 != 0 ? attr[TileOf(c1)] : 0) | (c2 != 0 ? attr[TileOf(c2)] : 0);
                z.Meta[i] = Meta(new int[] {
                    Hw(c1, true), Hw(c2, false), z.C3 != null ? z.C3[i] : Bg3Empty,
                    z.Collide[y * 1024 + x * 2] | (z.Collide[y * 1024 + x * 2 + 1] << 8),
                    a, z.ExitMap != null ? z.ExitMap[i] : 0 });
            }
        }
    }

    int Meta(int[] m) {
        string k = string.Join(",", m);
        int at;
        if (metaAt.TryGetValue(k, out at)) return at;
        if (metas.Count == MaxMeta) throw new HxMapException("more than " + MaxMeta + " metatiles in a pack: different cells, counting collision and actions");
        metaAt[k] = metas.Count;
        metas.Add(m);
        return metas.Count - 1;
    }

    // a pack's zones in a .hxa each list their rooms in zone.txt
    void ReadZoneTxt(HxZoneOut z, bool ownRooms) {
        if (z.Dir == null) return;
        string cfg = Path.Combine(z.Dir, "zone.txt");
        if (!File.Exists(cfg)) return;
        int n = 0;
        foreach (string raw in File.ReadAllLines(cfg)) {
            n++;
            string l = raw;
            int c = l.IndexOf('#');
            if (c >= 0) l = l.Substring(0, c);
            string[] w = l.Split(new char[] { ' ', '\t' }, StringSplitOptions.RemoveEmptyEntries);
            if (w.Length == 0) continue;
            int[] r = new int[4];
            if (w[0] == "exit") {
                if (w.Length != 6) throw new HxMapException("zone.txt line " + n + ": exit <x> <y> <width> <height> <hook>, in cells");
                for (int i = 0; i < 4; i++)
                    if (!int.TryParse(w[i + 1], out r[i]) || r[i] < 0 || (i >= 2 && r[i] < 1))
                        throw new HxMapException("zone.txt line " + n + ": exit <x> <y> <width> <height> <hook>, in cells");
                z.Exits.Add(r);
                z.ExitHooks.Add(w[5]);
                z.ExitLines.Add(n);
                continue;
            }
            if (ownRooms && w[0] == "room") throw new HxMapException("zone.txt line " + n + ": a zone with a pack of its own has its rooms in map.txt");
            if (w[0] != "room" || w.Length != 5) throw new HxMapException("zone.txt line " + n + ": room <x> <y> <width> <height>, in cells");
            for (int i = 0; i < 4; i++)
                if (!int.TryParse(w[i + 1], out r[i]) || r[i] < 0 || (i >= 2 && r[i] < 1))
                    throw new HxMapException("zone.txt line " + n + ": room <x> <y> <width> <height>, in cells");
            z.Rooms.Add(r);
            z.RoomLines.Add(n);
        }
    }

    void PlaceFrames(HxPlace p) {
        frameBytes = 0;
        foreach (HxAnimBake b in bakes) {
            b.FrameAt = new long[b.Frames.Count];
            for (int f = 0; f < b.Frames.Count; f++) {
                b.FrameAt[f] = p.NoCross(b.Bytes);      // a DMA can't cross a bank
                frameBytes += b.Bytes;
            }
        }
    }

    void PlacePal(long at) {
        palAt = at;
        foreach (HxPalGroup g in palList) {
            g.OffStates = at;
            at += g.States.Count * (long) g.Bytes;
            g.OffSteps = at;
            at += g.Frame.Count * 6L;
        }
    }

    // The order a .hxm has always been in
    public void PlaceHxm(HxPlace p) {
        HxZoneOut z = Zones[0];
        z.Hdr = p.Take(134);
        offPal = (int) p.Take(256);
        offChr = (int) p.Take(chrLen);
        offBlock = p.Take(animSlots.Count > 0 ? blockLen : 0);
        offAnims = 0;
        if (bakes.Count > 0) {
            offAnims = p.Bank(animBytes);
            PlaceFrames(p);
        }
        z.OffMap = p.Bank(z.MapBytes);
        palAt = 0;
        if (palList.Count > 0) PlacePal(p.Bank(palBytes));
        offMetaA = p.Bank(metas.Count * 8L);
        offMetaB = p.NoCross(metas.Count * 4L);
        offH = p.Bank(pagesH.Count * 256L);
        offV = p.Bank(pagesV.Count * 256L);
        z.OffRooms = p.NoCross(z.Rooms.Count * 8L);
        z.End = p.Top;
    }

    // In a .hxa, in three goes across all its packs, so what has to start a bank
    // leaves gaps for what doesn't. These first: the runtime reads them from the
    // file's first bank, by the low word alone
    public void PlaceFirst(HxPlace p) {
        foreach (HxZoneOut z in Zones) z.Hdr = p.NoCross(134);
        offPal = (int) p.NoCross(256);
        if (offPal >= 0x10000) throw new HxMapException("too many packs and zones for the file's first bank");
    }

    public void PlaceBig(HxPlace p) {
        offH = p.Bank(pagesH.Count * 256L);
        offV = p.Bank(pagesV.Count * 256L);
        offMetaA = p.Bank(metas.Count * 8L);
        foreach (HxZoneOut z in Zones)
            if (z.MapBytes > 0x10000) z.OffMap = p.Bank(z.MapBytes);
    }

    public void PlaceSmall(HxPlace p) {
        offMetaB = p.NoCross(metas.Count * 4L);
        offChr = (int) p.NoCross(chrLen);
        offBlock = p.NoCross(animSlots.Count > 0 ? blockLen : 0);
        offAnims = 0;
        if (bakes.Count > 0) {
            offAnims = p.NoCross(animBytes);
            PlaceFrames(p);
        }
        palAt = 0;
        if (palList.Count > 0) PlacePal(p.NoCross(palBytes));
        foreach (HxZoneOut z in Zones) {
            if (z.MapBytes <= 0x10000) z.OffMap = p.NoCross(z.MapBytes);
            z.OffRooms = p.NoCross(z.Rooms.Count * 8L);
            z.End = z.OffRooms + z.Rooms.Count * 8L;
        }
    }

    public void Write(byte[] o) {
        foreach (HxZoneOut z in Zones) WriteZone(o, z);
        for (int i = 0; i < 128; i++) {
            if (pal[i] == null) continue;
            Color c = pal[i].Value;
            Put16(o, offPal + i * 2, (c.R >> 3) | ((c.G >> 3) << 5) | ((c.B >> 3) << 10));
        }
        for (int m = 0; m < metas.Count; m++) {
            int[] r = metas[m];
            for (int i = 0; i < 4; i++) Put16(o, (int) (offMetaA + m * 8L) + i * 2, r[i]);
            Put16(o, (int) (offMetaB + m * 4L), r[4]);
            Put16(o, (int) (offMetaB + m * 4L) + 2, r[5]);
        }
        foreach (HxPalGroup g in palList) {
            for (int f = 0; f < g.States.Count; f++)
                for (int i = 0; i < g.Bytes / 2; i++)
                    Put16(o, (int) (g.OffStates + f * (long) g.Bytes) + i * 2, g.States[f][g.First + i]);
            for (int i = 0; i < g.Frame.Count; i++) {
                Put32(o, (int) g.OffSteps + i * 6, g.OffStates + g.Frame[i] * (long) g.Bytes);
                Put16(o, (int) g.OffSteps + i * 6 + 4, g.Hold[i]);
            }
        }
        for (int i = 0; i < pagesH.Count; i++) {
            Array.Copy(pagesH[i], 0, o, offH + i * 256L, 256);
            Array.Copy(pagesV[i], 0, o, offV + i * 256L, 256);
        }
        for (int t = 1; t < tiles.Count; t++)
            tiles[t].Write(o, offChr + (gOf[t] >> 3) * BlockRowBytes + (gOf[t] & 7) * 64);
        for (int t = 1; t < tiles3.Count; t++)
            Write2(tiles3[t], o, offChr + BlockRowBytes + ((t >> 3) * 512) + (t & 7) * 32);

        if (animSlots.Count > 0) Array.Copy(firstBlock, 0, o, offBlock, blockLen);
        long tail = offAnims + 48 * 16L;
        for (int a = 0; a < bakes.Count; a++) {
            HxAnimBake b = bakes[a];
            int rec = (int) offAnims + (b.Bank * 12 + b.Index) * 16;
            long spansAt = tail, stepsAt = tail + b.Spans.Count * 6L;
            tail = stepsAt + b.Frame.Count * 6L;
            Put16(o, rec, b.Cost);
            Put16(o, rec + 2, b.Spans.Count);
            Put16(o, rec + 4, (int) (stepsAt & 0xFFFF));
            Put16(o, rec + 6, (int) (tail & 0xFFFF));
            Put16(o, rec + 8, (int) (spansAt & 0xFFFF));
            Put16(o, rec + 10, b.LargeBytes);
            Put16(o, rec + 12, b.Hold[0]);
            Put16(o, rec + 14, (int) ((stepsAt + 6) & 0xFFFF));
            for (int i = 0; i < b.Spans.Count; i++) {
                int at = (int) spansAt + i * 6;
                Put16(o, at, (zone ? 0x4A00 : 0x5A00) + b.Spans[i][0] / 2);
                Put16(o, at + 2, b.Spans[i][1]);
                Put16(o, at + 4, b.Spans[i][2]);
            }
            for (int i = 0; i < b.Frame.Count; i++) {
                // entry n shows after the one before ends, for its own hold
                Put32(o, (int) stepsAt + i * 6, b.FrameAt[b.Frame[i]]);
                Put16(o, (int) stepsAt + i * 6 + 4, b.Hold[i]);
            }
            for (int f = 0; f < b.Frames.Count; f++)
                Array.Copy(b.Frames[f], 0, o, b.FrameAt[f], b.Bytes);
        }

    }

    void WriteZone(byte[] o, HxZoneOut z) {
        int h = (int) z.Hdr, width = z.Width, height = z.Height;
        Encoding.ASCII.GetBytes("HXM2", 0, 4, o, h);
        Put16(o, h + 4, width);
        Put16(o, h + 6, height);
        Put16(o, h + 8, (z.Has1 ? 1 : 0) | (z.Has2 ? 2 : 0) | (z.C3 != null ? 4 : 0));
        Put16(o, h + 10, tiles.Count);
        Put16(o, h + 12, bakes.Count);
        Put16(o, h + 14, animSteps);
        for (int t = 0; t < 4; t++) Put16(o, h + 124 + t * 2, bankCount[t]);
        Put32(o, h + 16, offPal);
        Put32(o, h + 20, offMetaA);
        Put32(o, h + 24, offChr);
        Put32(o, h + 28, chrLen);
        Put32(o, h + 32, offBlock);
        Put16(o, h + 36, blockLen);
        Put16(o, h + 38, animSlots.Count);
        Put32(o, h + 40, z.OffMap);
        Put32(o, h + 44, offMetaB);
        Put32(o, h + 48, z.End);
        Put16(o, h + 132, z.Rooms.Count);
        for (int i = 0; i < z.Rooms.Count; i++) {
            int[] r = z.Rooms[i];
            Put16(o, (int) z.OffRooms + i * 8, r[0] * 16);
            Put16(o, (int) z.OffRooms + i * 8 + 2, r[1] * 16);
            Put16(o, (int) z.OffRooms + i * 8 + 4, (r[0] + r[2]) * 16);
            Put16(o, (int) z.OffRooms + i * 8 + 6, (r[1] + r[3]) * 16);
        }
        Put32(o, h + 52, offAnims);
        Put16(o, h + 56, metas.Count);
        Put16(o, h + 64, width * 2);
        Put32(o, h + 68, offH);
        Put32(o, h + 72, offV);
        Put16(o, h + 88, zone ? 1 : 0);
        Put16(o, h + 90, zone ? 0x4A00 : 0x5A00);
        Put16(o, h + 92, palList.Count);
        for (int i = 0; i < palList.Count; i++) {     // 10 bytes each, from 94
            Put32(o, h + 94 + i * 10, palList[i].OffSteps);
            Put16(o, h + 98 + i * 10, palList[i].Frame.Count);
            Put16(o, h + 100 + i * 10, palList[i].First);
            Put16(o, h + 102 + i * 10, palList[i].Bytes);
        }

        // a cell is its metatile's record: the number * 8
        for (int i = 0; i < z.Meta.Length; i++) Put16(o, (int) z.OffMap + i * 2, z.Meta[i] * 8);
    }

    public void Summary(long size) {
        HxZoneOut z = Zones[0];
        Log.Add(z.Width + "x" + z.Height + " cells, " + (z.Has1 && z.Has2 ? "two layers" : "one layer"));
        Log.Add((tiles.Count - 1) + " of " + ((zone ? MaxZoneTiles : MaxTiles) - 1) + " static tiles");
        if (tiles3.Count > 0) Log.Add(tiles3.Count + " BG3 tiles");
        if (animSlots.Count > 0)
            Log.Add(animSlots.Count + " of " + MaxAnim + " animated tiles in " + bakes.Count + " animations");
        if (holdsRounded > 0) Log.Add("note: " + holdsRounded + " holds aren't multiples of 4 vblanks, so they were rounded to the nearest");
        foreach (HxPalGroup g in palList)
            Log.Add("palette: colours from " + g.First + ", " + g.States.Count + " states, " + g.Frame.Count + " changes");
        Log.Add((pagesH.Count - 1) + " kinds of cell to collide with");
        Log.Add(metas.Count + " of " + MaxMeta + " metatiles");
        foreach (HxZoneOut y in Zones) {
            for (int i = 0; i < y.Rooms.Count; i++) {
                int gapX = y.Rooms[i][2] < 16 ? (16 - y.Rooms[i][2] + 1) / 2 : 0, gapY = y.Rooms[i][3] < 14 ? (14 - y.Rooms[i][3] + 1) / 2 : 0;
                if (gapX > 0 || gapY > 0)
                    Log.Add("note: room " + i + " is smaller than the screen, which shows " + gapX + " cells past its sides and " + gapY + " past its top and bottom");
            }
            if (y.Rooms.Count > 0) Log.Add(y.Rooms.Count + " rooms");
        }
        if (size > 0) Log.Add(size + " bytes");
    }

    public void Build(string folder, string outFile) {
        HxZoneOut z = new HxZoneOut();
        z.Dir = folder;
        Prepare(folder, new List<HxZoneOut> { z }, true);
        BuildMetas();
        HxPlace p = new HxPlace(false);
        PlaceHxm(p);
        long size = p.Top;
        if (size > 0x400000) throw new HxMapException("the file would be " + size + " bytes: more than the 4 MB of PSRAM's fast half");
        byte[] o = new byte[size];
        Write(o);
        File.WriteAllBytes(outFile, o);
        Summary(size);
    }
}

// A folder into one .hxa: directory, packs, zones and other files (hx-area.ps1)
public class HxArea {
    public List<string> Log = new List<string>();

    static void Put16(byte[] b, long o, int v) { b[o] = (byte) v; b[o + 1] = (byte) (v >> 8); }
    static void Put32(byte[] b, long o, long v) { Put16(b, o, (int) (v & 0xFFFF)); Put16(b, o + 2, (int) ((v >> 16) & 0xFFFF)); }

    public void Build(string folder, string fileDir, string outFile) {
        string cfg = Path.Combine(folder, "area.txt");
        if (!File.Exists(cfg)) throw new HxMapException("no area.txt in " + folder);
        List<string> packNames = new List<string>();
        Dictionary<string, List<HxZoneOut>> packZones = new Dictionary<string, List<HxZoneOut>>();
        List<string> own = new List<string>();
        List<HxZoneOut> zones = new List<HxZoneOut>();
        List<string> fileNames = new List<string>();
        List<HxHook> hooks = new List<HxHook>();
        int n = 0;
        foreach (string raw in File.ReadAllLines(cfg)) {
            n++;
            string l = raw;
            int c = l.IndexOf('#');
            if (c >= 0) l = l.Substring(0, c);
            string[] w = l.Split(new char[] { ' ', '\t' }, StringSplitOptions.RemoveEmptyEntries);
            if (w.Length == 0) continue;
            if (w[0] == "pack" && w.Length == 2) {
                if (packZones.ContainsKey(w[1])) throw new HxMapException("area.txt line " + n + ": pack " + w[1] + " twice");
                packNames.Add(w[1]);
                packZones[w[1]] = new List<HxZoneOut>();
            } else if (w[0] == "file" && w.Length == 2) {
                fileNames.Add(w[1]);
            } else if (w[0] == "hook" && w.Length >= 2) {
                hooks.Add(ReadHook(w, n));
            } else if (w[0] == "zone" && w.Length >= 2) {
                HxZoneOut z = new HxZoneOut();
                z.Name = w[1];
                z.Dir = Path.Combine(folder, w[1]);
                if (!Directory.Exists(z.Dir)) throw new HxMapException("area.txt line " + n + ": no folder " + w[1]);
                string pack = null;
                for (int i = 2; i < w.Length; i++) {
                    if (w[i].StartsWith("pack=")) pack = w[i].Substring(5);
                    else if (w[i].StartsWith("music=")) {
                        string[] m = w[i].Substring(6).Split(',');
                        if (m.Length > 4) throw new HxMapException("area.txt line " + n + ": 4 tracks at most: map, battle, mid-boss, main boss");
                        Array.Copy(m, z.Music, m.Length);
                    } else throw new HxMapException("area.txt line " + n + ": what's " + w[i] + "?");
                }
                if (pack == null) {                // its own folder is its pack
                    pack = "/" + w[1];
                    packNames.Add(pack);
                    packZones[pack] = new List<HxZoneOut>();
                    own.Add(pack);
                }
                if (!packZones.ContainsKey(pack)) throw new HxMapException("area.txt line " + n + ": no pack " + pack + " above this");
                packZones[pack].Add(z);
                zones.Add(z);
            } else throw new HxMapException("area.txt line " + n + ": pack, zone, hook or file");
        }

        List<HxMap> packs = new List<HxMap>();
        foreach (string name in packNames) {
            if (packZones[name].Count == 0) throw new HxMapException("pack " + name + " has no zones");
            HxMap m = new HxMap();
            bool isOwn = own.Contains(name);
            m.Prepare(isOwn ? packZones[name][0].Dir : Path.Combine(folder, name), packZones[name], isOwn);
            packs.Add(m);
        }

        BakeExits(zones, hooks);
        foreach (HxMap m in packs) m.BuildMetas();

        // the directory and its names
        long dirBytes = 16 + zones.Count * 16L + fileNames.Count * 8L + hooks.Count * 12L;
        Dictionary<string, long> strAt = new Dictionary<string, long>();
        MemoryStream strings = new MemoryStream();
        foreach (HxZoneOut z in zones)
            foreach (string m in z.Music) {
                if (string.IsNullOrEmpty(m) || strAt.ContainsKey(m)) continue;
                strAt[m] = dirBytes + strings.Length;
                byte[] b = Encoding.ASCII.GetBytes(m + "\0");
                strings.Write(b, 0, b.Length);
            }
        foreach (HxHook h in hooks) {
            if (h.Area == null || strAt.ContainsKey(h.Area)) continue;
            strAt[h.Area] = dirBytes + strings.Length;
            byte[] b = Encoding.ASCII.GetBytes(h.Area + "\0");
            strings.Write(b, 0, b.Length);
        }

        HxPlace p = new HxPlace(true);
        p.Take(dirBytes + strings.Length);
        foreach (HxMap m in packs) m.PlaceFirst(p);
        List<byte[]> files = new List<byte[]>();
        long[] fileAt = new long[fileNames.Count];
        for (int i = 0; i < fileNames.Count; i++) {
            string f = Path.Combine(fileDir, fileNames[i]);
            if (!File.Exists(f)) throw new HxMapException("area.txt: no " + fileNames[i] + " in " + fileDir);
            files.Add(File.ReadAllBytes(f));
            if (files[i].Length > 0x10000) fileAt[i] = p.Bank(files[i].Length);
        }
        foreach (HxMap m in packs) m.PlaceBig(p);
        foreach (HxMap m in packs) m.PlaceSmall(p);
        for (int i = 0; i < fileNames.Count; i++)
            if (files[i].Length <= 0x10000) fileAt[i] = p.NoCross(files[i].Length);
        long size = p.Top;
        if (size > 0x200000) throw new HxMapException("the area is " + size + " bytes: a window holds 2 MB");

        byte[] o = new byte[size];
        foreach (HxMap m in packs) m.Write(o);
        Encoding.ASCII.GetBytes("HXA1", 0, 4, o, 0);
        Put32(o, 4, size);
        Put16(o, 8, zones.Count);
        Put16(o, 10, fileNames.Count);
        Put16(o, 12, hooks.Count);
        long at = 16;
        foreach (HxZoneOut z in zones) {
            Put16(o, at, (int) z.Hdr);
            for (int i = 0; i < 4; i++)
                if (!string.IsNullOrEmpty(z.Music[i])) Put16(o, at + 2 + i * 2, (int) strAt[z.Music[i]]);
            at += 16;
        }
        for (int i = 0; i < fileNames.Count; i++) {
            Put32(o, at, fileAt[i]);
            Put32(o, at + 4, files[i].Length);
            at += 8;
            Array.Copy(files[i], 0, o, fileAt[i], files[i].Length);
        }
        foreach (HxHook h in hooks) {
            if (h.Area != null) Put16(o, at, (int) strAt[h.Area]);
            Put16(o, at + 2, ZoneNumber(h, zones));
            Put16(o, at + 4, h.Room < 0 ? 0xFFFF : h.Room);
            Put16(o, at + 6, h.X * 16 + 8);
            Put16(o, at + 8, h.Y * 16 + 8);
            o[at + 10] = (byte) h.Face;
            o[at + 11] = (byte) h.Fade;
            at += 12;
        }
        byte[] st = strings.ToArray();
        Array.Copy(st, 0, o, dirBytes, st.Length);
        File.WriteAllBytes(outFile, o);
        foreach (HxMap m in packs) { m.Summary(0); Log.AddRange(m.Log); }
        for (int i = 0; i < hooks.Count; i++) Log.Add("hook " + (i + 1) + ": " + hooks[i].Name);
        Log.Add(zones.Count + " zones, " + packs.Count + " packs, " + size + " bytes of 2097152");
    }

    // hook <name> [area=file.hxa] [zone=name] [room=n] at=x,y [face=down] [fade]
    static HxHook ReadHook(string[] w, int line) {
        HxHook h = new HxHook();
        h.Name = w[1];
        h.Line = line;
        for (int i = 2; i < w.Length; i++) {
            string a = w[i];
            if (a.StartsWith("area=")) h.Area = a.Substring(5);
            else if (a.StartsWith("zone=")) h.Zone = a.Substring(5);
            else if (a.StartsWith("room=")) {
                if (!int.TryParse(a.Substring(5), out h.Room) || h.Room < 0) throw new HxMapException("area.txt line " + line + ": " + a + "?");
            } else if (a.StartsWith("at=")) {
                string[] xy = a.Substring(3).Split(',');
                if (xy.Length != 2 || !int.TryParse(xy[0], out h.X) || !int.TryParse(xy[1], out h.Y) || h.X < 0 || h.Y < 0)
                    throw new HxMapException("area.txt line " + line + ": at=<x>,<y>, in cells");
            } else if (a.StartsWith("face=")) {
                h.Face = Array.IndexOf(new string[] { "down", "up", "right", "left" }, a.Substring(5));
                if (h.Face < 0) throw new HxMapException("area.txt line " + line + ": face=down, up, right or left");
            } else if (a == "fade") h.Fade = 1;
            else throw new HxMapException("area.txt line " + line + ": what's " + a + "?");
        }
        if (h.X < 0) throw new HxMapException("area.txt line " + line + ": a hook needs at=<x>,<y>");
        if (h.Area != null && h.Zone == null) throw new HxMapException("area.txt line " + line + ": a hook to another area needs zone=<number>");
        return h;
    }

    // A name in this area, or for another area its number. 0xFFFF is this zone.
    static int ZoneNumber(HxHook h, List<HxZoneOut> zones) {
        if (h.Zone == null) return 0xFFFF;
        int v;
        if (h.Area != null) {
            if (!int.TryParse(h.Zone, out v) || v < 0) throw new HxMapException("area.txt line " + h.Line + ": a hook to another area names its zone by number");
            return v;
        }
        for (int i = 0; i < zones.Count; i++)
            if (zones[i].Name == h.Zone) return i;
        throw new HxMapException("area.txt line " + h.Line + ": no zone " + h.Zone);
    }

    static void BakeExits(List<HxZoneOut> zones, List<HxHook> hooks) {
        if (hooks.Count > 255) throw new HxMapException(hooks.Count + " hooks: 255 at most");
        Dictionary<string, int> number = new Dictionary<string, int>();
        for (int i = 0; i < hooks.Count; i++) {
            if (number.ContainsKey(hooks[i].Name)) throw new HxMapException("area.txt line " + hooks[i].Line + ": hook " + hooks[i].Name + " twice");
            number[hooks[i].Name] = i + 1;
            HxHook h = hooks[i];
            if (h.Area != null || h.Zone == null) continue;
            HxZoneOut t = zones[ZoneNumber(h, zones)];
            if (h.X >= t.Width || h.Y >= t.Height) throw new HxMapException("area.txt line " + h.Line + ": at= is off " + t.Name + "'s map");
            if (h.Room >= 0 && h.Room >= t.Rooms.Count) throw new HxMapException("area.txt line " + h.Line + ": " + t.Name + " has " + t.Rooms.Count + " rooms");
        }
        foreach (HxZoneOut z in zones) {
            if (z.Exits.Count == 0) continue;
            z.ExitMap = new byte[z.Width * z.Height];
            for (int i = 0; i < z.Exits.Count; i++) {
                int[] r = z.Exits[i];
                string where = z.Name + "\\zone.txt line " + z.ExitLines[i];
                if (!number.ContainsKey(z.ExitHooks[i])) throw new HxMapException(where + ": no hook " + z.ExitHooks[i] + " in area.txt");
                if (r[0] + r[2] > z.Width || r[1] + r[3] > z.Height) throw new HxMapException(where + ": that exit runs off the map");
                for (int y = r[1]; y < r[1] + r[3]; y++)
                    for (int x = r[0]; x < r[0] + r[2]; x++)
                        z.ExitMap[y * z.Width + x] = (byte) number[z.ExitHooks[i]];
            }
        }
    }
}

// ---- the dialogue box's art and text (docs/dialogue.md) ----

// A font: a sheet of 16x16 cells, a glyph in each, ink drawn in any colour but
// 0 inside the top 11 rows and left 15 columns (the shadow takes one more each
// way). A .txt beside it says which character each cell is. Out comes a .hxf:
// 64 bytes a glyph, glyph g at g * 64, so 1,024 to a bank. Glyph 0 is the
// header and glyph 1 the space. A glyph's record: its advance (0), 1 if it
// draws nothing (1), then from 16 its 12 rows, each the text's 16 pixels then
// the shadow's, a word each, the left pixel in bit 15.
public class HxFont {
    public const int Rows = 12;
    public int Count;
    public List<int> Adv = new List<int>();
    public Dictionary<char, int> Of = new Dictionary<char, int>();
    public byte[] Data;
    public string Name;

    public static HxFont Load(string png) {
        HxFont f = new HxFont();
        f.Name = Path.GetFileName(png);
        string txt = Path.ChangeExtension(png, ".txt");
        if (!File.Exists(txt)) throw new HxMapException(f.Name + ": no " + Path.GetFileName(txt) + " beside it to say which character each cell is");
        StringBuilder chars = new StringBuilder();
        int space = 4, gap = 1, n = 0;
        foreach (string raw in File.ReadAllLines(txt, Encoding.UTF8)) {
            n++;
            if (raw.StartsWith("chars ")) { chars.Append(raw.Substring(6)); continue; }
            string l = raw;
            int h = l.IndexOf('#');
            if (h >= 0) l = l.Substring(0, h);
            l = l.Trim();
            if (l.Length == 0) continue;
            string[] w = l.Split(new char[] { ' ', '\t' }, StringSplitOptions.RemoveEmptyEntries);
            if (w[0] == "space" && w.Length == 2) space = int.Parse(w[1]);
            else if (w[0] == "gap" && w.Length == 2) gap = int.Parse(w[1]);
            else throw new HxMapException(Path.GetFileName(txt) + " line " + n + ": chars, space or gap");
        }
        HxImage m = HxImage.Load(png);
        if (m.W % 16 != 0 || m.H % 16 != 0) throw new HxMapException(f.Name + ": " + m.W + "x" + m.H + " isn't whole 16x16 cells");
        int cols = m.W / 16;
        string cs = chars.ToString();
        if (cs.Length > cols * (m.H / 16)) throw new HxMapException(f.Name + ": " + cs.Length + " characters for " + cols * (m.H / 16) + " cells");
        f.Count = cs.Length + 2;
        if (f.Count > 32767) throw new HxMapException(f.Name + ": more than 32,765 glyphs");
        f.Data = new byte[f.Count * 64];
        Encoding.ASCII.GetBytes("HXF1").CopyTo(f.Data, 0);
        f.Data[4] = (byte) f.Count; f.Data[5] = (byte) (f.Count >> 8);
        f.Data[6] = Rows;
        f.Adv.Add(0);
        f.Adv.Add(space);
        f.Data[64] = (byte) space;
        f.Data[65] = 1;
        f.Of[' '] = 1;
        for (int i = 0; i < cs.Length; i++) {
            char c = cs[i];
            if (f.Of.ContainsKey(c)) throw new HxMapException(Path.GetFileName(txt) + ": '" + c + "' is there twice");
            int cx = (i % cols) * 16, cy = (i / cols) * 16;
            bool[,] ink = new bool[16, 16];
            int x0 = 16, x1 = -1;
            for (int y = 0; y < 16; y++)
                for (int x = 0; x < 16; x++) {
                    if (m.Px[(cy + y) * m.W + cx + x] == 0) continue;
                    if (y >= Rows - 1 || x >= 15) throw new HxMapException(f.Name + ": '" + c + "' has ink past the top 11 rows or the left 15 columns of its cell");
                    ink[x, y] = true;
                    x0 = Math.Min(x0, x);
                    x1 = Math.Max(x1, x);
                }
            if (x1 < 0) throw new HxMapException(f.Name + ": '" + c + "' has no ink");
            int g = i + 2, at = g * 64;
            f.Of[c] = g;
            f.Adv.Add(x1 - x0 + 1 + gap);
            f.Data[at] = (byte) (x1 - x0 + 1 + gap);
            for (int y = 0; y < Rows; y++) {
                int tx = 0, sh = 0;
                for (int x = 0; x < 16; x++) {
                    int sx = x + x0;
                    bool on = sx < 16 && ink[sx, y];
                    bool sd = !on && ((sx - 1 >= 0 && sx - 1 < 16 && ink[sx - 1, y]) ||
                                      (y > 0 && sx < 16 && ink[sx, y - 1]) ||
                                      (y > 0 && sx - 1 >= 0 && sx - 1 < 16 && ink[sx - 1, y - 1]));
                    if (on) tx |= 0x8000 >> x;
                    if (sd) sh |= 0x8000 >> x;
                }
                f.Data[at + 16 + y * 4] = (byte) tx;
                f.Data[at + 17 + y * 4] = (byte) (tx >> 8);
                f.Data[at + 18 + y * 4] = (byte) sh;
                f.Data[at + 19 + y * 4] = (byte) (sh >> 8);
            }
        }
        return f;
    }

    public static string Build(string png, string outHxf) {
        HxFont f = Load(png);
        File.WriteAllBytes(outHxf, f.Data);
        return f.Name + ": " + (f.Count - 2) + " glyphs and the space, " + f.Data.Length + " bytes";
    }
}

// A face: a 48x48 sheet of 16 colours, colour 0 see-through. Out comes its 36
// tiles, 6 rows of 6 (a DMA a row), then its 16 colours: 1,184 bytes.
public class HxFace {
    public static string Build(string png, string outFace) {
        HxImage m = HxImage.Load(png);
        if (m.W != 48 || m.H != 48) throw new HxMapException(m.Name + ": a face is 48x48, and this is " + m.W + "x" + m.H);
        byte[] o = new byte[1152 + 32];
        for (int ty = 0; ty < 6; ty++)
            for (int tx = 0; tx < 6; tx++) {
                int c = (ty * 6 + tx) * 32;
                for (int y = 0; y < 8; y++) {
                    int p0 = 0, p1 = 0, p2 = 0, p3 = 0;
                    for (int x = 0; x < 8; x++) {
                        int v = m.Px[(ty * 8 + y) * 48 + tx * 8 + x];
                        if (v > 15) throw new HxMapException(m.Name + ": a face has 16 colours, and this uses colour " + v);
                        p0 |= (v & 1) << (7 - x);
                        p1 |= ((v >> 1) & 1) << (7 - x);
                        p2 |= ((v >> 2) & 1) << (7 - x);
                        p3 |= ((v >> 3) & 1) << (7 - x);
                    }
                    o[c + y * 2] = (byte) p0;
                    o[c + y * 2 + 1] = (byte) p1;
                    o[c + 16 + y * 2] = (byte) p2;
                    o[c + 17 + y * 2] = (byte) p3;
                }
            }
        for (int i = 0; i < 16 && i < m.Pal.Length; i++) {
            Color cl = m.Pal[i];
            int v = (cl.R >> 3) | ((cl.G >> 3) << 5) | ((cl.B >> 3) << 10);
            o[1152 + i * 2] = (byte) v;
            o[1153 + i * 2] = (byte) (v >> 8);
        }
        File.WriteAllBytes(outFace, o);
        return m.Name + ": 1,184 bytes";
    }
}

// A script: entries of text, laid out for the box with the font it names.
//
//   font main                              gfx\fonts\main.png, what it's measured in
//   == keeper face=keeper side=left        an entry, its face and where it goes
//   Words, wrapped to the box.             a paragraph: lines until a blank one
//                                          a blank line: a pause, then the next scrolls in
//   --                                     a pause, then a new page
//   == argue side=both left=keeper right=ned   a face in each seat, the text between
//   == sign align=center wrap=off          no face, each line its own and centred
//
// The .hxt: "HXT1", entries (2), faces (2), each entry's offset (4 each), each
// face's name's offset (4 each), the names, then the entries, none across a
// 64 KB boundary, so load it at one. An entry is the seats it shows (2: bit 0
// left, bit 1 right) and the face in each (2 each, 0 for none), then words: a
// glyph, $8000 | x for a line at pixel x of the canvas, $FFFE a pause, $FFFD a
// new page, $FFFF the end.
public class HxScript {
    class Entry { public string Name; public int Side, Left, Right; public bool Center, Keep; public List<int> Ops = new List<int>(); }

    static int FaceOf(List<string> faces, string name) {
        int fi = faces.IndexOf(name);
        if (fi < 0) { faces.Add(name); fi = faces.Count - 1; }
        return fi + 1;
    }

    public static string Build(string txt, string fontDir, string outHxt, string outH) {
        string file = Path.GetFileName(txt);
        string prefix = Ident(Path.GetFileNameWithoutExtension(txt));
        HxFont font = null;
        List<Entry> entries = new List<Entry>();
        List<string> faces = new List<string>();
        Entry e = null;
        List<string> para = new List<string>();
        int pending = 0;            // what comes before the next paragraph: 0, a pause, a page
        int n = 0, paraLine = 0;
        string[] lines = File.ReadAllLines(txt, Encoding.UTF8);
        for (int li = 0; li <= lines.Length; li++) {
            string raw = li < lines.Length ? lines[li].TrimEnd() : null;
            n = li + 1;
            bool blank = raw == null || raw.Trim().Length == 0;
            bool head = raw != null && raw.StartsWith("==");
            bool page = raw != null && raw.Trim() == "--";
            if (raw != null && raw.StartsWith("#")) continue;
            if (blank || head || page) {
                if (para.Count > 0) {
                    if (e == null) throw new HxMapException(file + " line " + paraLine + ": text before the first == entry");
                    if (pending == 1) e.Ops.Add(0xFFFE);
                    if (pending == 2) { e.Ops.Add(0xFFFE); e.Ops.Add(0xFFFD); }
                    if (e.Keep) for (int k = 0; k < para.Count; k++) Layout(font, e, para[k], file, paraLine + k, true);
                    else Layout(font, e, string.Join(" ", para.ToArray()), file, paraLine, false);
                    para.Clear();
                    pending = 1;
                }
                if (page && e != null) pending = 2;
                if (head) {
                    if (e != null) e.Ops.Add(0xFFFF);
                    if (font == null) throw new HxMapException(file + " line " + n + ": a font line comes first");
                    string[] w = raw.Substring(2).Trim().Split(new char[] { ' ', '\t' }, StringSplitOptions.RemoveEmptyEntries);
                    if (w.Length == 0) throw new HxMapException(file + " line " + n + ": == and a name");
                    e = new Entry();
                    e.Name = w[0];
                    string side = null, face = null, left = null, right = null;
                    for (int k = 1; k < w.Length; k++) {
                        string[] kv = w[k].Split('=');
                        if (kv.Length != 2) throw new HxMapException(file + " line " + n + ": " + w[k] + "?");
                        if (kv[0] == "face") face = kv[1];
                        else if (kv[0] == "left") left = kv[1];
                        else if (kv[0] == "right") right = kv[1];
                        else if (kv[0] == "side") side = kv[1];
                        else if (kv[0] == "align" && (kv[1] == "center" || kv[1] == "left")) e.Center = kv[1] == "center";
                        else if (kv[0] == "wrap" && (kv[1] == "on" || kv[1] == "off")) e.Keep = kv[1] == "off";
                        else throw new HxMapException(file + " line " + n + ": face=, left=, right=, side=left|right|both|none, align=left|center or wrap=on|off");
                    }
                    if (side == null) side = left != null && right != null ? "both" : left != null || (face != null && right == null) ? "left" : right != null ? "right" : "none";
                    if (side == "left") e.Side = 1; else if (side == "right") e.Side = 2; else if (side == "both") e.Side = 3; else if (side == "none") e.Side = 0;
                    else throw new HxMapException(file + " line " + n + ": side=left, right, both or none");
                    if (face != null && e.Side == 1 && left == null) left = face;
                    else if (face != null && e.Side == 2 && right == null) right = face;
                    else if (face != null) throw new HxMapException(file + " line " + n + ": face= is for side=left or right; both takes left= and right=");
                    if ((e.Side & 1) != 0 && left == null) throw new HxMapException(file + " line " + n + ": the left seat needs a face: face= or left=");
                    if ((e.Side & 2) != 0 && right == null) throw new HxMapException(file + " line " + n + ": the right seat needs a face: face= or right=");
                    if ((e.Side & 1) == 0 && left != null) throw new HxMapException(file + " line " + n + ": left= but side isn't left or both");
                    if ((e.Side & 2) == 0 && right != null) throw new HxMapException(file + " line " + n + ": right= but side isn't right or both");
                    if (left != null) e.Left = FaceOf(faces, left);
                    if (right != null) e.Right = FaceOf(faces, right);
                    foreach (Entry o in entries) if (o.Name == e.Name) throw new HxMapException(file + " line " + n + ": " + e.Name + " is there twice");
                    entries.Add(e);
                    pending = 0;
                }
                continue;
            }
            string t = raw.Trim();
            if (t.StartsWith("font ") && e == null && para.Count == 0) {
                font = HxFont.Load(Path.Combine(fontDir, t.Substring(5).Trim() + ".png"));
                continue;
            }
            if (para.Count == 0) paraLine = n;
            para.Add(t);
        }
        if (e != null) e.Ops.Add(0xFFFF);
        if (entries.Count == 0) throw new HxMapException(file + ": no == entries");

        // the file
        List<byte> o2 = new List<byte>();
        int headLen = 8 + 4 * entries.Count + 4 * faces.Count;
        byte[] hdr = new byte[headLen];
        List<byte> names = new List<byte>();
        int[] nameAt = new int[faces.Count];
        for (int i = 0; i < faces.Count; i++) {
            nameAt[i] = headLen + names.Count;
            names.AddRange(Encoding.ASCII.GetBytes(faces[i]));
            names.Add(0);
        }
        int at = headLen + names.Count;
        if ((at & 1) != 0) { names.Add(0); at++; }
        List<byte> body = new List<byte>();
        int[] entAt = new int[entries.Count];
        foreach (Entry x in entries) {
            int len = 6 + x.Ops.Count * 2;
            if (len > 0x10000) throw new HxMapException(file + ": " + x.Name + " is more than 64 KB");
            if ((at & 0xFFFF) + len > 0x10000) { int pad = 0x10000 - (at & 0xFFFF); for (int k = 0; k < pad; k++) body.Add(0); at += pad; }
            entAt[entries.IndexOf(x)] = at;
            body.Add((byte) x.Side); body.Add(0);
            body.Add((byte) x.Left); body.Add((byte) (x.Left >> 8));
            body.Add((byte) x.Right); body.Add((byte) (x.Right >> 8));
            foreach (int v in x.Ops) { body.Add((byte) v); body.Add((byte) (v >> 8)); }
            at += len;
        }
        Encoding.ASCII.GetBytes("HXT1").CopyTo(hdr, 0);
        hdr[4] = (byte) entries.Count; hdr[5] = (byte) (entries.Count >> 8);
        hdr[6] = (byte) faces.Count; hdr[7] = (byte) (faces.Count >> 8);
        for (int i = 0; i < entries.Count; i++) Put32(hdr, 8 + i * 4, entAt[i]);
        for (int i = 0; i < faces.Count; i++) Put32(hdr, 8 + entries.Count * 4 + i * 4, nameAt[i]);
        o2.AddRange(hdr);
        o2.AddRange(names);
        o2.AddRange(body);
        File.WriteAllBytes(outHxt, o2.ToArray());

        StringBuilder h = new StringBuilder();
        h.Append("/* " + file + ", made by hx-text: hx_box_say's entries and hx_box_face_name's faces */\n");
        for (int i = 0; i < entries.Count; i++) h.Append("#define " + prefix + "_" + Ident(entries[i].Name) + " " + i + "\n");
        for (int i = 0; i < faces.Count; i++) h.Append("#define " + prefix + "_FACE_" + Ident(faces[i]) + " " + (i + 1) + "\n");
        File.WriteAllText(outH, h.ToString(), Encoding.ASCII);
        return file + ": " + entries.Count + " entries, " + faces.Count + " faces, " + o2.Count + " bytes, in " + font.Name;
    }

    // a paragraph's lines: word-wrapped to the box beside its face, or none
    static void Layout(HxFont font, Entry e, string text, string file, int line, bool whole) {
        // the canvas is 240 wide: a face takes 48 and a gap 4, the edges 4 each
        int x0 = (e.Side & 1) != 0 ? 52 : 4, width = e.Side == 0 ? 232 : e.Side == 3 ? 136 : 184;
        string[] words = text.Split(new char[] { ' ' }, StringSplitOptions.RemoveEmptyEntries);
        List<int> cur = new List<int>();
        int w = 0;
        foreach (string word in words) {
            List<int> g = new List<int>();
            int ww = 0;
            foreach (char c in word) {
                int gi;
                if (!font.Of.TryGetValue(c, out gi)) throw new HxMapException(file + " line " + line + ": '" + c + "' isn't in " + font.Name);
                g.Add(gi);
                ww += font.Adv[gi];
            }
            if (ww > width) throw new HxMapException(file + " line " + line + ": \"" + word + "\" is wider than the box");
            int need = cur.Count > 0 ? w + font.Adv[1] + ww : ww;
            if (need > width && whole) throw new HxMapException(file + " line " + line + ": wrap=off, and this line is wider than the box");
            if (need > width) {
                Emit(e, cur, w, x0, width);
                cur.Clear();
                w = 0;
                need = ww;
            }
            if (cur.Count > 0) cur.Add(1);
            cur.AddRange(g);
            w = need;
        }
        if (cur.Count > 0) Emit(e, cur, w, x0, width);
    }

    static void Emit(Entry e, List<int> glyphs, int w, int x0, int width) {
        int x = e.Center ? x0 + (width - w) / 2 : x0;
        e.Ops.Add(0x8000 | x);
        e.Ops.AddRange(glyphs);
    }

    static string Ident(string s) {
        StringBuilder b = new StringBuilder();
        foreach (char c in s.ToUpperInvariant()) b.Append(char.IsLetterOrDigit(c) && c < 128 ? c : '_');
        return b.ToString();
    }

    static void Put32(byte[] o, int at, int v) {
        o[at] = (byte) v; o[at + 1] = (byte) (v >> 8); o[at + 2] = (byte) (v >> 16); o[at + 3] = (byte) (v >> 24);
    }
}
