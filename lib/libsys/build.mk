# libsys (lib/libsys/): kernel objects behind handles with MX_* types and status codes.
# Needs no C library (own system call stubs, no errno), so it is compiled without one;
# the same objects make libsys.so and libsys.a (static programs). abi-check.o compares
# its constants with the kernel's headers
LIBSYS := $(MUSL_ARLIB)/libsys.a
LIBSYS_C := $(wildcard lib/libsys/src/*.c)
LIBSYS_OBJ := $(patsubst lib/libsys/src/%.c,$(BUILD)/libsys/%.o,$(LIBSYS_C))
LIBSYS_CHECK := $(MUSL_OBJ)/lib/libsys/abi-check.o
LIBSYS_CFLAGS := --target=$(ARCH_TRIPLE) -std=gnu99 $(OPT_CFLAGS) -Wall -Wextra -Werror $(ARCH_CFLAGS) $(ARCH_CONFIG_CPPFLAGS) $(EXTRA_CFLAGS) -ffreestanding -fno-builtin -nostdlibinc \
	-fPIC -fno-stack-protector -fno-common \
	-fno-asynchronous-unwind-tables -MD -MP -I lib/libsys/include -idirafter kernel/include/shared

LIBSYS_CC = $(CLANG) $(LIBSYS_CFLAGS)
$(BUILD)/libsys/%.o: lib/libsys/src/%.c $$(call command_changed,$$(LIBSYS_CC))
	$(call begin_step,Libraries,Compiling $<)
	$(call save_command,$(LIBSYS_CC))
	$(CCACHE) $(LIBSYS_CC) $(COLOR_CFLAGS) -c $< -o $@
	$(end_step)

$(LIBSYS): $(LIBSYS_OBJ) | $(LIBSYS_CHECK)
MUSL_ARCHIVES += $(LIBSYS)
$(ULIB)/libsys.so: $(LIBSYS_OBJ) | $(LIBSYS_CHECK)
MUSL_SHLIBS += $(ULIB)/libsys.so
