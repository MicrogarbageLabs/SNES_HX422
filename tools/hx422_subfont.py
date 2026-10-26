"""hx422_subfont.py -- build the subtitle renderer's font (third_party/shinonome).

Merges two Shinonome 12-dot BDF fonts (public domain, /efont/; from Debian's
xfonts-shinonome 0.9.11 source) into one BDF indexed by Unicode, which
hx422_subrender.c reads:

  shnm6x12a.bdf  ISO 8859-1, 6x12: Latin (U+0020-U+00FF)
  shnmk12p.bdf   JIS X 0208, 12x12 gothic, proportional: kana, kanji, symbols

JIS codes go to Unicode through Python's EUC-JP codec (EUC-JP is JIS X 0208
with the high bits set). Where both fonts have a character, the Latin one
wins. Glyphs keep their BDF metrics (DWIDTH, BBX).

  py tools/hx422_subfont.py <shinonome bdf dir> third_party/shinonome/shnm12u.bdf

Public domain (CC0). No warranty.
"""
import os
import sys


def glyphs(path):
    """yield (encoding, dwidth, bbx, bitmap rows) from a BDF file"""
    with open(path, encoding="latin-1") as f:
        enc = dw = bbx = None
        rows = None
        for line in f:
            w = line.split()
            if not w:
                continue
            if w[0] == "ENCODING":
                enc = int(w[1])
            elif w[0] == "DWIDTH":
                dw = int(w[1])
            elif w[0] == "BBX":
                bbx = tuple(int(v) for v in w[1:5])
            elif w[0] == "BITMAP":
                rows = []
            elif w[0] == "ENDCHAR":
                yield enc, dw, bbx, rows
                enc = dw = bbx = rows = None
            elif rows is not None:
                rows.append(w[0])


def main():
    src, out = sys.argv[1], sys.argv[2]
    font = {}
    for enc, dw, bbx, rows in glyphs(os.path.join(src, "shnmk12p.bdf")):
        try:
            ch = bytes([0x80 | (enc >> 8), 0x80 | (enc & 0xFF)]).decode("euc_jp")
        except UnicodeDecodeError:
            continue
        if len(ch) == 1:
            font[ord(ch)] = (dw, bbx, rows)
    nj = len(font)
    for enc, dw, bbx, rows in glyphs(os.path.join(src, "shnm6x12a.bdf")):
        if 0x20 <= enc <= 0x7E or 0xA0 <= enc <= 0xFF:
            font[enc] = (dw, bbx, rows)
    os.makedirs(os.path.dirname(out), exist_ok=True)
    with open(out, "w", encoding="ascii", newline="\n") as o:
        o.write("STARTFONT 2.1\n")
        o.write("COMMENT Shinonome 12 (public domain, /efont/): shnm6x12a + shnmk12p, by Unicode\n")
        o.write("COMMENT made by tools/hx422_subfont.py\n")
        o.write("FONT -Shinonome-Gothic-Medium-R-Normal--12-110-75-75-P-60-ISO10646-1\n")
        o.write("SIZE 12 75 75\nFONTBOUNDINGBOX 12 12 0 -2\n")
        o.write("STARTPROPERTIES 2\nFONT_ASCENT 10\nFONT_DESCENT 2\nENDPROPERTIES\n")
        o.write("CHARS %d\n" % len(font))
        for cp in sorted(font):
            dw, bbx, rows = font[cp]
            o.write("STARTCHAR U+%04X\nENCODING %d\nSWIDTH %d 0\nDWIDTH %d 0\n" % (cp, cp, dw * 1000 // 12, dw))
            o.write("BBX %d %d %d %d\nBITMAP\n" % bbx)
            for r in rows:
                o.write(r + "\n")
            o.write("ENDCHAR\n")
        o.write("ENDFONT\n")
    print("%s: %d glyphs (%d from JIS X 0208)" % (out, len(font), nj))


if __name__ == "__main__":
    main()
