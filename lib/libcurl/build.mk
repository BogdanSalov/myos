# curl and libcurl: the unmodified release of third_party/sources.cfg, built
# by its own configure and Makefiles with the MyOS musl-clang wrapper.
# Like zlib, the versioned library is on the disk; the development link,
# headers, archive and pkg-config file are in the musl sysroot.
CURL_DIR := $(call third_party,curl)
CURL_WORK := $(BUILD)/libcurl
CURL_STAMP := $(BUILD)/musl/curl-installed
CURL_SO := $(ULIB)/libcurl.so.4
CURL_BIN := $(BUILD)/bin/system/bin/curl
CURL_LICENSE := $(ROOTFS)/system/licenses/curl.txt
CURL_JOBS ?= $(shell nproc 2>/dev/null || echo 2)
# The script manages its own submake and job count. A direct $(MAKE) reference
# in the recipe would execute the whole script even in make -n (progress.sh),
# before its prerequisites have actually been installed.
CURL_MAKE := $(MAKE)

CURL_SDK_FILES := $(addprefix $(MUSL_SYSROOT)/usr/,include/curl/curl.h lib/libcurl.so lib/libcurl.so.4 lib/libcurl.a lib/pkgconfig/libcurl.pc bin/curl-config)
# Recover a partially deleted SDK even if the install stamp still exists.
CURL_SDK_MISSING := $(filter-out $(wildcard $(CURL_SDK_FILES)),$(CURL_SDK_FILES))
ROOTFS_FILES += $(CURL_SO) $(CURL_STAMP) $(CURL_LICENSE)
# Its own build recipe (not the generic PROGRAMS link rule in apps/build.mk).
OPTIONAL_APPS += $(CURL_BIN)

# All of these are installed together. A missing executable or library also
# triggers the recipe; a changed musl or dependency reinstalls into its sysroot.
$(CURL_STAMP) $(CURL_SO) $(CURL_BIN) $(CURL_LICENSE) &: $(MUSL_CC) $(ZLIB_STAMP) $(MBEDTLS_STAMP) \
		$(THIRD_PARTY_STAMP) $(CONFIG_MK) lib/libcurl/build.mk tools/libcurl.sh $(if $(CURL_SDK_MISSING),FORCE)
	$(call begin_step,libcurl,Building curl and libcurl)
	env -u MAKEFLAGS -u MFLAGS -u MAKELEVEL -u MAKEOVERRIDES \
		CURL_SRC="$(abspath $(CURL_DIR))" CURL_WORK="$(abspath $(CURL_WORK))" \
		MUSL_SYSROOT="$(abspath $(MUSL_SYSROOT))" MUSL_CC="$(abspath $(MUSL_CC))" \
		MUSL_LDSO="$(MUSL_LDSO)" MUSL_LIBDIR="$(MUSL_LIBDIR)" \
		CURL_SO="$(abspath $(CURL_SO))" CURL_BIN="$(abspath $(CURL_BIN))" \
		CURL_LICENSE="$(abspath $(CURL_LICENSE))" CURL_HOST="$(ARCH_TRIPLE)" \
		AR="$(AR)" NM="$(NM)" LD="$(LD_PATH)" READELF="$(ARCH_READELF)" \
		CURL_CFLAGS="$(OPT_CFLAGS) $(ARCH_CFLAGS) $(EXTRA_CFLAGS)" \
		CURL_JOBS="$(CURL_JOBS)" MAKE="$(CURL_MAKE)" sh tools/libcurl.sh
	@mkdir -p $(dir $(CURL_STAMP))
	touch $(CURL_STAMP)
	$(end_step)
