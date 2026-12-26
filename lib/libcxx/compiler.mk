# CXX_FOUND is set when clang is new enough for the libc++ of third_party/sources.cfg
# (LLVM supports only recent ones: libcxx/include/__configuration/compiler.h). Included
# before the libraries are downloaded: without it LLVM's libc++ is not needed.
# Another clang: tools/configure.sh --llvm
CXX_MIN_CLANG := 21
CLANG_VERSION := $(firstword $(subst ., ,$(shell $(CC) -dumpversion 2>/dev/null)))
CXX_FOUND := $(shell test "$(CLANG_VERSION)" -ge $(CXX_MIN_CLANG) 2>/dev/null && echo yes)
ifeq ($(CXX_FOUND),)
$(if $(filter 1,$(BUILD_PROGRESS)),,$(warning C++ is left out (libc++ and the programs that need it): $(CC) is version $(CLANG_VERSION), clang $(CXX_MIN_CLANG) or newer is needed (another one: sh tools/configure.sh --llvm -$(CXX_MIN_CLANG))))
endif
