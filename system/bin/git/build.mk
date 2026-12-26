# Upstream Git, cross-built by its own Makefile using the native MyOS SDK.
GIT_SRC := $(call third_party,git)
GIT_VERSION := $(call third_party_version,git)
GIT_SOURCE_COMMIT := $(word 3,$(shell sh tools/fetch.sh key git))
GIT_WORK := $(BUILD)/git
GIT_STAMP := $(GIT_WORK)/installed
GIT_BIN := $(BIN)/system/bin/git/git
GIT_HELPERS := $(ROOTFS)/system/bin/git
GIT_LICENSE := $(ROOTFS)/system/licenses/git.txt
GIT_JOBS ?= $(shell nproc 2>/dev/null || echo 2)
# Do not run the build script during progress.sh's make -n.
GIT_MAKE := $(MAKE)
GIT_FILES := $(GIT_BIN) $(GIT_HELPERS)/git-remote-http $(GIT_HELPERS)/git-remote-https \
	$(GIT_HELPERS)/git-sh-setup $(GIT_HELPERS)/templates/description $(GIT_LICENSE)
GIT_EXTRA_BINS := $(addprefix $(GIT_HELPERS)/,scalar git-shell git-upload-pack git-upload-archive git-receive-pack)
OPTIONAL_APPS += $(GIT_BIN)
ROOTFS_FILES += $(GIT_STAMP) $(filter-out $(GIT_BIN),$(GIT_FILES)) $(GIT_EXTRA_BINS)

$(GIT_STAMP) $(GIT_FILES) $(GIT_EXTRA_BINS) &: $(MUSL_CC) $(MUSL_STAMP) $(CURL_STAMP) $(ZLIB_STAMP) \
		$(THIRD_PARTY_STAMP) $(CONFIG_MK) system/bin/git/build.mk tools/git.sh
	$(call begin_step,git,Building native Git)
	env -u MAKEFLAGS -u MFLAGS -u MAKELEVEL -u MAKEOVERRIDES \
		GIT_SRC="$(abspath $(GIT_SRC))" GIT_WORK="$(abspath $(GIT_WORK))" \
		GIT_VERSION="$(GIT_VERSION)" GIT_SOURCE_COMMIT="$(GIT_SOURCE_COMMIT)" GIT_BIN="$(abspath $(GIT_BIN))" \
		ROOTFS="$(abspath $(ROOTFS))" MUSL_SYSROOT="$(abspath $(MUSL_SYSROOT))" \
		MUSL_CC="$(abspath $(MUSL_CC))" MUSL_LDSO="$(MUSL_LDSO)" \
		MUSL_LIBDIR="$(MUSL_LIBDIR)" READELF="$(ARCH_READELF)" \
		AR="$(AR)" CFLAGS="$(OPT_CFLAGS) $(ARCH_CFLAGS) $(EXTRA_CFLAGS)" \
		GIT_JOBS="$(GIT_JOBS)" MAKE="$(GIT_MAKE)" sh tools/git.sh
	touch $(GIT_STAMP)
	$(end_step)
