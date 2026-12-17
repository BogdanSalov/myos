# --- musl (optional) ------------------------------------------------------------
#
# MUSL_DIR: a musl install dir, only include/ and lib/ are needed (tools/musl-build.sh
# makes one). Programs are compiled with gcc and a specs file made from it
# (tools/musl-specs.sh, like musl-gcc), so no musl-gcc is needed. Default: the first
# of these that exists; another one: make MUSL_DIR=/path (no spaces)
MUSL_DIR ?= $(firstword $(wildcard $(HOME)/musl/build))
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

# Dynamic linking: musl's libc.so is the C library and the dynamic linker at once.
# Only lib/libc.so goes to MyOS (the headers stay on this machine). build/system is
# /system on the disks, and on the USB drive:
#   /system/lib/libc.so, /system/lib/ld-myos.so   the same file (ld-myos.so: PT_INTERP)
#   /system/lib/libdyntest.so, libdynplug.so     test libraries of apps/dyntest
# Without MUSL_DIR/lib/libc.so nothing of this is built and the disks have no /system
SYS := $(BUILD)/system
SYSTEM_FILES :=
ifneq ($(MUSL_LIBC),)
SYSTEM_FILES += $(SYS)/lib/libc.so $(SYS)/lib/ld-myos.so $(SYS)/lib/libdyntest.so $(SYS)/lib/libdynplug.so
OPTIONAL_APPS += $(BIN)/dyntest
# A libc.so not built by tools/musl-build.sh looks in /lib:/usr/local/lib:/usr/lib
# (its default path is compiled in): the test programs then carry /system/lib
# themselves (DT_RUNPATH)
ifeq ($(shell grep -qaF '/system/lib' "$(MUSL_LIBC)" && echo yes),)
DYN_RPATH := -Wl,-rpath,/system/lib
$(info musl: $(MUSL_LIBC) looks for libraries in /lib:/usr/lib, not /system/lib (see tools/musl-build.sh))
endif
endif
# For tools/make-disk.sh and tools/usb.sh: the tree copied to /system (empty: none)
SYSTEM_DIR := $(if $(SYSTEM_FILES),$(SYS))
export SYSTEM_DIR

$(SYS)/lib/libc.so: $(MUSL_LIBC) $(MUSL_SPECS)
	@mkdir -p $(dir $@)
	cp -L "$<" $@
$(SYS)/lib/ld-myos.so: $(SYS)/lib/libc.so
	cp $< $@
