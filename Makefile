#
# MyOS build system: x86_64 kernel and userspace.
# ARM64 is intentionally disabled until its bring-up is resumed.
#
# One non-recursive Makefile: only what changed is rebuilt (dependencies on headers
# are tracked with -MMD), and parallel builds work: make -j$(nproc)
#
#   make                 kernel and programs
#   make qemu-full       run MyOS: UEFI, q35, NVMe, KVM (-cpu host), 4 cores x 2 threads,
#                        network on the Linux tap interface (TAP, NET_IP, NET_GW, NET_DEV;
#                        NET_IP=dhcp: the address from dhcpc)
#   make qemu-debug      the same disk without KVM and tap: interrupts and CPU resets logged
#                        to build/qemu-debug.log, no reboot on a triple fault, gdb on :1234
#   make tap-nat         the tap for qemu-full (made if missing), internet (NAT) and
#                        DHCP/DNS (dnsmasq) for the guest on it
#   make usb-init        once: ERASE a USB flash drive and make it bootable (UEFI; the only
#                        USB drive plugged in, or DEV=/dev/sdX; asks for "yes")
#   make usb             after changes: the kernel and programs onto that drive (found by itself);
#                        the programs run from memory (build/apps.tar, GRUB module2)
#   make test            systest in QEMU + OVMF without a window (make test-smp: with 4 CPUs)
#   make test-net        the network stack through an emulated e1000 (tests/net-test.py)
#   make test-usb        USB on QEMU's xHCI: flash drives (read, write, plug in and out, root on USB), mice
#   make clean
#
# All x86_64 disk images (make-disk.sh: GPT + EFI System Partition) boot only with UEFI.
#

# Project root = the folder of this Makefile (independent of the shell's PWD).
ROOT := $(patsubst %/,%,$(dir $(abspath $(firstword $(MAKEFILE_LIST)))))
ARCH ?= x86_64
ifneq ($(ARCH),x86_64)
$(error Unsupported ARCH='$(ARCH)'. This build currently supports x86_64 only.)
endif
CROSS_COMPILE ?=
BUILD := build
CONFIG_DIR := $(BUILD)/config/x86_64
CONFIG_MK := $(CONFIG_DIR)/config.mk
CONFIGURE_OK := $(shell sh tools/configure.sh --arch x86_64 --cross-compile "$(CROSS_COMPILE)" --output-dir "$(CONFIG_DIR)" >/dev/null && echo yes)
ifeq ($(CONFIGURE_OK),)
$(error x86_64 toolchain configuration failed; see tools/configure.sh output)
endif
-include $(CONFIG_MK)
.DEFAULT_GOAL := all


AS := $(ARCH_AS)
CC := $(ARCH_CC)
LD := $(ARCH_LD)
AR := $(ARCH_AR)
NM := $(ARCH_NM)

# Common C flags (kernel and programs)
BASE_CFLAGS := -Wall -Wextra -g -std=gnu99 -ffreestanding -fno-builtin -nostdlib \
	$(ARCH_CFLAGS) $(ARCH_CONFIG_CPPFLAGS) -fno-pie -fno-pic -fno-stack-protector \
	-fno-common -fno-asynchronous-unwind-tables -MMD -MP -Werror

# Kernel: -mno-red-zone because interrupts use the kernel stack below rsp
#   -mgeneral-regs-only    the kernel never touches the FPU/SSE registers: they belong to
#                          the running program (the scheduler saves them, hal/fpu.h)
KERNEL_CFLAGS := $(BASE_CFLAGS) $(ARCH_KERNEL_CFLAGS) -fno-omit-frame-pointer -D__MYOS_KERNEL__ -I $(ROOT)/include
# include/lib first: <net/route.h> in a program is the user header, not the kernel one.
# libsys/include: <libsys.h>, MyOS's own API (handles and kernel objects)
USER_CFLAGS := $(BASE_CFLAGS) -I $(ROOT)/include/lib -I $(ROOT)/include -I $(ROOT)/libsys/include
ASFLAGS := $(ARCH_ASFLAGS)
LDFLAGS := $(ARCH_LDFLAGS)

# --- Kernel -------------------------------------------------------------------

# lib/: only string.c is shared with the kernel, the rest is the C library of the programs.
# apps/: only programs. The system programs (CORE: init = pid 1, seatd, consoled) go to
# build/bin/core and /apps/core on the disks, the others to build/bin and /apps
KERNEL_C := main.c lib/string.c $(wildcard arch/$(ARCH)/*.c bootloader/*.c drivers/*.c drivers/*/*.c fs/*.c \
	hal/*.c mm/*.c net/*.c net/*/*.c proc/*.c)
KERNEL_ASM := $(wildcard bootloader/*.asm hal/*.asm)
KERNEL_OBJ := $(patsubst %.c,$(BUILD)/kernel/%.o,$(KERNEL_C)) \
	$(patsubst %.asm,$(BUILD)/kernel/%.asm.o,$(KERNEL_ASM))

# --- Programs -----------------------------------------------------------------

USER_LIB_C := $(filter-out lib/font_ot.c lib/font_render.c,$(wildcard lib/*.c)) lib/crt/crt0.c
FONTLIB := $(BUILD)/libfont/libfont.a
USER_LIB_OBJ := $(patsubst %.c,$(BUILD)/user/%.o,$(USER_LIB_C))

# libsys (libsys/): kernel objects behind handles with MX_* types and status codes.
# Needs no C library (own system call stubs, no errno), position independent: the
# one archive links into the in-tree programs and into musl ones (static, static-pie,
# dynamic PIE). abi-check.o compares its constants with the kernel's headers
LIBSYS := $(BUILD)/libsys/libsys.a
LIBSYS_C := $(wildcard libsys/src/*.c)
LIBSYS_OBJ := $(patsubst libsys/src/%.c,$(BUILD)/libsys/%.o,$(LIBSYS_C))
LIBSYS_CFLAGS := -std=gnu99 -O2 -g -Wall -Wextra -Werror $(ARCH_CFLAGS) $(ARCH_CONFIG_CPPFLAGS) -ffreestanding -fno-builtin \
	-fno-tree-loop-distribute-patterns -fPIE -fno-stack-protector -fno-common \
	-fno-asynchronous-unwind-tables -MMD -MP -I $(ROOT)/libsys/include

# Programs: build/bin/<name>, installed in /apps on the disks
BIN := $(BUILD)/bin
USER_LD := lib/user.ld
COREUTILS := ls cat write touch mkdir rm kill env sleep time date uptime proc meminfo cpuinfo echo grep wc head lspci acpi hexdump dmesg mount evtest ping ifconfig route nc host handles netstat wget wifi
# Same program under another name (it can check argv[0])
ALIASES := read:cat delete:rm append:write cpuid:cpuinfo umount:mount
CORE := init seatd consoled appd fontd netd
PROGRAMS := $(addprefix core/,$(CORE)) sh demo editor mproc systest fbdemo compdemo compositor windemo term shell procmon guitest pngview fileman $(COREUTILS) $(foreach a,$(ALIASES),$(firstword $(subst :, ,$(a))))
APPS := $(addprefix $(BIN)/,$(PROGRAMS))

$(BIN)/core/init: $(BUILD)/user/apps/init/init.o
$(BIN)/sh: $(BUILD)/user/apps/sh/sh.o
$(BIN)/demo: $(BUILD)/user/apps/example/demo.o
$(BIN)/editor: $(BUILD)/user/apps/editor/editor.o
$(BIN)/mproc: $(BUILD)/user/apps/multiprocessing/mproc.o
$(BUILD)/user/drivers/net/mt7921e_resources.o: drivers/net/mt7921e_resources.c
	@mkdir -p $(dir $@)
	$(CC) $(USER_CFLAGS) -DMT7921E_RESOURCES_TEST -c $< -o $@

$(BIN)/systest: $(BUILD)/user/apps/systest/systest.o $(BUILD)/user/apps/systest/threads.o $(BUILD)/user/apps/systest/kobjects.o $(BUILD)/user/apps/systest/tasks.o $(BUILD)/user/apps/systest/wpa2.o $(BUILD)/user/drivers/net/mt7921e_crypto.o $(BUILD)/user/drivers/net/mt7921e_ccmp.o $(BUILD)/user/drivers/net/mt7921e_ccmp_frame.o $(BUILD)/user/drivers/net/mt7921e_wpa2.o $(BUILD)/user/drivers/net/mt7921e_tx.o $(BUILD)/user/drivers/net/mt7921e_assoc.o $(BUILD)/user/drivers/net/mt7921e_mcu_sta.o $(BUILD)/user/drivers/net/mt7921e_resources.o $(BUILD)/user/drivers/net/mt7921e_net.o
$(BIN)/fbdemo: $(BUILD)/user/apps/fbdemo/fbdemo.o
$(BIN)/compdemo: $(BUILD)/user/apps/compdemo/compdemo.o
$(BIN)/compositor: $(BUILD)/user/apps/compositor/compositor.o $(BUILD)/user/apps/compositor/compositor_client.o $(BUILD)/user/apps/compositor/compositor_window.o $(BUILD)/user/apps/compositor/compositor_profile.o $(BUILD)/user/apps/compositor/compositor_scene.o $(BUILD)/user/apps/compositor/compositor_damage.o $(BUILD)/user/apps/compositor/compositor_render.o
$(BIN)/windemo: $(BUILD)/user/apps/windemo/windemo.o
$(BIN)/term: $(BUILD)/user/apps/term/term.o
$(BIN)/shell: $(BUILD)/user/apps/shell/shell.o
$(BIN)/procmon: $(BUILD)/user/apps/procmon/procmon.o
$(BIN)/guitest: $(BUILD)/user/apps/guitest/guitest.o
$(BIN)/pngview: $(BUILD)/user/apps/pngview/pngview.o
$(BIN)/fileman: $(BUILD)/user/apps/fileman/fileman.o
$(BIN)/core/seatd: $(BUILD)/user/apps/seatd/seatd.o
$(BIN)/core/consoled: $(BUILD)/user/apps/consoled/consoled.o
$(BIN)/core/appd: $(BUILD)/user/apps/appd/appd.o
$(BIN)/core/fontd: $(BUILD)/user/apps/fontd/fontd.o $(FONTLIB)
$(BIN)/core/netd: $(BUILD)/user/apps/netd/netd.o $(BUILD)/user/apps/netd/dhcp.o $(BUILD)/user/apps/netd/dns.o
$(foreach c,$(COREUTILS),$(eval $(BIN)/$(c): $(BUILD)/user/apps/coreutils/$(c).o))
$(foreach a,$(ALIASES),$(eval $(BIN)/$(firstword $(subst :, ,$(a))): $(BUILD)/user/apps/coreutils/$(lastword $(subst :, ,$(a))).o))

# Everything under config/ goes to /config on every disk, the USB drive and build/apps.tar
# (init.cfg, net/dns.cfg, applications/*.desktop for the start menu of shell...):
# a new file there needs no change here, make-disk.sh or tools/usb.sh
CONFIG_FILES := $(shell find config -type f)

# Everything under assets/ goes to /assets on every disk, the USB drive and build/apps.tar
# (wallpaper.png, icons, ...): a new file there needs no change here.
# make-disk.sh and tools/usb.sh take ASSETS_DIR from the environment (empty: no assets)
ASSETS_FILES := $(shell find assets -type f 2>/dev/null)
ASSETS_DIR   := $(if $(ASSETS_FILES),assets)
export ASSETS_DIR

# --- Targets ------------------------------------------------------------------

.PHONY: all kernel apps config-check test test-smp test-gui test-desktop test-compositor test-compositor-ab test-compositor-scene-ab test-net test-usb tap-nat usb usb-init qemu-full qemu-debug clean FORCE

all: kernel.bin apps

kernel: kernel.bin
apps: $(APPS)

config-check:
	@echo "ARCH=$(ARCH) CROSS_COMPILE=$(CROSS_COMPILE) CC=$(CC) LD=$(LD)"
	@echo "CFLAGS=$(BASE_CFLAGS)"

# Two links: the second one adds the symbol table of the first (names in panic backtraces).
# The table is read-only data after the code: the functions keep their addresses
kernel.bin: $(KERNEL_OBJ) linker.ld tools/gen-ksyms.sh
	@mkdir -p $(BUILD)/ksyms
	NM=$(NM) sh tools/gen-ksyms.sh /dev/null > $(BUILD)/ksyms/ksyms0.c
	$(CC) $(KERNEL_CFLAGS) -c $(BUILD)/ksyms/ksyms0.c -o $(BUILD)/ksyms/ksyms0.o
	$(LD) $(LDFLAGS) -T linker.ld -o $(BUILD)/ksyms/kernel0.bin $(KERNEL_OBJ) $(BUILD)/ksyms/ksyms0.o
	NM=$(NM) sh tools/gen-ksyms.sh $(BUILD)/ksyms/kernel0.bin > $(BUILD)/ksyms/ksyms.c
	$(CC) $(KERNEL_CFLAGS) -c $(BUILD)/ksyms/ksyms.c -o $(BUILD)/ksyms/ksyms.o
	$(LD) $(LDFLAGS) -T linker.ld -o $@ $(KERNEL_OBJ) $(BUILD)/ksyms/ksyms.o
	@$(NM) -n $(BUILD)/ksyms/kernel0.bin | grep -i ' t ' > $(BUILD)/ksyms/a.txt; \
	 $(NM) -n $@ | grep -i ' t ' > $(BUILD)/ksyms/b.txt; \
	 cmp -s $(BUILD)/ksyms/a.txt $(BUILD)/ksyms/b.txt || { echo "kernel symbols moved between the two links"; rm -f $@; exit 1; }

$(BUILD)/kernel/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(KERNEL_CFLAGS) -c $< -o $@

$(BUILD)/kernel/%.asm.o: %.asm
	@mkdir -p $(dir $@)
	$(AS) $(ASFLAGS) $< -o $@

$(BUILD)/user/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(USER_CFLAGS) -c $< -o $@

$(BUILD)/libsys/%.o: libsys/src/%.c
	@mkdir -p $(dir $@)
	$(CC) $(LIBSYS_CFLAGS) -c $< -o $@

# OpenType reader: link only into programs that explicitly need font parsing.
$(BUILD)/libfont/font_ot.o: lib/font_ot.c
	@mkdir -p $(dir $@)
	$(CC) $(USER_CFLAGS) -c $< -o $@

$(BUILD)/libfont/font_render.o: lib/font_render.c include/lib/font_render.h include/lib/font_ot.h
	@mkdir -p $(dir $@)
	$(CC) $(USER_CFLAGS) -c $< -o $@

$(FONTLIB): $(BUILD)/libfont/font_ot.o $(BUILD)/libfont/font_render.o
	@mkdir -p $(dir $@)
	$(AR) rcs $@ $^

$(BUILD)/libsys/abi-check.o: libsys/abi-check.c
	@mkdir -p $(dir $@)
	$(CC) $(USER_CFLAGS) -c $< -o $@

$(LIBSYS): $(LIBSYS_OBJ) $(BUILD)/libsys/abi-check.o
	@rm -f $@
	$(AR) rcs $@ $(LIBSYS_OBJ)

# -s: no debug information in the programs (smaller files on the disks).
# libsys.a after the objects: only the parts a program uses are linked
$(APPS): $(USER_LIB_OBJ) $(USER_LD) $(FONTLIB) $(LIBSYS)
	@mkdir -p $(dir $@)
	$(LD) $(LDFLAGS) -s -T $(USER_LD) -o $@ $(filter %.o,$^) $(filter %.a,$^) $(LIBSYS)

# --- musl (optional) ------------------------------------------------------------
#
# MUSL_DIR: a musl install dir, only include/ and lib/ are needed (tools/musl-build.sh
# makes one). Programs are compiled with gcc and a specs file made from it
# (tools/musl-specs.sh, like musl-gcc), so no musl-gcc is needed. Default: the first
# of these that exists; another one: make MUSL_DIR=/path (no spaces)
MUSL_DIR ?= $(firstword $(wildcard /home/bohdan/Завантажене/musl $(HOME)/musl/build))
MYOS_LDSO := /system/lib/ld-myos.so
MUSL_SPECS := $(BUILD)/musl/musl-gcc.specs
MUSL_LIBC := $(if $(MUSL_DIR),$(wildcard $(MUSL_DIR)/lib/libc.so))
MUSL_LIBC_A := $(if $(MUSL_DIR),$(wildcard $(MUSL_DIR)/lib/libc.a))
ifneq ($(wildcard $(MUSL_DIR)/include/stdio.h),)
MUSL_CC := $(CC) -specs $(MUSL_SPECS)
MUSL_DEP := $(MUSL_SPECS)
# Rewritten only when MUSL_DIR (or how the programs are linked) changes: the
# programs and the copy of libc.so are rebuilt then
$(MUSL_SPECS): tools/musl-specs.sh FORCE
	@mkdir -p $(dir $@)
	@{ sh tools/musl-specs.sh "$(MUSL_DIR)" $(MYOS_LDSO); echo "# $(DYN_RPATH)"; } > $@.tmp
	@if cmp -s $@.tmp $@; then rm $@.tmp; else mv $@.tmp $@; echo "musl: $(MUSL_DIR)"; fi
else
$(info musl: no musl in MUSL_DIR=$(MUSL_DIR) (include/stdio.h, lib/libc.so): dynamic programs and /system/lib skipped)
MUSL_LIBC :=
MUSL_LIBC_A :=
endif

# A test program built with musl (static and static-pie): with libc.a from MUSL_DIR,
# else musl-gcc from PATH (Debian/Ubuntu: musl-tools). systest runs it; without it,
# skipped. Programs linked with another C library must start at 8 MB or above
ifneq ($(MUSL_LIBC_A),)
MUSL_GCC := $(MUSL_CC)
else
MUSL_GCC := $(shell command -v musl-gcc 2>/dev/null)
MUSL_DEP :=
endif
# static-pie needs a libc.a of position independent code (and rcrt1.o): musl puts
# PIC objects into libc.a only when the compiler makes PIC by default (Debian/Ubuntu
# gcc does, Fedora's doesn't; tools/musl-build.sh passes -fPIE). Absolute 32-bit
# relocations in libc.a = not PIC: then musltest-pie is skipped
MUSL_PIE := $(BIN)/musltest-pie
ifneq ($(MUSL_LIBC_A),)
ifeq ($(wildcard $(MUSL_DIR)/lib/rcrt1.o),)
MUSL_PIE :=
else ifneq ($(shell readelf -rW "$(MUSL_LIBC_A)" 2>/dev/null | grep -m1 -E 'R_X86_64_32S? '),)
MUSL_PIE :=
endif
ifeq ($(MUSL_PIE),)
$(info musl: $(MUSL_LIBC_A) is not position independent code: musltest-pie skipped (rebuild musl with tools/musl-build.sh, or CFLAGS=-fPIE ./configure))
$(shell rm -f $(BIN)/musltest-pie)
endif
endif
ifneq ($(MUSL_GCC),)
MUSL_APPS := $(BIN)/musltest $(MUSL_PIE)
# After the rule above (it links with lib/user.ld): the disks below get them too
APPS += $(MUSL_APPS)
apps: $(MUSL_APPS)
endif
# libsys: -I libsys/include and the archive (musltest checks it from a musl program)
MUSL_LIBSYS := -I libsys/include
$(BIN)/musltest: apps/musltest/musltest.c $(MUSL_DEP) $(LIBSYS)
	@mkdir -p $(dir $@)
	$(MUSL_GCC) -static -O2 -Wall -Werror -s -Wl,-Ttext-segment=0x800000 $(MUSL_LIBSYS) $< $(LIBSYS) -o $@
$(BIN)/musltest-pie: apps/musltest/musltest.c $(MUSL_DEP) $(LIBSYS)
	@mkdir -p $(dir $@)
	$(MUSL_GCC) -static-pie -fPIE -O2 -Wall -Werror -s $(MUSL_LIBSYS) $< $(LIBSYS) -o $@

# Dynamic linking: musl's libc.so is the C library and the dynamic linker at once.
# Only lib/libc.so goes to MyOS (the headers stay on this machine). build/system is
# /system on the disks, the USB drive and in build/apps.tar:
#   /system/lib/libc.so, /system/lib/ld-myos.so   the same file (ld-myos.so: PT_INTERP)
#   /system/lib/libdyntest.so, libdynplug.so     test libraries of apps/dyntest
# Without MUSL_DIR/lib/libc.so nothing of this is built and the disks have no /system
SYS := $(BUILD)/system
SYSTEM_FILES :=
ifneq ($(MUSL_LIBC),)
SYSTEM_FILES += $(SYS)/lib/libc.so $(SYS)/lib/ld-myos.so $(SYS)/lib/libdyntest.so $(SYS)/lib/libdynplug.so
APPS += $(BIN)/dyntest
apps: $(BIN)/dyntest $(SYSTEM_FILES)
# A libc.so not built by tools/musl-build.sh looks in /lib:/usr/local/lib:/usr/lib
# (its default path is compiled in): the test programs then carry /system/lib
# themselves (DT_RUNPATH)
ifeq ($(shell grep -qaF '/system/lib' "$(MUSL_LIBC)" && echo yes),)
DYN_RPATH := -Wl,-rpath,/system/lib
$(info musl: $(MUSL_LIBC) looks for libraries in /lib:/usr/lib, not /system/lib (see tools/musl-build.sh))
endif
endif
# For make-disk.sh and tools/usb.sh: the tree copied to /system (empty: none)
SYSTEM_DIR := $(if $(SYSTEM_FILES),$(SYS))
export SYSTEM_DIR

$(SYS)/lib/libc.so: $(MUSL_LIBC) $(MUSL_SPECS)
	@mkdir -p $(dir $@)
	cp -L "$<" $@
$(SYS)/lib/ld-myos.so: $(SYS)/lib/libc.so
	cp $< $@
$(SYS)/lib/libdyntest.so: apps/dyntest/libdyntest.c $(SYS)/lib/libc.so $(MUSL_SPECS)
	$(MUSL_CC) -shared -fPIC -O2 -Wall -Werror -s $< -o $@
$(SYS)/lib/libdynplug.so: apps/dyntest/libdynplug.c $(SYS)/lib/libdyntest.so $(MUSL_SPECS)
	$(MUSL_CC) -shared -fPIC -O2 -Wall -Werror -s $< -L$(SYS)/lib -ldyntest $(DYN_RPATH) -o $@
# PIE: loaded at 8 MB like a static-pie; PT_INTERP is MYOS_LDSO (the specs file)
$(BIN)/dyntest: apps/dyntest/dyntest.c $(SYS)/lib/libdyntest.so $(SYS)/lib/libdynplug.so $(MUSL_SPECS)
	@mkdir -p $(dir $@)
	$(MUSL_CC) -fPIE -pie -O2 -Wall -Werror -s $< -L$(SYS)/lib -ldyntest $(DYN_RPATH) -o $@

# Automatic test: a disk whose GRUB passes "autotest", QEMU without a window;
# init (mode "autotest" of config/init.cfg) runs systest and turns the machine off (tests/run-test.sh checks the log)
build/test.img: kernel.bin $(APPS) $(SYSTEM_FILES) $(CONFIG_FILES) $(ASSETS_FILES) tests/grub-autotest.cfg make-disk.sh
	GRUB_CFG=tests/grub-autotest.cfg bash make-disk.sh $@ >/dev/null

test-font:
	mkdir -p $(BUILD)
	gcc -std=gnu99 -Wall -Wextra -Werror -Iinclude -idirafter include/lib tests/font-kern-test.c lib/font_ot.c -o $(BUILD)/font-kern-test
	$(BUILD)/font-kern-test

test: build/test.img
	sh tests/run-test.sh build/test.img uefi

# The same with 4 CPUs (all of them must start)
test-smp: build/test.img
	sh tests/run-test.sh build/test.img uefi 4

# GUI end-to-end: real UEFI framebuffer, seatd, compositor and GUI client protocol
build/test-gui.img: kernel.bin $(APPS) $(SYSTEM_FILES) $(CONFIG_FILES) $(ASSETS_FILES) tests/grub-guitest.cfg make-disk.sh
	GRUB_CFG=tests/grub-guitest.cfg bash make-disk.sh $@ >/dev/null

test-gui: build/test-gui.img
	sh tests/gui-e2e-test.sh build/test-gui.img

# Dedicated boot images make the A/B runs differ only by renderer mode.
build/test-gui-baseline.img: kernel.bin $(APPS) $(SYSTEM_FILES) $(CONFIG_FILES) $(ASSETS_FILES) tests/grub-guitest-baseline.cfg make-disk.sh
	GRUB_CFG=tests/grub-guitest-baseline.cfg bash make-disk.sh $@ >/dev/null

build/test-gui-optimized.img: kernel.bin $(APPS) $(SYSTEM_FILES) $(CONFIG_FILES) $(ASSETS_FILES) tests/grub-guitest-optimized.cfg make-disk.sh
	GRUB_CFG=tests/grub-guitest-optimized.cfg bash make-disk.sh $@ >/dev/null

test-compositor-ab: build/test-gui-baseline.img build/test-gui-optimized.img
	sh tests/compositor-ab-test.sh $^

# Isolate SceneGraph/composition-cache cost inside the optimized renderer.
build/test-gui-scene-on.img: kernel.bin $(APPS) $(SYSTEM_FILES) $(CONFIG_FILES) $(ASSETS_FILES) tests/grub-guitest-scene-on.cfg make-disk.sh
	GRUB_CFG=tests/grub-guitest-scene-on.cfg bash make-disk.sh $@ >/dev/null

build/test-gui-scene-off.img: kernel.bin $(APPS) $(SYSTEM_FILES) $(CONFIG_FILES) $(ASSETS_FILES) tests/grub-guitest-scene-off.cfg make-disk.sh
	GRUB_CFG=tests/grub-guitest-scene-off.cfg bash make-disk.sh $@ >/dev/null

test-compositor-scene-ab: build/test-gui-scene-on.img build/test-gui-scene-off.img
	sh tests/compositor-scene-ab-test.sh $^

# Full desktop integration: init starts seatd and compositor; compositor starts
# the unprivileged GUI test client and privileged shell with startup handles.
build/test-desktop.img: kernel.bin $(APPS) $(SYSTEM_FILES) $(CONFIG_FILES) $(ASSETS_FILES) tests/grub-desktop-test.cfg make-disk.sh
	GRUB_CFG=tests/grub-desktop-test.cfg bash make-disk.sh $@ >/dev/null

test-desktop: build/test-desktop.img
	sh tests/desktop-e2e-test.sh build/test-desktop.img

# Run GUI protocol, full desktop and a controlled baseline/optimized A/B benchmark.
test-compositor: test-gui test-desktop test-compositor-ab test-compositor-scene-ab

# Network: an e1000 on a QEMU UDP socket, tests/net-test.py is the other host
# (ARP, ping, the ARP queue, routing). e1000 is polled, e1000e uses MSI
build/test-net.img: kernel.bin $(APPS) $(SYSTEM_FILES) $(CONFIG_FILES) $(ASSETS_FILES) tests/grub-nettest.cfg make-disk.sh
	GRUB_CFG=tests/grub-nettest.cfg bash make-disk.sh $@ >/dev/null

test-net: build/test-net.img
	python3 tests/net-test.py build/test-net.img --device e1000 --fw uefi
	python3 tests/net-test.py build/test-net.img --device e1000e --smp 4 --fw uefi

# USB: flash drives on QEMU's xHCI (qemu-xhci + usb-storage). tests/usb-test.py: the shell
# reads and writes a drive, a second one is plugged in and out through the QEMU monitor
# (with MSI-X, and polled with noapic); tests/usb-root-test.sh: systest with the
# root filesystem on a USB drive found by root=UUID=; tests/usb-hid-test.py: usb-mouse and
# usb-tablet moved through QMP while evtest reads /dev/input/mouse, mouse unplugged and
# plugged in again (high speed with MSI-X; full speed, polled, boot protocol; 4 CPUs)
test-usb: kernel.bin $(APPS) build/test.img $(CONFIG_FILES) $(ASSETS_FILES) make-disk.sh
	python3 tests/usb-test.py --tag msix
	python3 tests/usb-test.py --tag polled --cmdline noapic
	python3 tests/usb-test.py --tag smp4 --smp 4
	sh tests/usb-root-test.sh
	python3 tests/usb-hid-test.py --tag msix
	python3 tests/usb-hid-test.py --tag polled --cmdline "noapic usbhid=boot" --usb1
	python3 tests/usb-hid-test.py --tag smp4 --smp 4

# The archive of the programs for GRUB's module2 (fs/initrd.c): /apps, /apps/core and
# /config, unpacked by the kernel into a tmpfs root (the system runs from memory)
build/apps.tar: $(APPS) $(SYSTEM_FILES) $(CONFIG_FILES) $(ASSETS_FILES)
	@rm -rf $(BUILD)/initrd && mkdir -p $(BUILD)/initrd/apps/core
	$(if $(SYSTEM_DIR),cp -r $(SYSTEM_DIR) $(BUILD)/initrd/system)
	cp $(filter-out $(BIN)/core/%,$(APPS)) $(BUILD)/initrd/apps/
	cp $(BIN)/core/* $(BUILD)/initrd/apps/core/
	cp -r config $(BUILD)/initrd/config
	$(if $(ASSETS_DIR),cp -r $(ASSETS_DIR) $(BUILD)/initrd/assets)
	tar --format=ustar --owner=0 --group=0 -cf $@ -C $(BUILD)/initrd .

# USB flash drive (tools/usb.sh): the same files as the disk images plus /boot/apps.tar.
# The drive is remembered in .usb-drive, so make usb needs no device name.
# The kernel reads the drive (xHCI + USB mass storage): GRUB passes root=UUID=...;
# the archive stays on the drive for the menu entry "programs from memory".
# USB_RAM=yes: every entry boots from the archive (the old way)
USB_FILES := kernel.bin $(APPS) $(SYSTEM_FILES) build/apps.tar grub.cfg $(CONFIG_FILES) $(ASSETS_FILES) tools/usb.sh

usb-init: $(USB_FILES)
	bash tools/usb.sh init $(DEV)

usb: $(USB_FILES)
	bash tools/usb.sh update

# --- Run (QEMU) ---------------------------------------------------------------

# UEFI firmware for QEMU (Fedora: edk2-ovmf, Debian/Ubuntu: ovmf)
OVMF_CODE ?= $(firstword $(wildcard /usr/share/edk2/ovmf/OVMF_CODE.fd /usr/share/OVMF/OVMF_CODE_4M.fd /usr/share/OVMF/OVMF_CODE.fd /usr/share/qemu/ovmf-x86_64-code.bin))
OVMF_VARS ?= $(firstword $(wildcard /usr/share/edk2/ovmf/OVMF_VARS.fd /usr/share/OVMF/OVMF_VARS_4M.fd /usr/share/OVMF/OVMF_VARS.fd /usr/share/qemu/ovmf-x86_64-vars.bin))
QEMU_UEFI = -drive if=pflash,format=raw,readonly=on,file=$(OVMF_CODE) -drive if=pflash,format=raw,file=ovmf_vars.fd

ovmf_vars.fd:
	cp $(OVMF_VARS) ovmf_vars.fd

# The guest as a host on a Linux tap interface, kernel <-> host both ways
# (ping, nc -u; qemu-full). make tap-nat makes the tap if it is missing, with the
# host's address NET_GW and the prefix length of NET_IP (/24 for NET_IP=dhcp).
# The guest gets NET_IP and the default route NET_GW from the kernel command
# line (ip= gw=). e1000e has MSI (interrupts); NET_DEV=e1000 is polled
TAP ?= tap0
NET_IP ?= 192.168.56.2/24
NET_GW ?= 192.168.56.1
NET_DEV ?= e1000e
NET_MAC ?= 52:54:00:12:34:56

# GRUB configuration with ip= gw= (rewritten only when the values change)
build/tap.cfg: FORCE
	@mkdir -p $(BUILD)
	@sed 's|multiboot2 /boot/kernel.bin\(.*\)$$|multiboot2 /boot/kernel.bin\1 ip=$(NET_IP) gw=$(NET_GW)|' grub.cfg > $@.tmp
	@if cmp -s $@.tmp $@; then rm $@.tmp; else mv $@.tmp $@; fi

build/tap.img: kernel.bin $(APPS) $(SYSTEM_FILES) $(CONFIG_FILES) $(ASSETS_FILES) build/tap.cfg make-disk.sh
	GRUB_CFG=build/tap.cfg bash make-disk.sh $@ >/dev/null

# The tap (made if missing, owned by the user who runs make), internet for the
# guest through the host (NAT) and a DHCP + DNS server on the tap if dnsmasq is
# installed (then: make qemu-full NET_IP=dhcp)
TAP_PREFIX = $(if $(findstring /,$(NET_IP)),$(lastword $(subst /, ,$(NET_IP))),24)
tap-nat:
	sudo sh tools/tap-nat.sh $(TAP) $(NET_GW)/$(TAP_PREFIX) $(shell id -un)

# Everything at once: UEFI, q35, NVMe disk, KVM, SMP with hyper-threading, network
# on the tap (address from NET_IP, NET_IP=dhcp for dhcpc).
# make qemu-full SMP_CORES=2 SMP_THREADS=1 MEM=2G TAP=tap1 NET_IP=dhcp
SMP_CORES ?= 4
SMP_THREADS ?= 2
MEM ?= 1G
qemu-full: build/tap.img ovmf_vars.fd
	qemu-system-x86_64 -serial stdio $(QEMU_UEFI) -machine q35 -enable-kvm -cpu host \
		-smp cores=$(SMP_CORES),threads=$(SMP_THREADS) -m $(MEM) -vga std \
		-drive file=build/tap.img,format=raw,if=none,id=nvmedisk -device nvme,drive=nvmedisk,serial=MYOS0001 \
		-netdev tap,id=n0,ifname=$(TAP),script=no,downscript=no -device $(NET_DEV),netdev=n0,mac=$(NET_MAC)

# Debugging the kernel: the same machine as qemu-full but without KVM (QEMU logs
# interrupts only when it emulates the CPU) and without the tap (QEMU's own
# network): build/debug.img = grub.cfg as it is. Every interrupt/exception and CPU
# reset goes to build/qemu-debug.log, a triple fault stops QEMU instead of
# rebooting, gdb attaches with
#   gdb kernel.bin -ex 'target remote :1234'
build/debug.img: kernel.bin $(APPS) $(SYSTEM_FILES) $(CONFIG_FILES) $(ASSETS_FILES) grub.cfg make-disk.sh
	bash make-disk.sh $@ >/dev/null

qemu-debug: build/debug.img ovmf_vars.fd
	qemu-system-x86_64 -serial stdio $(QEMU_UEFI) -machine q35 -m $(MEM) -vga std \
		-drive file=build/debug.img,format=raw,if=none,id=nvmedisk -device nvme,drive=nvmedisk,serial=MYOS0001 \
		-no-reboot -d int,cpu_reset -D $(BUILD)/qemu-debug.log -s

FORCE:

clean:
	rm -rf $(BUILD) kernel.bin

# Header dependencies generated by -MMD
-include $(shell find $(BUILD) -name '*.d' 2>/dev/null)

