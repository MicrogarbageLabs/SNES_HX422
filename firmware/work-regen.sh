#!/bin/sh
# work-regen.sh -- turn build/firmware-work/work back into the patch.
#
# Diffs work/ against pristine/, checks the result actually re-applies to a
# fresh pristine tree, and only then installs it as
# firmware/sd2snes-hx422.patch. Pass one or more paths to limit the diff;
# with no arguments it diffs src/ and utils/ whole.
#
# The verify step is the point. A patch that is written but not checked has
# shipped before: the build goes green against the work tree it was derived
# from while the installed patch is missing a hunk. Here nothing is installed
# until a clean tree has accepted it.
#
#   & C:\msys64\usr\bin\bash.exe firmware/work-regen.sh
set -e
export PATH=/c/msys64/mingw64/bin:/c/msys64/usr/bin:$PATH

command -v git >/dev/null 2>&1 || {
  for g in "/c/Program Files/Git/cmd" "/c/Program Files/Git/bin"; do
    [ -x "$g/git.exe" ] && { PATH="$g:$PATH"; break; }
  done
}
command -v git >/dev/null 2>&1 || { echo "!! git not found (need Git for Windows)"; exit 1; }

here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/.." && pwd)
sub="$repo/third_party/sd2snes"
wk="$repo/build/firmware-work"
patch="$here/sd2snes-hx422.patch"

[ -d "$wk/work" ] || { echo "!! no work tree -- run firmware/work-setup.sh"; exit 1; }

# A work tree exported from a different submodule revision would silently
# fold unrelated upstream changes into our patch.
rev=$(git -C "$sub" rev-parse --short HEAD)
was=$(cat "$wk/.submodule-rev" 2>/dev/null || echo "?")
[ "$rev" = "$was" ] || {
  echo "!! work tree was exported from $was but the submodule is now $rev"
  echo "!! re-run firmware/work-setup.sh (your edits under work/ would be lost)"
  exit 1
}

[ $# -gt 0 ] && paths="$@" || paths="src utils"

echo "=== diff work/ against pristine/ ($paths) ==="
# --no-index: neither tree is a repo. Exits 1 when they differ, which is the
# normal case, so it must not sit in an && chain -- hence the explicit test.
( cd "$wk" && git -c core.autocrlf=false diff --no-index --no-color \
    -- "$(for p in $paths; do printf 'pristine/%s ' "$p"; done)" >/dev/null 2>&1 ) || true
( cd "$wk" && for p in $paths; do
    git -c core.autocrlf=false diff --no-index --no-color "pristine/$p" "work/$p" || true
  done ) | sed -e 's|^--- a/pristine/|--- a/|' \
               -e 's|^+++ b/work/|+++ b/|' \
               -e 's|^diff --git a/pristine/\(.*\) b/work/\(.*\)$|diff --git a/\1 b/\2|' \
               -e '/^index [0-9a-f]*\.\.[0-9a-f]* /d' \
         > "$wk/regen.patch"

if [ ! -s "$wk/regen.patch" ]; then
  echo "!! the work tree is identical to pristine -- nothing to install"
  echo "!! (did work-setup.sh fail to apply the existing patch?)"
  exit 1
fi

echo "=== verify it applies to a fresh pristine tree ==="
rm -rf "$wk/verify"
mkdir -p "$wk/verify"
git -C "$sub" -c core.autocrlf=false archive HEAD src utils | tar -x -C "$wk/verify"
( cd "$wk/verify" && GIT_CEILING_DIRECTORIES="$(cygpath -m "$repo/build")" \
    git -c core.autocrlf=false apply --check -v "$(cygpath -m "$wk/regen.patch")" ) || {
  echo "!! the regenerated patch does not apply cleanly -- NOT installing"
  echo "!! left at $wk/regen.patch for inspection"
  exit 1
}

echo "=== install ==="
old=$(wc -l < "$patch" 2>/dev/null || echo 0)
cp "$wk/regen.patch" "$patch"
new=$(wc -l < "$patch")
echo "firmware/sd2snes-hx422.patch: $old -> $new lines"
echo "files touched:"
grep '^+++ b/' "$patch" | sed 's|^+++ b/|  |'
echo
echo "now build:  firmware/build-firmware.sh"
