# The programs: sources in system/ and apps/, in the directories they have on the
# disk. build/bin has the same ones (tools/stage-root.sh copies it to the root disk):
#   system/core      what the system itself starts, not services: init, login, shell
#   system/services  services and other programs in the background
#   system/drivers   drivers in user space, one directory each (system/services/devmgr)
#   system/bin       commands
#   system/tests     tests that run in MyOS
#   apps/<name>      a program with windows, with its .desktop file
BIN := $(BUILD)/bin
# PROGRAMS: dynamic programs; STATIC_PROGRAMS: static ones, which must also run when
# /system/libs can't be used (init, sh), and drivers. Names are
# paths in $(BIN). A program's build.mk lists its objects under
# $(MUSL_OBJ) and the libraries it uses as prerequisites: $(ULIB)/lib*.so, for a
# static one $(MUSL_ARLIB)/lib*.a (lib/musl/build.mk)
# CXX_PROGRAMS: dynamic ones in C++ (.cpp files, lib/libcxx/build.mk); without a C++
# compiler they are left out
PROGRAMS :=
CXX_PROGRAMS :=
STATIC_PROGRAMS :=
include $(sort $(wildcard system/*/*/build.mk apps/*/build.mk))

DYNAMIC_APPS := $(addprefix $(BIN)/,$(PROGRAMS))
CXX_APPS := $(if $(CXX_FOUND),$(addprefix $(BIN)/,$(CXX_PROGRAMS)))
STATIC_APPS := $(addprefix $(BIN)/,$(STATIC_PROGRAMS))
APPS := $(DYNAMIC_APPS) $(CXX_APPS) $(STATIC_APPS) $(OPTIONAL_APPS)

# PIE with PT_INTERP /system/libs/ld-musl-x86_64.so.1 (the kernel puts it at 8 MB, the
# linker after it); each .so prerequisite becomes a DT_NEEDED. -s: no debug
# information in the programs (smaller files on the disks)
$(DYNAMIC_APPS): $(MUSL_CC)
	$(call begin_step,Programs,Linking $@)
	@mkdir -p $(dir $@)
	$(MUSL_CC) -pie -s -Wl,--as-needed -Wl,-rpath-link,$(ULIB) $(MUSL_LDFLAGS) -o $@ $(filter %.o,$^) $(call so_files,$^)
	$(end_step)

# musl-clang++ adds libc++, libc++abi and libunwind
$(CXX_APPS): $(MUSL_CC) $(CXX_STAMP)
	$(call begin_step,Programs,Linking $@)
	@mkdir -p $(dir $@)
	$(MUSL_CXX) -pie -s -Wl,--as-needed -Wl,-rpath-link,$(ULIB) -o $@ $(filter %.o,$^) $(call so_files,$^)
	$(end_step)

# Everything inside, no PT_INTERP: only the kernel is needed to start it
$(STATIC_APPS): $(MUSL_CC)
	$(call begin_step,Programs,Linking $@)
	@mkdir -p $(dir $@)
	$(MUSL_CC) -static-pie -s -o $@ $(filter %.o,$^) -Wl,--start-group $(filter %.a,$^) -Wl,--end-group
	$(end_step)
