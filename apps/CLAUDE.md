# Programs with windows

Each in `apps/<name>/` with its `.desktop` (`X-MyOS-Windowed`, `X-MyOS-Extensions` for the files it opens). Widgets: `lib/libgui`.

- `fileman`: `fileman.c` window; `archives.c` archives (libarchive) as steps of `lib/libfileops`, no GUI in it (`make test T=host-files`).
- `music`: `engine.c` playback thread (gapless), `playlist.c`, `view.c`, `equalizer.c`. One player per user: service "music" (`music_remote.h`), media keys come from the shell.
- `video`: in the image only after `make ffmpeg`. `player*.c` = engine without GUI (reader, video and audio threads, one mutex; a seek raises a number and older work is thrown away), `picture.c` scaling and HDR, `subtitles.c`, `folder.c`, `view.c`.
- `browser`: a window around `lib/libweb`. `browser.c` window, tabs, commands, loop; `view.c` the picture of the page and its input; `ask.c` what pages ask for (messages, files, lists, menus); `calendar.c` the window of date fields; `fonts.c` fonts of fontd. Settings and storage of sites: `~/.browser`.
- `term`: pty + `lib/libvtscreen`. `settings` (the own account and the desktop of the start; authd decides), `textedit`, `pngview`, `procmon`, `screenshot` (`gui_capture`): one file each.
