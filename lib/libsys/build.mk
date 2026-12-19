# libsys (lib/libsys/): kernel objects behind handles with MX_* types and status codes.
# Needs no C library (own system call stubs, no errno), position independent: the
# one archive links into the in-tree programs and into musl ones (static, static-pie,
# dynamic PIE). abi-check.o compares its constants with the kernel's headers
LIBSYS := $(BUILD)/libsys/libsys.a
LIBSYS_C := $(wildcard lib/libsys/src/*.c)
LIBSYS_OBJ := $(patsubst lib/libsys/src/%.c,$(BUILD)/libsys/%.o,$(LIBSYS_C))
LIBSYS_CFLAGS := -std=gnu99 -O2 -g -Wall -Wextra -Werror $(ARCH_CFLAGS) $(ARCH_CONFIG_CPPFLAGS) $(EXTRA_CFLAGS) -ffreestanding -fno-builtin \
	-fno-tree-loop-distribute-patterns -fPIE -fno-stack-protector -fno-common \
	-fno-asynchronous-unwind-tables -MMD -MP -I lib/libsys/include

$(BUILD)/libsys/%.o: lib/libsys/src/%.c
	@mkdir -p $(dir $@)
	$(CC) $(LIBSYS_CFLAGS) -c $< -o $@
$(BUILD)/libsys/abi-check.o: lib/libsys/abi-check.c
	@mkdir -p $(dir $@)
	$(CC) $(USER_CFLAGS) -c $< -o $@

$(LIBSYS): $(LIBSYS_OBJ) $(BUILD)/libsys/abi-check.o
	@rm -f $@
	$(AR) rcs $@ $(LIBSYS_OBJ)
# The same for dynamic musl programs: /system/libs/libsys.so
$(eval $(call musl_shlib,sys,$(LIBSYS_C)))
