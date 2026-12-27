KERNEL_C += $(wildcard kernel/arch/x86_64/boot/*.c)
KERNEL_ASM := $(wildcard kernel/arch/x86_64/boot/*.asm kernel/arch/$(ARCH)/*.asm)
PLATFORM_KERNEL_OBJ := $(patsubst %.asm,$(BUILD)/%.asm.o,$(KERNEL_ASM))

$(BUILD)/kernel/%.asm.o: kernel/%.asm $$(call command_changed,$$(AS) $$(ASFLAGS))
	$(call begin_step,Kernel,Assembling $<)
	$(call save_command,$(AS) $(ASFLAGS))
	$(AS) $(ASFLAGS) $< -o $@
	$(end_step)
