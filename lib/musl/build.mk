# --- musl: the C library of the programs ---------------------------------------
#
# musl as released (unmodified, version in third_party/sources.cfg). It is built here
# out of tree and installed into a sysroot:
#   $(MUSL_SYSROOT)/usr/include               headers (only for building, on this machine)
#   $(MUSL_SYSROOT)/usr/lib/{libc.a,libc.so,crt1.o,Scrt1.o,rcrt1.o,crti.o,crtn.o}
# On the disks there is one directory for all of it (ROOTFS, copied onto the root of
# the system partition):
#   /system/libs/ld-musl-x86_64.so.1   libc.so: the C library and the dynamic linker
#                                      at once, the PT_INTERP of every dynamic program
#   /system/libs/lib*.so               shared libraries of lib/ built with musl
# --syslibdir gives the PT_INTERP path; the linker's default search path
# (/lib:/usr/local/lib:/usr/lib in dynlink.c) becomes /system/libs in a copy of the
# sources (build/musl/src), so $(MUSL_SRC) stays as released. LD_LIBRARY_PATH
# still comes first; /config/musl/ld.path, if someone creates it, replaces the default.
# MyOS has no /etc: MUSL_PATHS moves every /etc path of musl in the same copy to
# /config: the files of netd and authd to their directories (netd's dns.cfg has the
# resolv.conf format), the rest to /config/musl.
# The kernel has no user ids: lib/musl/overlay replaces the files of musl that ask it
# for them (they read the ids from the program's subject).
# musl rebuilds when a version there, the overlay or this file changes
MUSL_SRC := $(call third_party,musl)
MUSL_BUILD := $(BUILD)/musl
MUSL_SYSROOT := $(MUSL_BUILD)/sysroot
MUSL_STAMP := $(MUSL_BUILD)/installed
MUSL_LIBDIR := /system/libs
MUSL_LDSO := $(MUSL_LIBDIR)/ld-musl-x86_64.so.1
# clang for the programs: musl's headers and startup files, compiler-rt, lld, PT_INTERP =
# MUSL_LDSO; -static, -static-pie, -shared work as usual. musl-clang++ is the same for C++
MUSL_CC := $(MUSL_BUILD)/musl-clang
MUSL_CXX := $(MUSL_BUILD)/musl-clang++

# system() and popen() run /system/bin/sh -c: there is no /bin/sh either.
# sed script: musl's paths -> the ones of MyOS. The library path file loses the
# <ldso dir>/.. prefix; the last line takes every /etc file not named above it
MUSL_PATHS := \
	-e 's|sys_path = "/lib:/usr/local/lib:/usr/lib";|sys_path = "$(MUSL_LIBDIR)";|' \
	-e 's|/etc/ld-musl-" LDSO_ARCH "\.path"|/config/musl/ld.path"|' \
	-e 's|prefix_len = z-ldso\.name;|prefix_len = 0;|' \
	-e 's|/etc/resolv\.conf|/config/netd/dns.cfg|g' \
	-e 's|/etc/hosts|/config/netd/hosts|g' \
	-e 's|/etc/services|/config/netd/services|g' \
	-e 's|/etc/mtab|/proc/mounts|g' \
	-e 's|/etc/passwd|/config/authd/passwd|g' \
	-e 's|/etc/group|/config/authd/group|g' \
	-e 's|/etc/|/config/musl/|g' \
	-e 's|/bin/sh|/system/bin/sh|g'

# The tree copied onto the root of every disk (tools/make-disk.sh, tools/usb.sh)
ROOTFS := $(BUILD)/rootfs
ULIB := $(ROOTFS)$(MUSL_LIBDIR)
ROOTFS_FILES := $(ROOTFS)$(MUSL_LDSO)
export ROOTFS

# -fPIE: libc.a of position independent code (static-pie programs). With an -O in CFLAGS
# musl doesn't choose its own (-Os, -O3 for some files). The sub-make gets no variables or flags of this make
MUSL_OVERLAY := $(shell find lib/musl/overlay -type f)
$(MUSL_STAMP): $(RT_STAMP) $(THIRD_PARTY_STAMP) lib/musl/build.mk $(MUSL_OVERLAY)
	$(call begin_step,musl,Building the C library musl)
	rm -rf $(MUSL_BUILD)/src $(MUSL_BUILD)/obj $(MUSL_SYSROOT)
	mkdir -p $(MUSL_BUILD)/obj
	cp -R $(MUSL_SRC) $(MUSL_BUILD)/src
	cp -R lib/musl/overlay/. $(MUSL_BUILD)/src/
	cd $(MUSL_BUILD)/src && find src include ldso -name '*.[ch]' -exec sed -i $(MUSL_PATHS) {} +
	grep -q 'sys_path = "$(MUSL_LIBDIR)";' $(MUSL_BUILD)/src/ldso/dynlink.c && \
		grep -q 'prefix_len = 0;$$' $(MUSL_BUILD)/src/ldso/dynlink.c && \
		grep -q '"%.\*s/config/musl/ld\.path"' $(MUSL_BUILD)/src/ldso/dynlink.c || \
		{ echo "musl: the library paths of ldso/dynlink.c were not found"; exit 1; }
	cd $(MUSL_BUILD)/obj && CC="$(strip $(CCACHE) $(CLANG)) --target=$(ARCH_TRIPLE) --ld-path=$(LD_PATH)" \
		AR="$(AR)" RANLIB="$(AR) s" LIBCC="$(abspath $(RT_LIB))" CFLAGS="$(OPT_CFLAGS) -fPIE" \
		"$(abspath $(MUSL_BUILD))/src/configure" --prefix=/usr --syslibdir=$(MUSL_LIBDIR) \
		--enable-shared --enable-static > configure.log 2>&1
	$(call step_log,$$($(MUSL_MAKE) -n | wc -l),$(MUSL_BUILD)/make.log)
	$(MUSL_MAKE) -j$(MUSL_JOBS) > $(MUSL_BUILD)/make.log 2>&1 || { tail -20 $(MUSL_BUILD)/make.log; exit 1; }
	$(MUSL_MAKE) install DESTDIR="$(abspath $(MUSL_SYSROOT))" > $(MUSL_BUILD)/install.log 2>&1
	@! LC_ALL=C grep -aqE '/etc/|[^m]/bin/sh' $(MUSL_SYSROOT)/usr/lib/libc.so || { echo "musl: libc.so still has a path in /etc or /bin/sh"; exit 1; }
	touch $@
	$(end_step)
MUSL_JOBS ?= $(shell nproc 2>/dev/null || echo 2)
MUSL_MAKE = env -u MAKEFLAGS -u MFLAGS -u MAKELEVEL -u MAKEOVERRIDES $(MAKE) -C $(MUSL_BUILD)/obj --no-print-directory

# Rewritten only when its text changes (another clang, too): the programs are rebuilt then
$(MUSL_CC): tools/musl-clang.sh $(MUSL_STAMP) FORCE
	@CCACHE="$(CCACHE)" sh tools/musl-clang.sh "$(CC)" "$(LD_PATH)" $(ARCH_TRIPLE) "$(abspath $(MUSL_SYSROOT))" "$(abspath $(RT_RESOURCES))" $(MUSL_LDSO) > $@.tmp
	@chmod +x $@.tmp
	@ln -sf musl-clang $(MUSL_CXX)
	@if cmp -s $@.tmp $@; then rm $@.tmp; else mv $@.tmp $@; fi

# musl's install made the linker a link to /usr/lib/libc.so (absolute, on this
# machine); FAT has no links, so the disks get the file itself. Programs ask for
# libc.so by that name (DT_NEEDED) but the linker knows it is itself, so no libc.so
# is needed on the disks
$(ROOTFS)$(MUSL_LDSO): $(MUSL_STAMP)
	@mkdir -p $(dir $@)
	cp $(MUSL_SYSROOT)/usr/lib/libc.so $@

# How programs and libraries are compiled. Headers: lib/libmyos/compat first (MyOS
# headers that are different for musl, like types.h), the include/ of every library,
# then musl's; kernel/include/shared last (-idirafter), so a standard name (fcntl.h,
# sys/socket.h...) is musl's and only the MyOS ones (handle.h, input.h, fb.h,
# sysinfo.h...) come from there. -fPIC: the same objects go into programs (PIE),
# shared libraries and archives. -MD, not -MMD: for clang the headers behind -idirafter
# are the system's, and the ABI of the kernel is there. Without -g: the linker leaves debug information out (-s)
MUSL_OBJ := $(BUILD)/musl-user
MUSL_ARLIB := $(MUSL_OBJ)/archives
MUSL_INCLUDES := lib/libmyos/compat $(sort $(wildcard lib/*/include))
MUSL_CFLAGS = -std=gnu99 $(OPT_CFLAGS) -Wall -Wextra -Werror \
	-fPIC -fno-common -MD -MP -D_GNU_SOURCE \
	$(ARCH_CFLAGS) $(ARCH_CONFIG_CPPFLAGS) $(EXTRA_CFLAGS) \
	$(addprefix -I,$(MUSL_INCLUDES)) -idirafter kernel/include/shared

# A shared library of lib/ for /system/libs: $(eval $(call musl_shlib,name,sources,libraries))
# gives $(ULIB)/lib<name>.so (SONAME lib<name>.so) from the sources, linked with the
# libraries it needs (names without lib/.so), and $(MUSL_ARLIB)/lib<name>.a of the same
# objects for static programs; link rules in lib/build.mk. A name with .so in it is a
# versioned file name: z.so.1 = libz.so.1 and libz.a. MUSL_LDFLAGS of the target: more
# linker options
musl_so = $(ULIB)/lib$(1)$(if $(findstring .so,$(1)),,.so)
musl_ar = $(MUSL_ARLIB)/lib$(firstword $(subst .so, ,$(1))).a
# The shared libraries among the prerequisites, versioned ones too
so_files = $(foreach f,$(1),$(if $(findstring .so,$(notdir $(f))),$(f)))
define musl_shlib
MUSL_SHLIBS += $(call musl_so,$(1))
$(call musl_so,$(1)): $(patsubst %.c,$(MUSL_OBJ)/%.o,$(2)) $(foreach l,$(3),$(call musl_so,$(l)))
MUSL_ARCHIVES += $(call musl_ar,$(1))
$(call musl_ar,$(1)): $(patsubst %.c,$(MUSL_OBJ)/%.o,$(2))
endef
MUSL_SHLIBS :=
MUSL_ARCHIVES :=
