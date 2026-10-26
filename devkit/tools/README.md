# devkit/tools: where the tools go

Each folder here is a place to drop one tool. Git ignores everything in
them except their READMEs, so a checkout stays small. A devkit release will
come with them already filled in, along with each one's license.

| Folder | What goes in it | Needed for |
|---|---|---|
| `pvsneslib/` | PVSnesLib 4.5.0 for Windows, unzipped | **building any game** (`build.ps1`) |
| `msys2/` | (optional) notes on MSYS2: the install lives at `C:\msys64` | building the media tools (gcc) |
| `ffmpeg/` | `ffmpeg.exe` (and `ffprobe.exe`) | encoding FMV (`.hxv`) and converting audio |
| `hx421/` | a checkout of the HX-421 repo, branch `fmv-height-option` | only the 240×200 FMV mode's tile encoder |

Only `pvsneslib/` is needed to build and run a game. Everything else is
for making FMV.

Each tool keeps its own license. When you drop one in, keep its license
file next to it (`LICENSE`, `COPYING`, ...). A release has to carry them.
