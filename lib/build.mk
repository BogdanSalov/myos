# The sources of other people's libraries: downloaded before the rules below look for
# their files, when external/ doesn't have the versions of third_party/sources.cfg
include lib/libcxx/compiler.mk
# Libraries for a browser engine (with zstd). No program of MyOS uses them yet, so like
# FFmpeg they are built only by `make browser-deps`; after that every image has them
BROWSER_LIBS := sqlite brotli libjpeg-turbo libwebp $(if $(CXX_FOUND),fast_float zmij simdutf)
BROWSER_ON := $(if $(filter browser-deps,$(MAKECMDGOALS))$(wildcard external/sqlite/built-*),$(BROWSER_LIBS))
THIRD_PARTY_NAMES := compiler-rt musl zlib libpng freetype mbedtls minimp3 $(if $(CXX_FOUND),llvm) \
	curl git bzip2 xz zstd libarchive $(BROWSER_ON)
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
$(THIRD_PARTY_STAMP): VERSIONS = $(filter-out $(BROWSER_LIBS:%=external/%/%),$(THIRD_PARTY))
$(BROWSER_STAMP): VERSIONS = $(filter $(BROWSER_LIBS:%=external/%/%),$(THIRD_PARTY))
$(THIRD_PARTY_STAMP) $(BROWSER_STAMP): FORCE
	@[ "$$(cat $@ 2>/dev/null)" = "$(VERSIONS)" ] || echo "$(VERSIONS)" > $@

# These first and in this order: later ones use the variables of the earlier ones
# (RT_STAMP, musl_shlib, ZLIB_STAMP, PNG_STAMP, FREETYPE_STAMP)
LIB_RULES_FIRST := lib/compiler-rt/build.mk lib/musl/build.mk lib/libz/build.mk lib/libpng/build.mk \
	lib/libfreetype/build.mk lib/libcxx/build.mk lib/libtls/build.mk
include $(LIB_RULES_FIRST) lib/ports.mk
BROWSER_OFF := $(filter-out $(BROWSER_ON),sqlite brotli libjpeg-turbo libwebp fast_float zmij simdutf)
include $(filter-out $(LIB_RULES_FIRST) $(BROWSER_OFF:%=lib/%/build.mk),$(sort $(wildcard lib/*/build.mk)))
.PHONY: browser-deps
browser-deps: $(foreach n,$(BROWSER_ON) zstd,$(call port_stamp,$(n)))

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
