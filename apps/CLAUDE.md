# Programs with windows

Each in `apps/<name>/` with its `.desktop` (`X-MyOS-Windowed`, `X-MyOS-Extensions` for the files it opens). Widgets: `lib/libgui`.

- `fileman`: `fileman.c` window; `fileops.c` copy, move, delete, archives (libarchive) in a thread, no GUI in it (`make test T=host-files`).
- `music`: `engine.c` playback thread (gapless), `playlist.c`, `view.c`, `equalizer.c`. One player per user: service "music" (`music_remote.h`), media keys come from the shell.
- `video`: in the image only after `make ffmpeg`. `player*.c` = engine without GUI (reader, video and audio threads, one mutex; a seek raises a number and older work is thrown away), `picture.c` scaling and HDR, `subtitles.c`, `folder.c`, `view.c`.
- `term`: pty + `lib/libvtscreen`. `settings` (the own account and the desktop of the start; authd decides), `textedit`, `pngview`, `procmon`, `screenshot` (`gui_capture`): one file each.
