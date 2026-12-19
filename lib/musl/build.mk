# --- musl: the C library of the programs ---------------------------------------
#
# third_party/musl is musl as released (the tarball, unmodified; version in its
# VERSION file). It is built here out of tree and installed into a sysroot with the
# standard Linux paths, so the musl dynamic linker needs no MyOS changes:
#   $(MUSL_SYSROOT)/usr/include               headers (only for building, on this machine)
#   $(MUSL_SYSROOT)/usr/lib/{libc.a,libc.so,crt1.o,Scrt1.o,rcrt1.o,crti.o,crtn.o}
# On the disks (ROOTFS, copied onto the root of the system partition):
#   /lib/ld-musl-x86_64.so.1    libc.so: the C library and the dynamic linker at once,
#                               the PT_INTERP of every dynamic program
#   /usr/lib/lib*.so            shared libraries of lib/ built with musl
# The linker looks for libraries in LD_LIBRARY_PATH, then the directories listed in
# /etc/ld-musl-x86_64.path (if there is one), else /lib:/usr/local/lib:/usr/lib.
# musl rebuilds when its VERSION or this file changes (after any other change to
# third_party/musl: rm -rf build/musl)
MUSL_SRC := third_party/musl
MUSL_BUILD := $(BUILD)/musl
MUSL_SYSROOT := $(MUSL_BUILD)/sysroot
MUSL_STAMP := $(MUSL_BUILD)/installed
MUSL_LDSO := /lib/ld-musl-x86_64.so.1
MUSL_SPECS := $(MUSL_BUILD)/musl-gcc.specs
# gcc with the specs file works like musl-gcc: musl's headers and startup files,
# PT_INTERP = MUSL_LDSO; -static, -static-pie, -shared work as usual
MUSL_CC := $(CC) -specs $(MUSL_SPECS)

# The tree copied onto the root of every disk (tools/make-disk.sh, tools/usb.sh)
ROOTFS := $(BUILD)/rootfs
ULIB := $(ROOTFS)/usr/lib
ROOTFS_FILES := $(ROOTFS)/lib/ld-musl-x86_64.so.1
export ROOTFS

# -fPIE: libc.a of position independent code (static-pie programs); Fedora's gcc
# doesn't make it by default. The sub-make gets no variables or flags of this make
$(MUSL_STAMP): $(MUSL_SRC)/VERSION lib/musl/build.mk
	rm -rf $(MUSL_BUILD)/obj $(MUSL_SYSROOT)
	mkdir -p $(MUSL_BUILD)/obj
	cd $(MUSL_BUILD)/obj && CC="$(CC)" CROSS_COMPILE="$(CROSS_COMPILE)" CFLAGS="-fPIE" \
		"$(abspath $(MUSL_SRC))/configure" --prefix=/usr --syslibdir=/lib \
		--enable-shared --enable-static > configure.log 2>&1
	$(MUSL_MAKE) -j$(MUSL_JOBS) > $(MUSL_BUILD)/make.log 2>&1 || { tail -20 $(MUSL_BUILD)/make.log; exit 1; }
	$(MUSL_MAKE) install DESTDIR="$(abspath $(MUSL_SYSROOT))" > $(MUSL_BUILD)/install.log 2>&1
	@echo "musl $$(cat $(MUSL_SRC)/VERSION): $(MUSL_SYSROOT)"
	touch $@
MUSL_JOBS ?= $(shell nproc 2>/dev/null || echo 2)
MUSL_MAKE = env -u MAKEFLAGS -u MFLAGS -u MAKELEVEL -u MAKEOVERRIDES $(MAKE) -C $(MUSL_BUILD)/obj --no-print-directory

# Rewritten only when its text changes: the programs are rebuilt then
$(MUSL_SPECS): tools/musl-specs.sh $(MUSL_STAMP) FORCE
	@{ sh tools/musl-specs.sh "$(abspath $(MUSL_SYSROOT))/usr" $(MUSL_LDSO); } > $@.tmp
	@if cmp -s $@.tmp $@; then rm $@.tmp; else mv $@.tmp $@; fi

# musl's install made /lib/ld-musl-x86_64.so.1 a link to /usr/lib/libc.so (absolute,
# on this machine); FAT has no links, so the disks get the file itself. Programs ask
# for libc.so by that name (DT_NEEDED) but the linker knows it is itself, so
# /usr/lib/libc.so is not needed on the disks
$(ROOTFS)/lib/ld-musl-x86_64.so.1: $(MUSL_STAMP)
	@mkdir -p $(dir $@)
	cp $(MUSL_SYSROOT)/usr/lib/libc.so $@

# Programs and libraries compiled against musl. Headers: lib/libmyos/compat first
# (MyOS headers that are different for musl, like types.h), the include/ of every
# library but lib/libc, then musl's; kernel/include/shared last (-idirafter), so a
# standard name (fcntl.h, sys/socket.h...) is musl's and only the MyOS ones
# (handle.h, input.h, fb.h, sysinfo.h...) come from there. -fPIC: the same objects go
# into programs (PIE) and shared libraries. No -Wformat-truncation and
# -Wstringop-truncation: gcc checks snprintf/strncpy only with builtins (lib/libc
# code is built with -fno-builtin), and MyOS cuts long messages on purpose
MUSL_OBJ := $(BUILD)/musl-user
MUSL_INCLUDES = lib/libmyos/compat $(filter-out lib/libc/include,$(USER_INCLUDES))
MUSL_CFLAGS = -std=gnu99 -O2 -g -Wall -Wextra -Werror -Wno-format-truncation -Wno-stringop-truncation \
	-fPIC -fno-common -MMD -MP -D_GNU_SOURCE \
	$(ARCH_CFLAGS) $(ARCH_CONFIG_CPPFLAGS) $(EXTRA_CFLAGS) \
	$(addprefix -I,$(MUSL_INCLUDES)) -idirafter kernel/include/shared

# A shared library of lib/ for /usr/lib: $(eval $(call musl_shlib,name,sources,libraries))
# gives $(ULIB)/lib<name>.so (SONAME lib<name>.so) from the sources, linked with the
# libraries it needs (names without lib/.so); link rule in lib/build.mk
define musl_shlib
MUSL_SHLIBS += $(ULIB)/lib$(1).so
$(ULIB)/lib$(1).so: $(patsubst %.c,$(MUSL_OBJ)/%.o,$(2)) $(foreach l,$(3),$(ULIB)/lib$(l).so)
endef
MUSL_SHLIBS :=
