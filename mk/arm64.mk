# Minimal bootable ARM64 build stage.
#
# This is intentionally separate from the x86_64 kernel build. It produces a
# freestanding AArch64 ELF with an EL2->EL1 entry, private stack, BSS setup and
# PL011 UART output for QEMU's virt machine.
#
#   make ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu-
#   make ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- qemu

.PHONY: all kernel qemu apps clean config-check help
.DEFAULT_GOAL := all

ARM64_CFLAGS := -Wall -Wextra -Werror -std=gnu99 -g -O2 \
	-ffreestanding -fno-builtin -nostdlib -fno-stack-protector \
	-fno-pie -fno-pic -fno-common -mgeneral-regs-only \
	$(ARCH_CFLAGS) $(ARCH_KERNEL_CFLAGS) $(ARCH_CONFIG_CPPFLAGS) -I $(ROOT)/include

QEMU_ARM64 ?= qemu-system-aarch64
QEMU_ARM64_MACHINE ?= virt,gic-version=3
QEMU_ARM64_CPU ?= cortex-a53
QEMU_ARM64_MEMORY ?= 2G

all: kernel
kernel: $(BUILD)/arm64/kernel.elf

apps:
	@echo "ARM64 userspace build is not enabled yet."

$(BUILD)/arm64/arch/arm64/boot.o: $(ROOT)/arch/arm64/boot.S $(CONFIG_MK)
	@mkdir -p $(dir $@)
	$(ARCH_CC) $(ARM64_CFLAGS) -c $< -o $@

$(BUILD)/arm64/arch/arm64/kernel.o: $(ROOT)/arch/arm64/kernel.c $(CONFIG_MK)
	@mkdir -p $(dir $@)
	$(ARCH_CC) $(ARM64_CFLAGS) -c $< -o $@

$(BUILD)/arm64/arch/arm64/vectors.o: $(ROOT)/arch/arm64/vectors.S $(CONFIG_MK)
	@mkdir -p $(dir $@)
	$(ARCH_CC) $(ARM64_CFLAGS) -c $< -o $@

$(BUILD)/arm64/arch/arm64/exceptions.o: $(ROOT)/arch/arm64/exceptions.c $(ROOT)/include/arch/arm64/exception.h $(CONFIG_MK)
	@mkdir -p $(dir $@)
	$(ARCH_CC) $(ARM64_CFLAGS) -c $< -o $@

$(BUILD)/arm64/arch/arm64/cpu.o: $(ROOT)/arch/arm64/cpu.c $(ROOT)/include/arch/cpu.h $(CONFIG_MK)
	@mkdir -p $(dir $@)
	$(ARCH_CC) $(ARM64_CFLAGS) -c $< -o $@

$(BUILD)/arm64/kernel.elf: $(BUILD)/arm64/arch/arm64/boot.o $(BUILD)/arm64/arch/arm64/kernel.o $(BUILD)/arm64/arch/arm64/cpu.o $(BUILD)/arm64/arch/arm64/vectors.o $(BUILD)/arm64/arch/arm64/exceptions.o $(ROOT)/arch/arm64/linker.ld
	@mkdir -p $(dir $@)
	$(ARCH_LD) $(ARCH_LDFLAGS) -T $(ROOT)/arch/arm64/linker.ld -o $@ $(filter %.o,$^)
	@$(ARCH_READELF) -h $@ | grep -q 'AArch64' || { echo "error: output is not an AArch64 ELF" >&2; rm -f $@; exit 1; }
	@$(ARCH_READELF) -h $@ | grep -q '0x40200000' || { echo "error: unexpected ARM64 entry point" >&2; rm -f $@; exit 1; }
	@echo "Built bootable-stage ELF: $@ (QEMU virt, PL011, EL1; MMU still off)."

qemu: $(BUILD)/arm64/kernel.elf
	$(QEMU_ARM64) -machine $(QEMU_ARM64_MACHINE) -cpu $(QEMU_ARM64_CPU) \
		-m $(QEMU_ARM64_MEMORY) -smp 1 -display none -serial stdio -monitor none \
		-no-reboot -device loader,file=$(BUILD)/arm64/kernel.elf,cpu-num=0

config-check:
	@echo "ARCH=$(ARCH)"
	@echo "CROSS_COMPILE=$(CROSS_COMPILE)"
	@echo "CC=$(ARCH_CC)"
	@echo "LD=$(ARCH_LD)"
	@echo "CFLAGS=$(ARM64_CFLAGS)"
	@echo "QEMU=$(QEMU_ARM64) MACHINE=$(QEMU_ARM64_MACHINE) CPU=$(QEMU_ARM64_CPU)"

help:
	@echo "ARM64: make ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu-"
	@echo "Run:   make ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- qemu"
	@echo "Boots the standalone ARM64 bring-up kernel on QEMU virt."

clean:
	rm -rf $(BUILD)/arm64
