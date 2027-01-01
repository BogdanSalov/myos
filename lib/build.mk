# The sources of other people's libraries: downloaded before the rules below look for
# their files, when external/ doesn't have the versions of third_party/sources.cfg
include lib/libcxx/compiler.mk
# Optional browser-engine dependencies; the native browser and curl use the always-built ports below.
BROWSER_LIBS := sqlite $(if $(CXX_FOUND),fast_float zmij simdutf)
BROWSER_ON := $(if $(filter browser-deps,$(MAKECMDGOALS))$(wildcard external/sqlite/built-*),$(BROWSER_LIBS))
# The native compiler is optional, like the browser ports. Once built, it is staged
# again on subsequent image/USB builds, including after make clean.
CLANG_ON := $(if $(CXX_FOUND),$(if $(filter clang,$(MAKECMDGOALS))$(wildcard external/clang/built-*),clang))
ifneq ($(filter clang,$(MAKECMDGOALS)),)
ifeq ($(CXX_FOUND),)
$(error Native Clang needs a host Clang >= $(CXX_MIN_CLANG) and libc++)
endif
endif
THIRD_PARTY_NAMES := vulkan-headers compiler-rt musl zlib libpng freetype mbedtls minimp3 $(if $(CXX_FOUND),llvm) \
	nghttp2 curl git bzip2 xz zstd libarchive brotli libjpeg-turbo libwebp libgd lexbor quickjs $(if $(CXX_FOUND),harfbuzz) $(BROWSER_ON) $(CLANG_ON)
THIRD_PARTY := $(shell sh tools/fetch.sh sources $(THIRD_PARTY_NAMES))
ifneq ($(words $(THIRD_PARTY)),$(words $(THIRD_PARTY_NAMES)))
$(error Libraries of third_party/sources.cfg are missing: the first build needs the network)
endif
# external/<name>/<version>-<checksum>
third_party = $(filter external/$(1)/%,$(THIRD_PARTY))
third_party_version = $(shell sh tools/fetch.sh version $(1))
# Changes with the versions, and then all programs are built again: the files
# of a release keep their old dates, so make can't see a new version by them. The browser
# libraries have their own stamp: `make browser-deps` is no reason to build the rest again
THIRD_PARTY_STAMP := $(BUILD)/third-party
BROWSER_STAMP := $(BUILD)/third-party-browser
CLANG_SOURCE_STAMP := $(BUILD)/third-party-clang
$(THIRD_PARTY_STAMP): VERSIONS = $(filter-out $(foreach n,$(BROWSER_LIBS) clang,$(call third_party,$(n))),$(THIRD_PARTY))
$(CLANG_SOURCE_STAMP): VERSIONS = $(call third_party,clang)
$(BROWSER_STAMP): VERSIONS = $(foreach n,$(BROWSER_LIBS),$(call third_party,$(n)))
$(THIRD_PARTY_STAMP) $(BROWSER_STAMP) $(CLANG_SOURCE_STAMP): FORCE
	@[ "$$(cat $@ 2>/dev/null)" = "$(VERSIONS)" ] || echo "$(VERSIONS)" > $@

# These first and in this order: later ones use the variables of the earlier ones
# (RT_STAMP, musl_shlib, ZLIB_STAMP, PNG_STAMP, FREETYPE_STAMP)
LIB_RULES_FIRST := lib/compiler-rt/build.mk lib/musl/build.mk lib/libz/build.mk lib/libpng/build.mk \
	lib/libfreetype/build.mk lib/libcxx/build.mk lib/libtls/build.mk
include $(LIB_RULES_FIRST) lib/ports.mk
BROWSER_OFF := $(filter-out $(BROWSER_ON),sqlite fast_float zmij simdutf)
include $(filter-out $(LIB_RULES_FIRST) $(BROWSER_OFF:%=lib/%/build.mk) $(if $(CXX_FOUND),,lib/harfbuzz/build.mk) $(if $(CLANG_ON),,lib/clang/build.mk),$(sort $(wildcard lib/*/build.mk)))
.PHONY: browser-deps
browser-deps: $(foreach n,$(BROWSER_ON) zstd brotli libjpeg-turbo libwebp libgd lexbor quickjs $(if $(CXX_FOUND),harfbuzz),$(call port_stamp,$(n)))

# Wait for every enabled port's headers and link files before exporting the native SDK.
ifneq ($(CLANG_ON),)
CLANG_SDK_DEPS := $(filter %-installed,$(ROOTFS_FILES)) $(MUSL_STAMP) $(ZLIB_STAMP) $(PNG_STAMP) \
	$(FREETYPE_STAMP) $(MBEDTLS_STAMP) $(RT_STAMP) $(CXX_STAMP)
CLANG_SDK_HEADERS := $(shell find lib/libmyos/compat lib/*/include kernel/include/shared -type f -o -type d)
CLANG_SDK_STAMP := $(BUILD)/musl/native-sdk
$(CLANG_SDK_STAMP): $(sort $(CLANG_SDK_DEPS)) $(CLANG_SDK_HEADERS) lib/clang/sdk.sh
	$(call begin_step,Ports,Installing the native development SDK)
	sh lib/clang/sdk.sh "$(MUSL_SYSROOT)" "$(RT_RESOURCES)" "$(ROOTFS)" "$(CLANG_SDK_STAMP).files"
	touch $@
	$(end_step)
ROOTFS_FILES += $(CLANG_SDK_STAMP)
.PHONY: clang
clang: $(CLANG_SDK_STAMP)
endif

# Objects of programs and libraries (lib/musl/build.mk)
# What makes the headers of musl (they are not there before the first build)
MUSL_OBJ_NEEDS := $(MUSL_CC) $(CONFIG_MK) $(THIRD_PARTY_STAMP) lib/musl/build.mk
$(MUSL_OBJ)/%.o: %.c $(MUSL_OBJ_NEEDS) $$(call command_changed,$$(MUSL_CC) $$(MUSL_CFLAGS))
	$(call begin_step,$(if $(filter lib/% third_party/% external/%,$<),Libraries,Programs),Compiling $<)
	$(call save_command,$(MUSL_CC) $(MUSL_CFLAGS))
	$(MUSL_CC) $(MUSL_CFLAGS) $(COLOR_CFLAGS) -c $< -o $@
	$(end_step)

$(MUSL_OBJ)/%.o: %.cpp $(MUSL_OBJ_NEEDS) $(CXX_HEADERS) $$(call command_changed,$$(MUSL_CXX) $$(MUSL_CXXFLAGS))
	$(call begin_step,$(if $(filter lib/%,$<),Libraries,Programs),Compiling $<)
	$(call save_command,$(MUSL_CXX) $(MUSL_CXXFLAGS))
	$(MUSL_CXX) $(MUSL_CXXFLAGS) $(COLOR_CFLAGS) -c $< -o $@
	$(end_step)

# Shared libraries for /system/libs: the libraries they need are prerequisites (.so),
# so they become DT_NEEDED by their SONAME
ROOTFS_FILES += $(MUSL_SHLIBS)
$(MUSL_SHLIBS): $(MUSL_CC)
	$(call begin_step,Libraries,Linking $@)
	@mkdir -p $(dir $@)
	$(MUSL_CC) -shared -s -Wl,-soname,$(notdir $@) -Wl,-z,defs -Wl,-rpath-link,$(ULIB) $(MUSL_LDFLAGS) -o $@ $(filter %.o,$^) $(call so_files,$^)
	$(end_step)

# The same objects for static programs; an archive is made only when one needs it
$(MUSL_ARCHIVES):
	$(call begin_step,Libraries,Archiving $@)
	@mkdir -p $(dir $@)
	@rm -f $@
	$(AR) rcs $@ $(filter %.o,$^)
	$(end_step)
