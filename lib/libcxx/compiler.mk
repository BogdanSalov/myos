# The C++ compiler of the programs: CXX_FOUND is set when there is one that libc++ of
# third_party/sources.cfg can be built with (LLVM supports only recent ones: see
# libcxx/include/__configuration/compiler.h). Included before the libraries are
# downloaded: without a compiler LLVM's sources are not needed. Another one:
# make CXX=g++-15
CXX_MIN_GCC := 15
ifneq ($(filter default undefined,$(origin CXX)),)
CXX := $(CROSS_COMPILE)g++
endif
# clang says it is gcc 4 and doesn't know -specs
CXX_GCC := $(filter-out __GNUC__,$(shell echo __GNUC__ | $(CXX) -E -P -x c++ - 2>/dev/null))
CXX_FOUND := $(shell test "$(CXX_GCC)" -ge $(CXX_MIN_GCC) 2>/dev/null && echo yes)
ifeq ($(CXX_FOUND),)
$(if $(filter 1,$(BUILD_PROGRESS)),,$(warning C++ is left out (libc++ and the programs that need it): $(CXX) is $(if $(CXX_GCC),GCC $(CXX_GCC),not there or not GCC), GCC $(CXX_MIN_GCC) or newer is needed (Fedora: dnf install gcc-c++; another one: make CXX=...)))
endif
