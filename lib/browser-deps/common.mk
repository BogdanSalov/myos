# Shared integration for upstream libraries. Keep each install independent:
# every upstream build uses a private staging tree, then publishes to the SDK
# and the disk only after ELF validation. Headers/archives never go on the disk.
BROWSER_DEPS_JOBS ?= $(shell nproc 2>/dev/null || echo 2)
BROWSER_DEPS_MAKE := $(MAKE)
BROWSER_DEPS_STAMPS :=
# name, runtime SONAMEs, headers, SDK library/metadata files, C++ flag, other SDK prerequisites
define browser_dependency
$(1)_STAMP := $(BUILD)/musl/$(1)-installed
$(1)_RUNTIME := $(addprefix $(ULIB)/,$(2))
$(1)_LICENSE := $(ROOTFS)/system/licenses/$(1).txt
$(1)_SDK_FILES := $(addprefix $(MUSL_SYSROOT)/usr/include/,$(3)) $(addprefix $(MUSL_SYSROOT)/usr/,$(foreach file,$(4),$(if $(filter lib/%,$(file)),$(file),lib/$(file))))
$(1)_SDK_MISSING := $$(filter-out $$(wildcard $$($(1)_SDK_FILES)),$$($(1)_SDK_FILES))
BROWSER_DEPS_STAMPS += $$($(1)_STAMP)
ROOTFS_FILES += $$($(1)_STAMP) $$($(1)_RUNTIME) $$($(1)_LICENSE)
$$($(1)_STAMP) $$($(1)_RUNTIME) $$($(1)_LICENSE) &: $(MUSL_CC) $(MUSL_STAMP) $(if $(5),$(CXX_STAMP)) $(6) \
		$(THIRD_PARTY_STAMP) $(CONFIG_MK) lib/browser-deps/common.mk lib/$(1)/build.mk tools/browser-dependency.sh \
		$$(if $$($(1)_SDK_MISSING),FORCE)
	$$(call begin_step,Browser libraries,Building $(1))
	env -u MAKEFLAGS -u MFLAGS -u MAKELEVEL -u MAKEOVERRIDES \
		PORT_NAME="$(1)" PORT_VERSION="$(call third_party_version,$(1))" \
		PORT_SRC="$(abspath $(call third_party,$(1)))" PORT_WORK="$(abspath $(BUILD)/browser-deps/$(1))" \
		PORT_SONAMES="$(2)" PORT_HEADERS="$(3)" \
		MUSL_SYSROOT="$(abspath $(MUSL_SYSROOT))" MUSL_CC="$(abspath $(MUSL_CC))" MUSL_CXX="$(abspath $(MUSL_CXX))" \
		MUSL_LIBDIR="$(MUSL_LIBDIR)" ROOTFS="$(abspath $(ROOTFS))" \
		ARCH="$(ARCH)" AR="$(AR)" READELF="$(ARCH_READELF)" \
		PORT_CFLAGS="$(OPT_CFLAGS) $(ARCH_CFLAGS) $(EXTRA_CFLAGS)" \
		PORT_JOBS="$(BROWSER_DEPS_JOBS)" MAKE="$(BROWSER_DEPS_MAKE)" sh tools/browser-dependency.sh
	touch $$($(1)_STAMP)
	$$(end_step)
endef
