# GNU Make dependency graph shared by all build and image commands.
.DEFAULT_GOAL := image
.DELETE_ON_ERROR:
BUILD := build
CONFIG_DIR := $(BUILD)/config
CONFIG_MK := $(CONFIG_DIR)/config.mk

$(CONFIG_MK):
	sh tools/configure.sh --arch "$(or $(ARCH),x86_64)"

include $(CONFIG_MK)
ifneq ($(shell test "$(IMAGE_SIZE)" -ge 112 2>/dev/null && echo valid),valid)
$(warning IMAGE_SIZE=$(IMAGE_SIZE) in $(CONFIG_MK) is too small for the FAT32 root partition; using 128 MiB. Run 'sh tools/configure.sh --image-size 128' to save this setting.)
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

# Common C flags (kernel and programs)
BASE_CFLAGS := -Wall -Wextra -g -std=gnu99 -ffreestanding -fno-builtin -nostdlib \
	$(ARCH_CFLAGS) $(ARCH_CONFIG_CPPFLAGS) $(EXTRA_CFLAGS) -fno-pie -fno-pic -fno-stack-protector \
	-fno-common -fno-asynchronous-unwind-tables -MMD -MP -Werror

# Kernel: -mno-red-zone because interrupts use the kernel stack below rsp
#   -mgeneral-regs-only    the kernel never touches the FPU/SSE registers: they belong to
#                          the running program (the scheduler saves them, kernel/include/arch/x86_64/fpu.h)
KERNEL_CFLAGS := $(BASE_CFLAGS) $(ARCH_KERNEL_CFLAGS) -fno-omit-frame-pointer -D__MYOS_KERNEL__ -I kernel/include -I kernel/include/shared
# Keep depfile paths relative to the checkout so moving it or changing the
# container mount path does not make every header look like it disappeared.
USER_INCLUDES := $(sort $(wildcard lib/*/include))
USER_CFLAGS := $(BASE_CFLAGS) $(addprefix -I,$(USER_INCLUDES)) -I kernel/include/shared
ASFLAGS := $(ARCH_ASFLAGS)
LDFLAGS := $(ARCH_LDFLAGS) $(EXTRA_LDFLAGS)

include kernel/build.mk lib/build.mk apps/build.mk
include platforms/$(PLATFORM)/image.mk

# Any change to generated configuration or build recipes invalidates outputs
# compiled with the previous toolchain/settings.
BUILD_RULES := $(filter-out %.d,$(MAKEFILE_LIST))
$(KERNEL_OBJ) $(USER_LIB_OBJ) $(LIBSYS_OBJ) $(BUILD)/libsys/abi-check.o $(BUILD)/libfont/font_ot.o $(BUILD)/libfont/font_render.o: $(BUILD_RULES)
$(BUILD)/user/apps/systest/wpa2.o $(BUILD)/user/kernel/drivers/net/mt7921e_resources.o: $(BUILD_RULES)
$(IMAGE): $(BUILD_RULES)
$(NATIVE_APPS): $(BUILD_RULES)
$(APPS) $(ROOTFS_FILES): $(CONFIG_MK)

.PHONY: build kernel apps config-check FORCE
build: kernel apps
kernel: $(KERNEL_BIN)
apps: $(APPS) $(ROOTFS_FILES)
config-check:
	@echo "PLATFORM=$(PLATFORM) CC=$(CC) LD=$(LD)"
	@echo "CFLAGS=$(BASE_CFLAGS)"
FORCE:

-include $(shell find $(BUILD)/kernel $(BUILD)/user $(BUILD)/libfont $(BUILD)/libsys $(BUILD)/musl-user -name '*.d' 2>/dev/null)

endif
