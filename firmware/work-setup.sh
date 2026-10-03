#!/bin/sh
# work-setup.sh -- lay out an editable firmware work tree.
#
# Creates two trees under build/firmware-work/:
#
#   pristine/   the submodule's src/ + utils/ exactly as pinned
#   work/       the same, with firmware/sd2snes-hx422.patch applied
#
# Edit files under work/ with ordinary tools, then run work-regen.sh to turn
# the difference back into firmware/sd2snes-hx422.patch.
#
# This exists because the ARM changes live in a patch against stock sd2snes,
# and hand-replicating the export-patch-diff cycle has gone wrong repeatedly:
# a `diff` that exits 1 breaks an && chain, and a firmware then builds green
# while claiming a fix the patch does not contain. Here the steps are fixed
# and work-regen.sh verifies the result re-applies before installing it.
#
#   & C:\msys64\usr\bin\bash.exe firmware/work-setup.sh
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

[ -f "$sub/src/Makefile" ] || { echo "!! submodule not checked out: git submodule update --init"; exit 1; }

rev=$(git -C "$sub" rev-parse --short HEAD)
echo "=== export pristine src/ + utils/ from the submodule ($rev) ==="
rm -rf "$wk"
mkdir -p "$wk/pristine" "$wk/work"
# autocrlf off, twice: the patch is LF, so both trees must hold LF blobs or
# the diff comes out as every line changed.
git -C "$sub" -c core.autocrlf=false archive HEAD src utils | tar -x -C "$wk/pristine"
git -C "$sub" -c core.autocrlf=false archive HEAD src utils | tar -x -C "$wk/work"

echo "=== apply sd2snes-hx422.patch to work/ ==="
# build/ sits inside this repo's worktree; the ceiling stops git discovering
# it, so `git apply` acts as a plain patch tool relative to work/.
( cd "$wk/work" && GIT_CEILING_DIRECTORIES="$(cygpath -m "$repo/build")" \
    git -c core.autocrlf=false apply -v "$(cygpath -m "$here/sd2snes-hx422.patch")" )

echo "=== record the pinned revision, so regen can refuse a stale tree ==="
echo "$rev" > "$wk/.submodule-rev"

echo
echo "work tree ready:"
echo "  edit   $wk/work/src/..."
echo "  then   firmware/work-regen.sh"
