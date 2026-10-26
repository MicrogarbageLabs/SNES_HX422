# Shinonome 12 (東雲フォント), merged by Unicode

`shnm12u.bdf` is the subtitle font for `tools/hx422_subrender.c`: Shinonome's 12-dot
`shnm6x12a` (Latin-1) and `shnmk12p` (JIS X 0208 proportional gothic), merged into one BDF
indexed by Unicode by `tools/hx422_subfont.py` (7,059 glyphs).

- **Source:** Debian's `xfonts-shinonome_0.9.11.orig.tar.gz`
  (http://ftp.debian.org/debian/pool/main/x/xfonts-shinonome/), the /efont/ project's
  release (original author Yasuyuki Furukawa).
- **Licence: public domain.** From the package's copyright file: all font data, documents and
  scripts in the archive are provided as public domain; since copyright can't be waived under
  Japanese law, the authors declare they will not exercise their rights. Free modification,
  conversion to other formats, embedding and redistribution are allowed, with no warranty.

To rebuild: `py tools/hx422_subfont.py <the archive's bdf directory> third_party/shinonome/shnm12u.bdf`
