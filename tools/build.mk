# GNU Make dependency graph shared by all build and image commands.
.DEFAULT_GOAL := image
.DELETE_ON_ERROR:
BUILD := build
CONFIG_DIR := $(BUILD)/config
CONFIG_MK := $(CONFIG_DIR)/config.mk

# Recipes don't print their commands (make V=1 does), they say what they do: the first
# line $(call begin_step,part of the build,text), the last one $(end_step).
# tools/progress.sh makes the bar of these; it must know a new slow part (weight_of)
ifneq ($(V),1)
.SILENT:
endif
ifneq ($(BUILD_PROGRESS),)
# The @@ at the end: make writes the end of the line separately, after others maybe
begin_step = @$(info @@step $@|$(1)|$(2)@@)
end_step = @echo '@@done $@'
# A step with many of its own: a line in the log $(2) for each of $(1)
step_log = @echo "@@log $@|$(1)|$(2)"
else ifeq ($(findstring s,$(filter-out -%,$(firstword $(MAKEFLAGS)))),)
begin_step = @$(info $(2))
endif

$(CONFIG_MK):
	sh tools/configure.sh --arch "$(or $(ARCH),x86_64)"

# Made again with the same settings when the toolchain in it may be another one. Not by the
# rule: make would read the rest of the build files with the old settings first. When that
# was last done: the date of $(CONFIG_CHECKED). $(CONFIG_MK) gets a new one only with other
# settings, because everything is compiled again then
CONFIG_CHECKED := $(CONFIG_DIR)/checked
ifneq ($(if $(wildcard $(CONFIG_MK)),$(if $(wildcard $(CONFIG_CHECKED)),$(shell find tools/configure.sh platforms/*/toolchain.sh -newer $(CONFIG_CHECKED)),never)),)
CONFIG_MADE := $(shell sh tools/configure.sh --refresh)
ifneq ($(.SHELLSTATUS),0)
$(error The settings in $(CONFIG_MK) could not be made again)
endif
endif

include $(CONFIG_MK)
ifneq ($(shell test "$(IMAGE_SIZE)" -ge 112 2>/dev/null && echo valid),valid)
$(if $(IMAGE_SIZE),$(if $(filter 1,$(BUILD_PROGRESS)),,$(warning IMAGE_SIZE=$(IMAGE_SIZE) in $(CONFIG_MK) is too small for the FAT32 root partition; using 512 MiB. Run 'sh tools/configure.sh --refresh --image-size 512' to save this setting.)))
IMAGE_SIZE := 512
endif
ifneq ($(PLATFORM),)
ifneq ($(ARCH),$(PLATFORM))
$(error Active platform is $(PLATFORM). Run tools/configure.sh --arch $(ARCH) to switch)
endif

AS := $(ARCH_AS)
CC := $(ARCH_CC)
LD := $(ARCH_LD)
AR := $(ARCH_AR)
NM := $(ARCH_NM)

# The compiler writes to tools/progress.sh, not to the terminal. Only for the recipes, not
# for the saved commands (command_changed): make usb and make run call make a second time
# without tools/progress.sh, and that must not compile everything again
COLOR_CFLAGS := $(if $(filter 1,$(BUILD_COLOR)),-fdiagnostics-color=always)

# For every file of the kernel, the programs and the libraries; another level:
# tools/configure.sh --cflags -O1 (EXTRA_CFLAGS come later on the command line)
OPT_CFLAGS := -O2
# Without the options that a Linux distribution gives its clang in /etc/clang
CLANG := $(CC) --no-default-config

# With ccache installed a file compiled before (then came make clean or another branch)
# is taken from its cache. make CCACHE= does without it
CCACHE ?= $(shell command -v ccache 2>/dev/null)
CCACHE := $(CCACHE)

# An object is compiled again when its command changes, not with every change of a
# build.mk. Its rule has $$(call command_changed,$$(COMMAND)) as a prerequisite and
# $(call save_command,$(COMMAND)) in the recipe, which keeps the command in <object>.cmd
command_changed = $(call different,$(strip $(1)),$(strip $(file <$@.cmd)))
different = $(if $(subst x$(1),,x$(2))$(subst x$(2),,x$(1)),command-changed)
save_command = @mkdir -p $(dir $@) && printf '%s\n' '$(subst ','\'',$(strip $(1)))' > $@.cmd
.PHONY: command-changed
command-changed:
.SECONDEXPANSION:

# C flags of the kernel (programs: MUSL_CFLAGS in lib/musl/build.mk). -nostdlibinc: no
# headers of the host, only the ones of the compiler
BASE_CFLAGS := -Wall -Wextra -g $(OPT_CFLAGS) -std=gnu99 -ffreestanding -fno-builtin -nostdlibinc \
	$(ARCH_CFLAGS) $(ARCH_CONFIG_CPPFLAGS) $(EXTRA_CFLAGS) -fno-pie -fno-pic -fno-stack-protector \
	-fno-common -fno-asynchronous-unwind-tables -MMD -MP -Werror

# Kernel: -mno-red-zone because interrupts use the kernel stack below rsp
#   -mgeneral-regs-only    the kernel never touches the FPU/SSE registers: they belong to
#                          the running program (the scheduler saves them, kernel/include/arch/x86_64/fpu.h)
#   -fno-strict-aliasing, -fwrapv, -fno-delete-null-pointer-checks    like Linux: the kernel
#                          reads the same bytes as different types (packets, disk blocks),
#                          its counters wrap around, and address 0 can be memory
KERNEL_CFLAGS := $(BASE_CFLAGS) $(ARCH_KERNEL_CFLAGS) -fno-omit-frame-pointer \
	-fno-strict-aliasing -fwrapv -fno-delete-null-pointer-checks -D__MYOS_KERNEL__ -I kernel/include -I kernel/include/shared
ASFLAGS := $(ARCH_ASFLAGS)
LDFLAGS := $(ARCH_LDFLAGS) $(EXTRA_LDFLAGS)

include kernel/build.mk lib/build.mk apps/build.mk
include platforms/$(PLATFORM)/image.mk

# Any change to generated configuration or build recipes links everything again: they
# say what a program or library consists of. The objects look at their own commands
# (command_changed) and at the settings, which can mean another compiler
BUILD_RULES := $(filter-out %.d,$(MAKEFILE_LIST)) $(THIRD_PARTY_STAMP)
$(KERNEL_OBJ) $(LIBSYS_OBJ): $(CONFIG_MK)
$(KERNEL_BIN) $(IMAGE) $(DYNAMIC_APPS) $(CXX_APPS) $(STATIC_APPS) $(MUSL_SHLIBS) $(MUSL_ARCHIVES): $(BUILD_RULES)
$(APPS) $(ROOTFS_FILES): $(CONFIG_MK)

.PHONY: build kernel apps config-check FORCE
build: kernel apps
kernel: $(KERNEL_BIN)
apps: $(APPS) $(ROOTFS_FILES)
config-check:
	@echo "PLATFORM=$(PLATFORM) CC=$(CC) LD=$(LD)"
	@echo "CFLAGS=$(BASE_CFLAGS)"
FORCE:

-include $(shell find $(BUILD)/kernel $(BUILD)/libsys $(BUILD)/musl-user -name '*.d' 2>/dev/null)

endif
