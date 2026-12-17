KERNEL_C := $(wildcard kernel/*.c kernel/arch/$(ARCH)/*.c \
	kernel/drivers/*.c kernel/drivers/*/*.c kernel/fs/*.c kernel/lib/*.c \
	kernel/mm/*.c kernel/net/*.c kernel/net/*/*.c kernel/proc/*.c)
include platforms/$(PLATFORM)/kernel.mk
KERNEL_OBJ := $(patsubst %.c,$(BUILD)/%.o,$(KERNEL_C)) $(PLATFORM_KERNEL_OBJ)
KERNEL_LD := kernel/arch/$(ARCH)/linker.ld

# Two links: the second one adds the symbol table of the first (names in panic backtraces).
# The table is read-only data after the code: the functions keep their addresses
kernel.bin: $(KERNEL_OBJ) $(KERNEL_LD) kernel/tools/gen-ksyms.sh
	@mkdir -p $(BUILD)/ksyms
	NM=$(NM) sh kernel/tools/gen-ksyms.sh /dev/null > $(BUILD)/ksyms/ksyms0.c
	$(CC) $(KERNEL_CFLAGS) -c $(BUILD)/ksyms/ksyms0.c -o $(BUILD)/ksyms/ksyms0.o
	$(LD) $(LDFLAGS) -T $(KERNEL_LD) -o $(BUILD)/ksyms/kernel0.bin $(KERNEL_OBJ) $(BUILD)/ksyms/ksyms0.o
	NM=$(NM) sh kernel/tools/gen-ksyms.sh $(BUILD)/ksyms/kernel0.bin > $(BUILD)/ksyms/ksyms.c
	$(CC) $(KERNEL_CFLAGS) -c $(BUILD)/ksyms/ksyms.c -o $(BUILD)/ksyms/ksyms.o
	$(LD) $(LDFLAGS) -T $(KERNEL_LD) -o $@ $(KERNEL_OBJ) $(BUILD)/ksyms/ksyms.o
	@$(NM) -n $(BUILD)/ksyms/kernel0.bin | grep -i ' t ' > $(BUILD)/ksyms/a.txt; \
	 $(NM) -n $@ | grep -i ' t ' > $(BUILD)/ksyms/b.txt; \
	 cmp -s $(BUILD)/ksyms/a.txt $(BUILD)/ksyms/b.txt || { echo "kernel symbols moved between the two links"; rm -f $@; exit 1; }

$(BUILD)/kernel/%.o: kernel/%.c
	@mkdir -p $(dir $@)
	$(CC) $(KERNEL_CFLAGS) -c $< -o $@
