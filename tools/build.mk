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

include $(CONFIG_MK)
ifneq ($(shell test "$(IMAGE_SIZE)" -ge 112 2>/dev/null && echo valid),valid)
$(if $(IMAGE_SIZE),$(if $(filter 1,$(BUILD_PROGRESS)),,$(warning IMAGE_SIZE=$(IMAGE_SIZE) in $(CONFIG_MK) is too small for the FAT32 root partition; using 128 MiB. Run 'sh tools/configure.sh --image-size 128' to save this setting.)))
IMAGE_SIZE := 128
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

# The compiler writes to tools/progress.sh, not to the terminal
ifeq ($(BUILD_COLOR),1)
EXTRA_CFLAGS += -fdiagnostics-color=always
endif

# C flags of the kernel (programs: MUSL_CFLAGS in lib/musl/build.mk)
BASE_CFLAGS := -Wall -Wextra -g -std=gnu99 -ffreestanding -fno-builtin -nostdlib \
	$(ARCH_CFLAGS) $(ARCH_CONFIG_CPPFLAGS) $(EXTRA_CFLAGS) -fno-pie -fno-pic -fno-stack-protector \
	-fno-common -fno-asynchronous-unwind-tables -MMD -MP -Werror

# Kernel: -mno-red-zone because interrupts use the kernel stack below rsp
#   -mgeneral-regs-only    the kernel never touches the FPU/SSE registers: they belong to
#                          the running program (the scheduler saves them, kernel/include/arch/x86_64/fpu.h)
KERNEL_CFLAGS := $(BASE_CFLAGS) $(ARCH_KERNEL_CFLAGS) -fno-omit-frame-pointer -D__MYOS_KERNEL__ -I kernel/include -I kernel/include/shared
ASFLAGS := $(ARCH_ASFLAGS)
LDFLAGS := $(ARCH_LDFLAGS) $(EXTRA_LDFLAGS)

include kernel/build.mk lib/build.mk apps/build.mk
include platforms/$(PLATFORM)/image.mk

# Any change to generated configuration or build recipes invalidates outputs
# compiled with the previous toolchain/settings.
BUILD_RULES := $(filter-out %.d,$(MAKEFILE_LIST)) $(THIRD_PARTY_STAMP)
$(KERNEL_OBJ) $(LIBSYS_OBJ): $(BUILD_RULES)
$(IMAGE): $(BUILD_RULES)
$(STATIC_APPS): $(BUILD_RULES)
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
