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
endif
endif
ifneq ($(MUSL_GCC),)
MUSL_APPS := $(BIN)/musltest $(MUSL_PIE)
# After the rule above (it links with lib/libc/user.ld): the disks below get them too
OPTIONAL_APPS += $(MUSL_APPS)
endif
# libsys: -I lib/libsys/include and the archive (musltest checks it from a musl program)
MUSL_LIBSYS := -I lib/libsys/include
$(BIN)/musltest: apps/musltest/musltest.c $(MUSL_DEP) $(LIBSYS)
	@mkdir -p $(dir $@)
	$(MUSL_GCC) -static -O2 -Wall -Werror -s -Wl,-Ttext-segment=0x800000 $(MUSL_LIBSYS) $< $(LIBSYS) -o $@
$(BIN)/musltest-pie: apps/musltest/musltest.c $(MUSL_DEP) $(LIBSYS)
	@mkdir -p $(dir $@)
	$(MUSL_GCC) -static-pie -fPIE -O2 -Wall -Werror -s $(MUSL_LIBSYS) $< $(LIBSYS) -o $@

