# --- libc++: the C++ library of the programs -----------------------------------
#
# From LLVM (unmodified, version in third_party/sources.cfg), built with the GCC of
# compiler.mk for musl. On the disks, under the names other people's programs ask for:
#   /system/libs/libc++.so.1      the standard library
#   /system/libs/libc++abi.so.1   the runtime of the language: exceptions, RTTI, new
#   /system/libs/libunwind.so.1   walks the stack for exceptions
# The headers, the static libraries and the link names are in musl's sysroot, so
# $(MUSL_CXX) works alone, like $(MUSL_CC) for C (-static, -static-pie, -shared too).
# The rules here do what LLVM's CMake files would: the lists of sources and the
# definitions come from libcxx/src/CMakeLists.txt and its neighbours; compare them when
# the version changes
CXX_SPECS := $(MUSL_BUILD)/musl-g++.specs
CXX_HEADERS := $(MUSL_BUILD)/libcxx-headers
CXX_STAMP := $(MUSL_BUILD)/libcxx-installed
# -nostdlib++: g++ would add its own libstdc++; the specs add libc++
MUSL_CXX := $(CXX) -specs $(CXX_SPECS) -nostdlib++
# gcc warns about impossible sizes in std::string and containers that it has inlined
MUSL_CXXFLAGS = $(patsubst -std=%,-std=gnu++23,$(MUSL_CFLAGS)) -Wno-alloc-size-larger-than

ifneq ($(CXX_FOUND),)
LLVM_DIR := $(call third_party,llvm)
CXX_OBJ := $(BUILD)/libcxx
CXX_SYSROOT := $(MUSL_SYSROOT)/usr
CXX_INCLUDE := $(CXX_SYSROOT)/include/c++/v1

# The configuration of libc++ (CMake makes __config_site of these); the ones not named
# here are 0 or undefined. 2 = the mode without the extra checks and its default action,
# LLVM's defaults
CXX_CONFIG := ABI_VERSION=1 ABI_NAMESPACE=__1 HAS_THREADS=1 HAS_THREAD_API_PTHREAD=1 \
	HAS_MONOTONIC_CLOCK=1 HAS_MUSL_LIBC=1 HAS_FILESYSTEM=1 HAS_RANDOM_DEVICE=1 \
	HAS_LOCALIZATION=1 HAS_UNICODE=1 HAS_WIDE_CHARACTERS=1 PSTL_BACKEND_STD_THREAD= \
	HARDENING_MODE_DEFAULT=2 ASSERTION_SEMANTIC_DEFAULT=2

# gcc can't leave single functions out of the classes that libc++.so has ready, so the
# headers force it to inline almost every function instead: a file with one std::format
# took a minute to compile (3 s without that). Nothing of std::format is in libc++.so,
# so in the installed copy its functions are ordinary ones: hidden, with libc++'s tag
CXX_FORMAT_MACRO := _LIBCPP_HIDE_FROM_ABI_FORMAT
define CXX_FORMAT_CONFIG

// MyOS (lib/libcxx/build.mk): _LIBCPP_HIDE_FROM_ABI without always_inline
#define $(CXX_FORMAT_MACRO) _LIBCPP_HIDDEN __attribute__((__abi_tag__(_LIBCPP_TOSTRING(_LIBCPP_ODR_SIGNATURE))))
endef
export CXX_FORMAT_CONFIG

# After MUSL_STAMP: a rebuild of musl makes the sysroot anew
$(CXX_HEADERS): $(MUSL_STAMP) $(THIRD_PARTY_STAMP) lib/libcxx/build.mk
	$(call begin_step,C++ library,Installing the headers of libc++)
	rm -rf $(CXX_INCLUDE)
	mkdir -p $(CXX_INCLUDE)
	cp -R $(LLVM_DIR)/libcxx/include/. $(LLVM_DIR)/libcxxabi/include/*.h $(CXX_INCLUDE)/
	cp $(LLVM_DIR)/libcxx/vendor/llvm/default_assertion_handler.in $(CXX_INCLUDE)/__assertion_handler
	awk -v config="$(CXX_CONFIG)" ' \
		BEGIN { n = split(config, c, " "); for(i = 1; i <= n; i++) { split(c[i], v, "="); value["_LIBCPP_" v[1]] = v[2] } } \
		/^#cmakedefine01/ { print "#define", $$2, ($$2 in value) ? value[$$2] : 0; seen[$$2]; next } \
		/^#cmakedefine/ { if($$2 in value) print "#define", $$2, value[$$2]; seen[$$2]; next } \
		/^@/ { next } \
		{ print } \
		END { for(name in value) if(!(name in seen)) { print "libc++: no setting " name > "/dev/stderr"; exit 1 } }' \
		$(LLVM_DIR)/libcxx/include/__config_site.in > $(CXX_INCLUDE)/__config_site
	echo "$$CXX_FORMAT_CONFIG" >> $(CXX_INCLUDE)/__config_site
	sed -i 's/\b_LIBCPP_HIDE_FROM_ABI\b/$(CXX_FORMAT_MACRO)/' $(CXX_INCLUDE)/__format/*.h $(CXX_INCLUDE)/format
	grep -q '$(CXX_FORMAT_MACRO) ' $(CXX_INCLUDE)/__format/format_functions.h && \
		! grep -rq '_LIBCPP_EXTERN_TEMPLATE\|extern template' $(CXX_INCLUDE)/__format || \
		{ echo "libc++: std::format is not like lib/libcxx/build.mk expects"; exit 1; }
	cp $(LLVM_DIR)/libunwind/include/*.h $(CXX_SYSROOT)/include/
	touch $@
	$(end_step)

$(CXX_SPECS): tools/musl-specs.sh $(MUSL_STAMP) FORCE
	@{ sh tools/musl-specs.sh "$(abspath $(CXX_SYSROOT))" $(MUSL_LDSO) c++; } > $@.tmp
	@if cmp -s $@.tmp $@; then rm $@.tmp; else mv $@.tmp $@; fi

# Sources. Left out: the time zone database (experimental) and libc++'s own operator
# new, which libc++abi has
llvm_sources = $(patsubst $(LLVM_DIR)/%,%,$(wildcard $(addprefix $(LLVM_DIR)/$(1)/src/,$(2))))
CXX_C++ := $(filter-out libcxx/src/new.cpp,$(call llvm_sources,libcxx,*.cpp filesystem/*.cpp ryu/*.cpp))
CXX_ABI := $(filter-out %/cxa_noexception.cpp,$(call llvm_sources,libcxxabi,*.cpp))
CXX_UNWIND := $(addprefix libunwind/src/,libunwind.cpp UnwindLevel1.c UnwindLevel1-gcc-ext.c \
	UnwindRegistersRestore.S UnwindRegistersSave.S)
cxx_objects = $(patsubst %,$(CXX_OBJ)/%.o,$(1))

# Only what the headers mark as public is exported. -w: warnings of the sources of
# others say nothing here
CXX_LIB_FLAGS := -O2 -fPIC -fvisibility=hidden -DNDEBUG -D_GNU_SOURCE -w -MMD -MP $(ARCH_CFLAGS)
$(CXX_OBJ)/libcxx/%: CXX_PART_FLAGS := -std=c++26 -fvisibility-inlines-hidden \
	-D_LIBCPP_BUILDING_LIBRARY -D_LIBCPP_REMOVE_TRANSITIVE_INCLUDES -DLIBCXX_BUILDING_LIBCXXABI \
	-DLIBC_NAMESPACE=__llvm_libc_common_utils -I$(LLVM_DIR)/libcxx/src -I$(LLVM_DIR)/libc -Ilib/libcxx/compat
$(CXX_OBJ)/libcxxabi/%: CXX_PART_FLAGS := -std=c++26 -fvisibility-inlines-hidden \
	-D_LIBCPP_BUILDING_LIBRARY -D_LIBCXXABI_BUILDING_LIBRARY -I$(LLVM_DIR)/libcxx/src
$(CXX_OBJ)/libunwind/%: CXX_PART_FLAGS := -funwind-tables -D_LIBUNWIND_IS_NATIVE_ONLY -I$(LLVM_DIR)/libunwind/include
$(CXX_OBJ)/libunwind/src/libunwind.cpp.o: CXX_PART_FLAGS += -std=c++17 -fno-exceptions -fno-rtti
$(CXX_OBJ)/libunwind/src/%.c.o: CXX_PART_FLAGS += -std=gnu99 -fexceptions

# Not after BUILD_RULES: a change of any other library's rules would build all of it again
$(CXX_OBJ)/%.cpp.o: $(LLVM_DIR)/%.cpp $(CXX_HEADERS) $(CXX_SPECS) $(CONFIG_MK)
	$(call begin_step,C++ library,Compiling $*.cpp)
	@mkdir -p $(dir $@)
	$(MUSL_CXX) $(CXX_LIB_FLAGS) $(CXX_PART_FLAGS) -c $< -o $@
	$(end_step)
$(call cxx_objects,$(filter %.c %.S,$(CXX_UNWIND))): $(CXX_OBJ)/%.o: $(LLVM_DIR)/% $(CXX_HEADERS) $(MUSL_SPECS) $(CONFIG_MK)
	$(call begin_step,C++ library,Compiling $*)
	@mkdir -p $(dir $@)
	$(MUSL_CC) $(CXX_LIB_FLAGS) $(CXX_PART_FLAGS) -c $< -o $@
	$(end_step)

# $(call cxx_library,name,sources,libraries): lib<name>.so.1 for the disks, lib<name>.a
define cxx_library
CXX_SHLIBS += $(ULIB)/lib$(1).so.1
$(ULIB)/lib$(1).so.1: $(call cxx_objects,$(2)) $(3:%=$(ULIB)/lib%.so.1)
CXX_ARCHIVES += $(CXX_OBJ)/lib$(1).a
$(CXX_OBJ)/lib$(1).a: $(call cxx_objects,$(2))
endef
CXX_SHLIBS :=
CXX_ARCHIVES :=
$(eval $(call cxx_library,unwind,$(CXX_UNWIND),))
$(eval $(call cxx_library,c++abi,$(CXX_ABI),unwind))
$(eval $(call cxx_library,c++,$(CXX_C++),c++abi unwind))

# -nodefaultlibs: the specs would add the libraries that are made here
$(CXX_SHLIBS):
	$(call begin_step,C++ library,Linking $@)
	@mkdir -p $(dir $@)
	$(MUSL_CXX) -shared -s -nodefaultlibs -Wl,-soname,$(notdir $@) -Wl,-z,defs -o $@ $(filter %.o,$^) $(filter %.so.1,$^) -lc -lgcc
	$(end_step)
$(CXX_ARCHIVES):
	$(call begin_step,C++ library,Archiving $@)
	@rm -f $@
	$(AR) rcs $@ $^
	$(end_step)
ROOTFS_FILES += $(CXX_SHLIBS)

$(CXX_STAMP): $(CXX_SHLIBS) $(CXX_ARCHIVES)
	cp $^ $(CXX_SYSROOT)/lib/
	for name in unwind c++abi c++; do ln -sf lib$$name.so.1 $(CXX_SYSROOT)/lib/lib$$name.so; done
	touch $@
ROOTFS_FILES += $(CXX_STAMP)

-include $(shell find $(CXX_OBJ) -name '*.d' 2>/dev/null)
endif
