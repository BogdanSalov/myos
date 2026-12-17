KERNEL_C += $(wildcard kernel/arch/x86_64/boot/*.c)
KERNEL_ASM := $(wildcard kernel/arch/x86_64/boot/*.asm kernel/arch/$(ARCH)/*.asm)
PLATFORM_KERNEL_OBJ := $(patsubst %.asm,$(BUILD)/%.asm.o,$(KERNEL_ASM))

$(BUILD)/kernel/%.asm.o: kernel/%.asm
	@mkdir -p $(dir $@)
	$(AS) $(ASFLAGS) $< -o $@
