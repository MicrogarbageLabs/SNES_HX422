# devkit/tools/ffmpeg

Put `ffmpeg.exe` here (a static Windows build). The FMV encoder
(`tools/encode-hxv.ps1`) uses it to cut and scale the video and to level
the soundtracks. It is also how you'd convert any audio into the WAVs a
game loads, e.g.:

    ffmpeg -i jump.flac -ac 1 -ar 22050 -c:a pcm_s16le jump.wav
    ffmpeg -i theme.flac -ac 2 -ar 44100 -c:a pcm_s16le music.wav

**Not wired up yet:** for now the encoder looks in PATH, the repo's
`tools/` and MSYS2's mingw64, but not in this folder.

License: ffmpeg is LGPL or GPL depending on the build. Keep the build's
license files.
