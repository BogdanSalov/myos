# ARM64 build stage.
#
# This deliberately builds only the architecture bring-up stub plus isolated
# architecture primitives. It is a valid AArch64 ELF for compiler/linker
# validation, NOT a bootable MyOS kernel yet.

.PHONY: all kernel apps clean config-check help
.DEFAULT_GOAL := all

ARM64_CFLAGS := -Wall -Wextra -Werror -std=gnu99 -g -O2 \
	-ffreestanding -fno-builtin -nostdlib -fno-stack-protector \
	-fno-pie -fno-pic -fno-common $(ARCH_CFLAGS) \
	$(ARCH_KERNEL_CFLAGS) $(ARCH_CONFIG_CPPFLAGS) -I $(ROOT)/include

all: kernel

kernel: $(BUILD)/arm64/kernel.elf
apps:
	@echo "ARM64 userspace build is not enabled yet (intentional stub stage)."

$(BUILD)/arm64/arch/arm64/stub.o: $(ROOT)/arch/arm64/stub.c $(CONFIG_MK)
	@mkdir -p $(dir $@)
	$(ARCH_CC) $(ARM64_CFLAGS) -c $< -o $@

$(BUILD)/arm64/arch/arm64/cpu.o: $(ROOT)/arch/arm64/cpu.c $(ROOT)/include/arch/cpu.h $(CONFIG_MK)
	@mkdir -p $(dir $@)
	$(ARCH_CC) $(ARM64_CFLAGS) -c $< -o $@

$(BUILD)/arm64/kernel.elf: $(BUILD)/arm64/arch/arm64/stub.o $(BUILD)/arm64/arch/arm64/cpu.o $(ROOT)/arch/arm64/linker.ld
	$(ARCH_LD) $(ARCH_LDFLAGS) -T $(ROOT)/arch/arm64/linker.ld -o $@ $(BUILD)/arm64/arch/arm64/stub.o $(BUILD)/arm64/arch/arm64/cpu.o
	@$(ARCH_READELF) -h $@ | grep -q 'AArch64' || { echo "error: output is not an AArch64 ELF" >&2; rm -f $@; exit 1; }
	@echo "Built $@ (AArch64 compile/link stub; not bootable)."

config-check:
	@echo "ARCH=$(ARCH)"
	@echo "CROSS_COMPILE=$(CROSS_COMPILE)"
	@echo "CC=$(ARCH_CC)"
	@echo "LD=$(ARCH_LD)"
	@echo "CFLAGS=$(ARM64_CFLAGS)"

help:
	@echo "ARM64 stage: make ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu-"
	@echo "Builds build/arm64/kernel.elf only; boot, MMU, HAL and userspace are not implemented."

clean:
	rm -rf $(BUILD)/arm64
