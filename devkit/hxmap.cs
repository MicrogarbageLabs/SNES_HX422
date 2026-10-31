/*
 * hxmap.cs -- the map tool's work: an area's PNGs into one .hxm file.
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

public struct HxUse {
    public int Tile;
    public bool H, V;
    public HxUse(int t, bool h, bool v) { Tile = t; H = h; V = v; }
}

public class HxAnim {
    public string Name;
    public int[] Holds;                    // vblanks each frame shows
    public List<HxTile[]> Slots = new List<HxTile[]>();     // for each tile: its frames
    public int Cycle { get { int s = 0; foreach (int h in Holds) s += h; return s; } }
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
        return m.Name + ": " + frames + " frames, " + o.Length + " bytes";
    }
}

public class HxMap {
    public const int MaxTiles = 232;
    public const int MaxAnim = 24;
    public const int FirstAnim = 232;
    public const int BlockRowBytes = 1024;

    public List<string> Log = new List<string>();
    string dir;
    Color?[] pal = new Color?[128];
    string[] palFrom = new string[128];

    List<HxTile> tiles = new List<HxTile>();
    Dictionary<string, HxUse> known = new Dictionary<string, HxUse>();
    List<HxAnim> anims = new List<HxAnim>();
    List<HxTile[]> animSlots = new List<HxTile[]>();
    int[] attr = new int[256];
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
                Remember(slot[0], FirstAnim + animSlots.Count);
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
                    if (tiles.Count == MaxTiles)
                        throw new HxMapException(m.Name + ": more than " + MaxTiles + " different tiles, at cell (" + x + "," + y + "): the area needs fewer, or splitting");
                    u = new HxUse(tiles.Count, false, false);
                    tiles.Add(t);
                    Remember(t, u.Tile);
                } else if (u.H || u.V) flipsSaved++;
                int ch = ((u.Tile & 7) << 1) | ((u.Tile >> 3) << 5);
                cells[y * w + x] = ch | (t.Pal << 10) | (priority << 13) | (u.H ? 0x4000 : 0) | (u.V ? 0x8000 : 0);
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

    static void Put16(byte[] b, int o, int v) { b[o] = (byte) v; b[o + 1] = (byte) (v >> 8); }
    static void Put32(byte[] b, int o, long v) { Put16(b, o, (int) (v & 0xFFFF)); Put16(b, o + 2, (int) ((v >> 16) & 0xFFFF)); }

    public void Build(string folder, string outFile) {
        dir = folder;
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
                if (w[0] != "anim" && w[0] != "attr") throw new HxMapException("map.txt line " + n + ": anim or attr, not " + w[0]);
                lines.Add(w);
                numbers.Add(n);
            }
        }
        for (int i = 0; i < lines.Count; i++)
            if (lines[i][0] == "anim") ReadAnim(lines[i], numbers[i]);
        PlaceAnims();

        bool has1 = File.Exists(Path.Combine(dir, "bg1.png")), has2 = File.Exists(Path.Combine(dir, "bg2.png"));
        if (!has1 && !has2) throw new HxMapException("no bg1.png or bg2.png");
        HxImage m1 = has1 ? Open("bg1.png") : null, m2 = has2 ? Open("bg2.png") : null;
        if (has1 && has2 && (m1.W != m2.W || m1.H != m2.H)) throw new HxMapException("bg1.png and bg2.png are different sizes");
        HxImage first = has1 ? m1 : m2;
        int width = first.W / 16, height = first.H / 16;
        if (first.W % 16 != 0 || first.H % 16 != 0) throw new HxMapException(first.Name + ": " + first.W + "x" + first.H + " isn't a multiple of 16");
        if (width < 32 || height < 32 || width > 1024 || height > 1024) throw new HxMapException("a map is 32 to 1024 cells each way, and this is " + width + "x" + height);

        // bg1 draws over the characters, bg2 under them
        int[] c1 = has1 ? MakeLayer(m1, 1) : null, c2 = has2 ? MakeLayer(m2, 0) : null;
        for (int i = 0; i < lines.Count; i++)
            if (lines[i][0] == "attr") ReadAttr(lines[i], numbers[i]);

        // The block: walk the common cycle, keep each different combination of
        // frames once, and a timeline of which one shows and for how long. Only
        // a change costs a DMA.
        long total = 1;
        int[] owner = new int[animSlots.Count];
        for (int a = 0; a < anims.Count; a++) {
            bool used = false;
            for (int s = 0; s < animSlots.Count; s++)
                if (anims[a].Slots.Contains(animSlots[s])) { owner[s] = a; used = true; }
            if (!used) continue;
            int cyc = anims[a].Cycle;
            total = total / Gcd((int) (total % cyc), cyc) * cyc;
            if (total > 2000000) throw new HxMapException(anims[a].Name + " stretches the animation cycle past 2,000,000 vblanks: shorten one");
        }
        List<int[]> stored = new List<int[]>();
        Dictionary<string, int> storedAt = new Dictionary<string, int>();
        List<int> stepFrame = new List<int>(), stepHold = new List<int>();
        if (animSlots.Count > 0) {
            string last = null;
            for (long t = 0; t < total; t++) {
                int[] now = new int[animSlots.Count];
                StringBuilder k = new StringBuilder();
                for (int s = 0; s < now.Length; s++) {
                    HxAnim a = anims[owner[s]];
                    int at = (int) (t % a.Cycle), fr = 0;
                    while (at >= a.Holds[fr]) { at -= a.Holds[fr]; fr++; }
                    now[s] = fr;
                    k.Append(fr).Append(',');
                }
                string key = k.ToString();
                if (key == last) {
                    stepHold[stepHold.Count - 1]++;
                    if (stepHold[stepHold.Count - 1] > 65535) throw new HxMapException("an animation holds one frame for more than 65,535 vblanks");
                    continue;
                }
                last = key;
                int index;
                if (!storedAt.TryGetValue(key, out index)) {
                    index = stored.Count;
                    storedAt[key] = index;
                    stored.Add(now);
                }
                stepFrame.Add(index);
                stepHold.Add(1);
            }
        }
        int rows = (animSlots.Count + 7) / 8;
        int blockLen = rows * BlockRowBytes;
        int blockFrames = stored.Count;
        if (blockFrames > 65535 || stepFrame.Count > 65535) throw new HxMapException("the animations need more than 65,535 block frames: shorten one");

        // the file
        const int HEADER = 72;
        int offPal = HEADER, offAttr = offPal + 256, offChr = offAttr + 256;
        int lastRow = (tiles.Count - 1) >> 3;
        int chrLen = (lastRow + 1) * BlockRowBytes;
        long offBlock = offChr + chrLen;
        long pos = offBlock;
        long[] frameAt = new long[blockFrames];
        for (int f = 0; f < blockFrames; f++) {
            if ((pos & 0xFFFF) + blockLen > 0x10000) pos = (pos + 0xFFFF) & ~0xFFFFL;     // a DMA can't cross a bank
            frameAt[f] = pos;
            pos += blockLen;
        }
        long offSteps = pos;
        pos += stepFrame.Count * 6L;
        // Each layer twice, by rows and by columns, so a strip is one DMA straight
        // from here with nothing copied. Strides are powers of two and sections
        // start on a bank, so no row or column crosses one.
        int rowStride = 64, colStride = 64;
        while (rowStride < width * 2) rowStride *= 2;
        while (colStride < height * 2) colStride *= 2;
        long rowBytes = height * (long) rowStride, colBytes = width * (long) colStride;
        long[] offs = new long[4];
        for (int i = 0; i < 4; i++) {
            bool used = (i & 1) == 0 ? has1 : has2;
            if (!used) continue;
            pos = (pos + 0xFFFF) & ~0xFFFFL;
            offs[i] = pos;
            pos += i < 2 ? rowBytes : colBytes;
        }
        long size = pos;
        if (size > 0x400000) throw new HxMapException("the file would be " + size + " bytes: more than the 4 MB of cart memory");
        byte[] o = new byte[size];

        Encoding.ASCII.GetBytes("HXM1", 0, 4, o, 0);
        Put16(o, 4, width);
        Put16(o, 6, height);
        Put16(o, 8, (has1 ? 1 : 0) | (has2 ? 2 : 0));
        Put16(o, 10, tiles.Count);
        Put16(o, 12, blockFrames);
        Put16(o, 14, stepFrame.Count);
        Put32(o, 16, offPal);
        Put32(o, 20, offAttr);
        Put32(o, 24, offChr);
        Put32(o, 28, chrLen);
        Put32(o, 32, offBlock);
        Put16(o, 36, blockLen);
        Put16(o, 38, animSlots.Count);
        Put32(o, 40, offs[0]);
        Put32(o, 44, offs[1]);
        Put32(o, 48, size);
        Put32(o, 52, offSteps);
        Put32(o, 56, offs[2]);
        Put32(o, 60, offs[3]);
        Put16(o, 64, rowStride);
        Put16(o, 66, colStride);

        for (int i = 0; i < 128; i++) {
            if (pal[i] == null) continue;
            Color c = pal[i].Value;
            Put16(o, offPal + i * 2, (c.R >> 3) | ((c.G >> 3) << 5) | ((c.B >> 3) << 10));
        }
        for (int i = 0; i < 256; i++) o[offAttr + i] = (byte) attr[i];
        for (int t = 1; t < tiles.Count; t++)
            tiles[t].Write(o, offChr + (t >> 3) * BlockRowBytes + (t & 7) * 64);

        for (int f = 0; f < blockFrames; f++)
            for (int s = 0; s < animSlots.Count; s++)
                animSlots[s][stored[f][s]].Write(o, (int) frameAt[f] + (s >> 3) * BlockRowBytes + (s & 7) * 64);
        for (int i = 0; i < stepFrame.Count; i++) {
            Put32(o, (int) offSteps + i * 6, frameAt[stepFrame[i]]);
            Put16(o, (int) offSteps + i * 6 + 4, stepHold[i]);
        }

        for (int layer = 0; layer < 2; layer++) {
            int[] cells = layer == 0 ? c1 : c2;
            if (cells == null) continue;
            for (int y = 0; y < height; y++)
                for (int x = 0; x < width; x++) {
                    Put16(o, (int) (offs[layer] + y * (long) rowStride) + x * 2, cells[y * width + x]);
                    Put16(o, (int) (offs[2 + layer] + x * (long) colStride) + y * 2, cells[y * width + x]);
                }
        }
        File.WriteAllBytes(outFile, o);

        Log.Add(width + "x" + height + " cells, " + (has1 && has2 ? "two layers" : "one layer"));
        Log.Add((tiles.Count - 1) + " of " + (MaxTiles - 1) + " static tiles, from " + (cellsSeen - cellsEmpty) + " filled cells; " + flipsSaved + " cells used a flip");
        if (animSlots.Count > 0)
            Log.Add(animSlots.Count + " of " + MaxAnim + " animated tiles: " + blockFrames + " block frames of " + blockLen + " B (" + (blockFrames * (long) blockLen / 1024) + " KB), " + stepFrame.Count + " changes in a " + total + "-vblank cycle");
        Log.Add(size + " bytes");
    }
}
