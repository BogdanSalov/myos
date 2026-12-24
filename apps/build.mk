BIN := $(BUILD)/bin
# PROGRAMS: built with the MyOS C library (lib/libc). MUSL_PROGRAMS: dynamic musl
# programs (lib/musl/build.mk); a program's build.mk lists its objects under
# $(MUSL_OBJ) and the /system/libs libraries it uses ($(ULIB)/lib*.so) as prerequisites
PROGRAMS :=
MUSL_PROGRAMS :=
include $(sort $(wildcard apps/*/build.mk))

NATIVE_APPS := $(addprefix $(BIN)/,$(PROGRAMS))
MUSL_APPS := $(addprefix $(BIN)/,$(MUSL_PROGRAMS))
APPS := $(NATIVE_APPS) $(MUSL_APPS) $(OPTIONAL_APPS)

# -s: no debug information in the programs (smaller files on the disks).
# libsys.a after the objects: only the parts a program uses are linked
$(NATIVE_APPS): $(USER_LIB_OBJ) $(USER_LD) $(FONTLIB) $(LIBSYS)
	@mkdir -p $(dir $@)
	$(LD) $(LDFLAGS) -s -T $(USER_LD) -o $@ $(filter %.o,$^) $(filter %.a,$^)

# PIE with PT_INTERP /system/libs/ld-musl-x86_64.so.1 (the kernel puts it at 8 MB, the
# linker after it); each .so prerequisite becomes a DT_NEEDED
$(MUSL_APPS): $(MUSL_SPECS)
	@mkdir -p $(dir $@)
	$(MUSL_CC) -pie -s -Wl,--as-needed -Wl,-rpath-link,$(ULIB) -o $@ $(filter %.o,$^) $(call so_files,$^)
