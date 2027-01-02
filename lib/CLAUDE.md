# Libraries of the programs

Each has its headers in `include/` (they explain the use) and becomes `/system/libs/lib<x>.so` (`musl_shlib` in musl/build.mk; an archive for static programs is made when one needs it). Headers must stay readable for C++: `extern "C"` after the includes, no `_Alignas`; new ones go into `system/tests/cpptest/headers.cpp`.

## C library, compiler, C++

- `musl/`: musl 1.2.6 is the only C library, downloaded and built out of tree into `build/musl`. build.mk moves its paths with sed (`MUSL_PATHS`: no `/etc`, no `/lib`: `/config/...`, `/system/libs`), `overlay/` replaces the getuid family (reads the subject's badge). Compilers for programs: `build/musl/musl-clang`, `musl-clang++`. PT_INTERP = `/system/libs/ld-musl-x86_64.so.1`.
- Include order of programs: `libmyos/compat`, `lib/*/include`, musl, then `kernel/include/shared` (`-idirafter`).
- Differences from Linux: stdout must be flushed before a prompt without `\n`; `sbrk(n)` is refused; `system()`/`popen()` run `/system/bin/sh -c` (no `;`, `&&`, `||`); fork + exec loses the service registry, `spawnvp` of libmyos keeps it.
- `compiler-rt/` instead of libgcc; `libcxx/`: libc++, libc++abi, libunwind of LLVM (`CXX_CONFIG`, source lists), only with clang ≥ 21, else a warning and an image without C++.

## MyOS libraries

- `libsys` (`mx_*`): the system's own API, no libc in it, no errno: every call returns `mx_status_t`, results through pointers at the end. Names `mx_<object>_<action>`, `MX_*`. Rules of the ABI: libsys/ABI.md. `abi-check.c` compares every constant with the kernel's headers: change both. `libsys/svc.h`: the service registry; a `h_*` wrapper of the same calls with errno is in libmyos (old).
- `libmyos` (`myos.h`): what musl lacks: `spawn*`, `find_program`, `tty_raw`/`tty_readkey`, `msleep`, `ticks`.
- Clients of services: `libnetd` (net/netd.h protocol with a version, net/netd_client.h calls), `libseat`, `libfontclient`, `libclipboard`, `libaudio`, `libauth`, `libapp`.
- `libinput`: keyboard layouts and Unicode characters (`keymap.h`); `libvtscreen`: a terminal's screen without drawing; `libimage`: PNG ↔ pixels; `libmedia`: WAV, MP3, FLAC (a new format: `format_<x>.c`, a line in media.c, its extension in `apps/music/music.desktop`); `libtls`: a TLS client on Mbed TLS (`mbedtls_myos_config.h`).
- `libfileops`: whole trees copied, moved, deleted or measured in a thread (Files, the desktop); a program can add its own steps (archives of Files).
- `libdriver` (drivers in user space, static, no stdio or malloc) and `libdrvclient`: `driver.h`, `driver_client.h`, `driver_ring.h`.
- `libgui`, `libweb` (web pages): see their own CLAUDE.md.

## Foreign code

- `libz`, `libpng`, `libfreetype`, Mbed TLS are built by our build.mk from unmodified sources; headers and link names go into the musl sysroot, so `-lz`, `-lpng16`, `-lfreetype`, `-lmbedtls` work for foreign programs.
- Code with its own build system is a port: `ports.mk` (`$(call port,name,files on the disk,needs)`), recipe `port.sh` (`licenses=`, `port_build`), driver `tools/port.sh`. The result is kept in `external/<name>/built-*` under a key of versions, recipe and flags; raise the number at the top of the key when the driver changes what is built. Logs: `build/ports/<name>/`. Check: `test/ports-link-test.sh`.
- FFmpeg: `ffmpeg/build.mk`, `tools/ffmpeg.sh`; shared libraries only (LGPL).
