# MyOS — map for quick edits

x86_64 hobby OS in C (Apache-2.0). Boots only through UEFI: its own Rust EFI loader (boot menu; other systems start through the firmware) hands over to the kernel (UBS record); disk image (GPT: ESP + root) in QEMU, USB stick on real hardware.

- **Main idea:** kernel objects behind handles (Zircon-like: channels, events, VMOs, ports, a service registry) are the system's own API, `libsys`. POSIX (fds, musl, the Linux syscall ABI) is a layer over them. Build new services and APIs on handles.
- **Maps of the parts** are read when you work there: `kernel/CLAUDE.md` and `kernel/{mm,proc,fs,net,drivers}/CLAUDE.md`, `lib/CLAUDE.md`, `lib/{libgui,libweb}/CLAUDE.md`, `system/CLAUDE.md`, `apps/CLAUDE.md`. Module maps and protocols are also in the headers themselves (`gui.h`, `netd.h`, `compositor.h`, `audiod.h`, `handle.h`, `device.h`).
- **Documents** (Ukrainian): README.md = use and development, FIXES.md = what was changed and what it taught, TODO.md = open items and known limits. The user speaks Ukrainian; code, comments and commits are in English.

## Build and run

- `make -j4` → `build/myos.img`; `make build` → only kernel and programs; `make run` (= `make qemu`) → QEMU with OVMF. `QEMU_NET=tap`, `QEMU_ACCEL=kvm`, `QEMU_DISPLAY=none`, `BOOT_ARGS="..."`, `make qemu-debug` (gdb on :1234, interrupt log).
- Toolchain: LLVM only (clang ≥ 18, C++ needs ≥ 21, lld, llvm-ar...), nasm, Rust for the loader. No GCC. `-O2` everywhere (`OPT_CFLAGS`), `-Werror`. Settings: `sh tools/configure.sh --help`, kept in `build/config/`.
- Rules: `kernel/build.mk`, `{apps,system/*,lib}/*/build.mk`, `platforms/x86_64/*.mk`, macros in `tools/build.mk`. Recipes print nothing (`make V=1` shows commands): a slow one starts with `$(call begin_step,Part,Verb file)` and ends with `$(end_step)`; `tools/progress.sh` draws the bar (weights: `weight_of`). Anything that needs the terminal (QEMU, usb.sh) runs in a second make.
- An object is compiled again when its command changes (`<object>.cmd`), not when a .mk file is newer. ccache is used when installed.
- The kernel is linked twice: `kernel/tools/gen-ksyms.sh` embeds the symbol table for panic backtraces.
- Libraries of others are downloaded, never committed: `third_party/sources.cfg` + `tools/fetch.sh` (progress: `tools/downloads.sh`) → `external/` (kept by `make clean`). FFmpeg only after `make ffmpeg`, browser libraries only after `make browser-deps`.
- `tools/stage-root.sh` stages the whole root partition for image and USB; `tools/make-disk.sh` makes the image (512 MiB, `IMAGE_SIZE=`), `tools/usb.sh` the USB stick (`make usb-init`, `make usb`), `tools/boot-install.sh` puts only the loader on the disk of the PC (`make boot-install`, `make boot-remove`), `tools/disk-install.sh` the system on its own partition there (`make disk-space`, `disk-init`, `disk`, `disk-remove`; `tools/disk-space-init.sh` shrinks the Linux root in one special start). Shared: `tools/disk-common.sh`.

## Tests

- While working run only what the change touches: `make test T=memtest`, `T="objtest:ports,vmo fstest"` (~5 s). `make test` = all of systest (~17 s). Once at the end, if the change can affect them: `T=all` or names of `all_tests()` in test/run.py (iommu desktop gui gui-base boot-menu net tls wifi usb usb-hid usb-root host-gui host-mm host-heap host-wifi host-files host-ext4). host-ext4 takes a minute: only for ext4.
- Results: `build/test/<name>.txt`, serial logs `build/test-*.log`. Scripts in `test/` can be run separately.
- Speed of files and disks: `python3 test/fsbench.py` (not a test; `--fs`, `--disk`, `--compare`; `KERNEL_BIN=` measures another kernel).
- `systest` runs `system/tests/{fstest,proctest,threadtest,schedtest,memtest,ttytest,socktest,objtest,devtest,libtest}`; each has groups in `test_groups[]`, shared code is `system/tests/common/test.{h,c}`.
- Keep tests lean: only for new kernel/protocol behavior or a fixed bug, as a check in an existing group if possible. A new group must pass alone. A new program also goes into `programs[]` of systest.c, a new script into `all_tests()`.

## Where things are

| Path | What |
|---|---|
| `kernel/` | the kernel; `include/` private headers, `include/shared/` the ABI shared with programs |
| `kernel/arch/x86_64/` | CPU, interrupts, timers, SMP, syscall entry; `boot/uefi/` the EFI loader |
| `lib/` | libraries of the programs, each with its headers in `include/`; `lib/musl` builds the C library |
| `system/core` | started by the system: init, login, shell (desktop) |
| `system/services` | netd authd audiod fontd clipd seatd consoled appd compositor devmgr |
| `system/drivers/<name>` | drivers in user space with their `.drv` manifest |
| `system/bin` | commands: coreutils, sh, editor, diag, git (port) |
| `system/tests`, `test/` | tests inside MyOS; tests started on the build machine |
| `apps/<name>/<name>` | programs with windows, their `.desktop` beside them |

Programs have the same paths in the sources, in `build/bin` and on the disk. `/config/<program>/` holds the files of that program; shared: `/config/{input,ssl,musl}`. Device firmware is in `/system/firmware/<vendor>/`. Default `PATH`: `kernel/include/shared/myos_paths.h`.

## Recipes

- **Command:** `system/bin/coreutils/<name>.c` + the name in `COREUTILS` of its build.mk (another name for it: `ALIASES`; libraries: a line there). Helpers: util.h.
- **Program with a window:** `apps/<name>/` with `<name>.c`, `<name>.desktop` (`X-MyOS-Windowed=true`) and build.mk: `PROGRAMS += apps/x/x` and `$(BIN)/apps/x/x: $(MUSL_OBJ)/apps/x/x.o $(ULIB)/libgui.so ...`. C++: `CXX_PROGRAMS`. Static (init, sh, drivers only): `STATIC_PROGRAMS` and `$(MUSL_ARLIB)/libY.a`.
- **Library:** `$(eval $(call musl_shlib,name,sources,deps))` in its build.mk.
- **Port of foreign code:** `lib/<x>/{build.mk,port.sh}`, a line in sources.cfg, the name in `THIRD_PARTY_NAMES` (lib/build.mk).
- **System call:** see `kernel/CLAUDE.md`. **Kernel parameter:** `cmdline_get` + the name in `kernel_params[]` (kernel/proc/init.c), else it goes to init.

## Conventions

- C gnu99, 4 spaces, `if(` / `while(` without a space, braces on the same line, snake_case, `_t` typedefs, guards `X_H`. C++: gnu++23.
- A file starts with a short comment: what it is and where its interface is (example: `kernel/mm/mmap.c`). No license blocks or copyright lines.
- Comments are short English sentences that explain why.
- Programs of MyOS don't read `/proc` (it is for Linux programs): they ask `mx_object_query` or netd.
- Check a change with `make` and the tests it needs; no build for documentation only.
- **Documents:** README.md when use changes; a line in FIXES.md under its subject (details belong in the commit message); TODO.md when a limit appears or goes away. Correct these maps when they become wrong, and keep them short: only what the code doesn't show at once.
