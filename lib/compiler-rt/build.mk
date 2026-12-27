# --- compiler-rt: the functions clang calls from compiled code -------------------
#
# What libgcc is for gcc: arithmetic the CPU has no instruction for (128 bit division,
# long double...), __builtin_cpu_supports and the start of every program (crtbegin.o:
# __dso_handle). From LLVM (unmodified, version in third_party/sources.cfg) and built here,
# so the build machine needs only clang itself: no gcc and no compiler-rt for musl. It is
# linked into each program that needs something of it: nothing for the disks.
# clang finds it in its "resource directory", so this makes one like its own:
#   $(RT_RESOURCES)/include          a link to the headers of the compiler (stddef.h...)
#   $(RT_RESOURCES)/lib/<target>/    libclang_rt.builtins.a, clang_rt.crt{begin,end}.o
RT_DIR := $(call third_party,compiler-rt)/compiler-rt/lib/builtins
RT_BUILD := $(BUILD)/compiler-rt
RT_RESOURCES := $(RT_BUILD)/resources
RT_LIBDIR := $(RT_RESOURCES)/lib/x86_64-unknown-linux-musl
RT_LIB := $(RT_LIBDIR)/libclang_rt.builtins.a
RT_STAMP := $(RT_BUILD)/installed
# The headers there now: another clang after an update of the system has others
CLANG_HEADERS := $(shell $(CC) --no-default-config -print-resource-dir)/include
LD_PATH := $(shell command -v $(LD))

# Left out: what is not for x86-64 or Linux, or clang never calls there (atomics are
# instructions, thread variables come from musl), and what needs a C library.
# Files of x86_64/ replace the generic ones of the same name, like in its CMakeLists.txt
RT_ARCH := $(addprefix x86_64/,floatdidf.c floatdisf.c floatdixf.c floatundidf.S floatundisf.S floatundixf.S) \
	cpu_model/x86.c i386/fp_mode.c
RT_SKIP := atomic% apple_versioning.c clear_cache.c crtbegin.c crtend.c emutls.c enable_execute_stack.c eprintf.c \
	os_version_check.c $(addsuffix .c,$(basename $(notdir $(RT_ARCH))))
RT_C := $(filter-out $(RT_SKIP),$(notdir $(wildcard $(RT_DIR)/*.c))) $(RT_ARCH)
RT_OBJ := $(patsubst %,$(RT_BUILD)/%.o,$(RT_C))
RT_CRT := $(RT_LIBDIR)/clang_rt.crtbegin.o $(RT_LIBDIR)/clang_rt.crtend.o
# Hidden: every program and library has its own copy
RT_CFLAGS := --target=$(ARCH_TRIPLE) $(ARCH_CFLAGS) $(OPT_CFLAGS) -std=c11 -ffreestanding -fno-builtin -nostdlibinc \
	-fPIC -fvisibility=hidden -DVISIBILITY_HIDDEN -DCOMPILER_RT_HAS_FLOAT16 -w

$(RT_OBJ): $(RT_BUILD)/%.o: $(RT_DIR)/% $(THIRD_PARTY_STAMP) lib/compiler-rt/build.mk
	$(call begin_step,Compiler library,Compiling $*)
	@mkdir -p $(dir $@)
	$(CCACHE) $(CLANG) $(RT_CFLAGS) -c $< -o $@
	$(end_step)

# musl runs the constructors of .init_array itself
$(RT_CRT): $(RT_LIBDIR)/clang_rt.%.o: $(RT_DIR)/%.c $(THIRD_PARTY_STAMP) lib/compiler-rt/build.mk
	@mkdir -p $(dir $@)
	$(CLANG) $(RT_CFLAGS) -DCRT_HAS_INITFINI_ARRAY -c $< -o $@

$(RT_LIB): $(RT_OBJ)
	$(call begin_step,Compiler library,Archiving $@)
	@mkdir -p $(dir $@)
	$(AR) rcs $@ $^
	$(end_step)

$(RT_RESOURCES)/include: FORCE
	@mkdir -p $(dir $@)
	@[ "$$(readlink $@)" = "$(CLANG_HEADERS)" ] || ln -sfn "$(CLANG_HEADERS)" $@

$(RT_STAMP): $(RT_LIB) $(RT_CRT) | $(RT_RESOURCES)/include
	touch $@
