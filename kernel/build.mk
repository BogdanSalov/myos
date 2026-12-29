KERNEL_C := $(wildcard kernel/*.c kernel/arch/$(ARCH)/*.c \
	kernel/drivers/*.c kernel/drivers/*/*.c kernel/drivers/acpi/aml/*.c kernel/drivers/video/amd/*/*.c kernel/fs/*.c kernel/fs/*/*.c kernel/lib/*.c \
	kernel/mm/*.c kernel/net/*.c kernel/net/*/*.c kernel/proc/*.c)
# Select a single implementation of mm/kheap.h at link time. Keep alternate
# implementations in subdirectories so the generic mm/*.c glob skips them.
DEFAULT_HEAP_SRC := kernel/mm/kheap.c kernel/mm/heap.c kernel/mm/heap_blocks.c
KHEAP_SRC ?= $(DEFAULT_HEAP_SRC)
KERNEL_C := $(filter-out $(DEFAULT_HEAP_SRC),$(KERNEL_C)) $(KHEAP_SRC)
include platforms/$(PLATFORM)/kernel.mk
KERNEL_OBJ := $(patsubst %.c,$(BUILD)/%.o,$(KERNEL_C)) $(PLATFORM_KERNEL_OBJ)
# AMD private headers are shared only by its subsystem objects.
$(filter $(BUILD)/kernel/drivers/video/amd/%,$(KERNEL_OBJ)): KERNEL_CFLAGS += -Ikernel/drivers/video/amd
export KERNEL_BIN := $(BUILD)/kernel/kernel.bin
KERNEL_LD := kernel/arch/$(ARCH)/linker.ld

# Two links: the second one adds the symbol table of the first (names in panic backtraces).
# The table is read-only data after the code: the functions keep their addresses
$(KERNEL_BIN): $(KERNEL_OBJ) $(KERNEL_LD) kernel/tools/gen-ksyms.sh
	$(call begin_step,Kernel,Linking $@)
	@mkdir -p $(BUILD)/kernel/ksyms
	NM=$(NM) sh kernel/tools/gen-ksyms.sh /dev/null > $(BUILD)/kernel/ksyms/ksyms0.c
	$(CLANG) $(KERNEL_CFLAGS) -c $(BUILD)/kernel/ksyms/ksyms0.c -o $(BUILD)/kernel/ksyms/ksyms0.o
	$(LD) $(LDFLAGS) -T $(KERNEL_LD) -o $(BUILD)/kernel/ksyms/kernel0.bin $(KERNEL_OBJ) $(BUILD)/kernel/ksyms/ksyms0.o
	NM=$(NM) sh kernel/tools/gen-ksyms.sh $(BUILD)/kernel/ksyms/kernel0.bin > $(BUILD)/kernel/ksyms/ksyms.c
	$(CLANG) $(KERNEL_CFLAGS) -c $(BUILD)/kernel/ksyms/ksyms.c -o $(BUILD)/kernel/ksyms/ksyms.o
	$(LD) $(LDFLAGS) -T $(KERNEL_LD) -o $@ $(KERNEL_OBJ) $(BUILD)/kernel/ksyms/ksyms.o
	@$(NM) -n $(BUILD)/kernel/ksyms/kernel0.bin | grep -i ' t ' > $(BUILD)/kernel/ksyms/a.txt; \
	 $(NM) -n $@ | grep -i ' t ' > $(BUILD)/kernel/ksyms/b.txt; \
	 cmp -s $(BUILD)/kernel/ksyms/a.txt $(BUILD)/kernel/ksyms/b.txt || { echo "kernel symbols moved between the two links"; rm -f $@; exit 1; }
	$(end_step)

KERNEL_CC = $(CLANG) $(KERNEL_CFLAGS)
$(BUILD)/kernel/%.o: kernel/%.c $$(call command_changed,$$(KERNEL_CC))
	$(call begin_step,Kernel,Compiling $<)
	$(call save_command,$(KERNEL_CC))
	$(CCACHE) $(KERNEL_CC) $(COLOR_CFLAGS) -c $< -o $@
	$(end_step)
