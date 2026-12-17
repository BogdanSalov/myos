BIN := $(BUILD)/bin
PROGRAMS :=
include $(sort $(wildcard apps/*/build.mk))

NATIVE_APPS := $(addprefix $(BIN)/,$(PROGRAMS))
ifeq ($(ENABLE_MUSL),yes)
include lib/libc/musl.mk apps/musltest/optional.mk apps/dyntest/optional.mk
endif
APPS := $(NATIVE_APPS) $(OPTIONAL_APPS)

# -s: no debug information in the programs (smaller files on the disks).
# libsys.a after the objects: only the parts a program uses are linked
$(NATIVE_APPS): $(USER_LIB_OBJ) $(USER_LD) $(FONTLIB) $(LIBSYS)
	@mkdir -p $(dir $@)
	$(LD) $(LDFLAGS) -s -T $(USER_LD) -o $@ $(filter %.o,$^) $(filter %.a,$^)
