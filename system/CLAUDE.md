# System programs

Programs talk over channels found in init's service registry (`libsys/svc.h`). Every service is one `mx_waitset` loop: no polling (what changes elsewhere: `mx_event_subscribe`), and nothing in it that blocks for long (a slow disk, a password check in another service). Protocols have a version: raise it when a message changes.

## init (`core/init`)

pid 1, reads `/config/init/init.cfg` (format explained in it; `init -n [mode]` = dry run). Modes: `graphical`, `console`, `single`, `autotest`, test profiles. Lines without a terminal start through `mx_spawn` with startup handle 0 = a registry channel; lines with one through fork + setsid. Restarts with growing pauses; SIGTERM = reboot, SIGUSR1/2 = power off.

**Registry:** a channel speaks for one subject. `mx_svc_clone` passes it on, `mx_svc_accept_client` tells a service who its client is. Names registered by a user are seen only by that user. ≤ 40 clients, ≤ 24 services.

## Screen and input

- `services/seatd`: owns `/dev/fb` and the input devices, gives them to one session at a time; Ctrl+Alt+Fn. Protocol: `lib/libseat/include/seat.h`.
- `services/consoled`: VT 1–6 (pty + shell each); asks for name and password itself.
- `services/compositor`: VT 7; module map in compositor.h, protocol in `lib/libgui/include/gui.h`. Only the shell it starts is trusted (panel, desktop, list of windows, hotkeys). A window is shown from its first `GUI_DAMAGE`; a full screen window is copied straight to the screen. Drag and drop: `drag.c`. Focus is given to a new window only if the user did nothing since its program connected (`policy.c`).
- `core/greeter`: whose desktop comes: the user authd names, or the login screen (`screen.c`), then `compositor` as that user, again after each Log out (`GUI_QUIT`). The login screen has a compositor of its own that runs as the system, with greeter as its shell (`-s caller`: the channel is startup handle 1). seatd keeps the last picture for a second between the two.
- `core/shell`: the desktop. `shell.c` panel and Start menu, `start_state.c` favorites, recent launches and search, `desktop.c` icons, context actions and background directory scan (files dropped there: `libfileops`), `applet_*.c` + `panel_applets.c` applets, `screenshot.c`, `wallpaper.c` (greeter uses it too). Never read the disk in its loop: `~/Desktop` is read by a thread, when its event says that it changed.
- `services/fontd`: finds fonts, gives them out as VMOs.

## Other services

- `services/netd`: the only place that configures the network; module map in netd.h, files in `/config/netd`. ping, ifconfig, route, host, netstat, wifi and the applet ask it (`net/netd_client.h`).
- `services/authd`: accounts (`/config/authd`), roles system/admin/user → path rules in `subject_of()`; gives out subject handles. Also keeps whose desktop comes first. A rename waits (`settle()`) until no program of the user runs: their subject has the path of the home directory. `core/login` = ttyS0.
- `services/appd`: catalog of `/apps/*/*.desktop`; `APP_OP_OPEN` is the only way to "open" a path (Files, desktop, Start menu, `open`).
- `services/audiod`: mixer; streams = ring in a VMO + event + channel; never opens files.
- `services/clipd`: clipboard, one per user, contents as VMOs.
- `services/devmgr` + `drivers/<name>/`: one process per device, manifest `<name>.drv`, restart with a pause. Example: `drivers/edu`.

## Commands

`bin/sh/sh.c` (pipes, redirections, jobs, no `;` `&&` `||`; passes the registry on through `spawn_handles`), `bin/coreutils/*.c` (util.h), `bin/diag` (all analysis of the kernel's state: `waits.c` deadlocks, `usage.c` time, leaks, latencies, `machine.c` hardware), `bin/editor`, `bin/git` (port; `alias.c` instead of links, FAT has none).

A name of a program is looked up with `find_program` (libmyos): a directory stands for the program in it (`term` → `/apps/term/term`); execvp doesn't do that.
