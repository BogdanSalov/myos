# Mbed TLS 3.6 (third_party/sources.cfg, Apache-2.0), one library for libtls and for the
# programs of others: -lmbedtls, -lmbedx509 and -lmbedcrypto all mean libmbedtls.so.
# libtls (lib/libtls/) is a small TLS client on it for the programs of MyOS (wget)
MBEDTLS_DIR := $(call third_party,mbedtls)
MBEDTLS_C := $(wildcard $(MBEDTLS_DIR)/library/*.c) lib/libtls/mbedtls_platform.c
TLS_OBJ := $(patsubst %.c,$(MUSL_OBJ)/%.o,$(MBEDTLS_C) lib/libtls/tls.c)
$(TLS_OBJ): private MUSL_CFLAGS += -I $(MBEDTLS_DIR)/include -I lib/libtls -DMBEDTLS_USER_CONFIG_FILE='"mbedtls_myos_config.h"'
$(TLS_OBJ): lib/libtls/mbedtls_myos_config.h
$(eval $(call musl_shlib,mbedtls,$(MBEDTLS_C)))
$(eval $(call musl_shlib,tls,lib/libtls/tls.c,mbedtls))

# Headers and link names in the sysroot, after MUSL_STAMP like zlib. Who includes them
# must get the same configuration: the structures depend on it
MBEDTLS_STAMP := $(BUILD)/musl/mbedtls-installed
MBEDTLS_SYSROOT := $(MUSL_SYSROOT)/usr
$(MBEDTLS_STAMP): $(call musl_so,mbedtls) $(call musl_ar,mbedtls) $(MUSL_STAMP) $(THIRD_PARTY_STAMP) \
		lib/libtls/build.mk lib/libtls/mbedtls_myos_config.h
	cp -R $(MBEDTLS_DIR)/include/. $(MBEDTLS_SYSROOT)/include/
	cat lib/libtls/mbedtls_myos_config.h >> $(MBEDTLS_SYSROOT)/include/mbedtls/mbedtls_config.h
	cp $(call musl_so,mbedtls) $(call musl_ar,mbedtls) $(MBEDTLS_SYSROOT)/lib/
	for name in mbedx509 mbedcrypto; do for type in so a; do \
		ln -sf libmbedtls.$$type $(MBEDTLS_SYSROOT)/lib/lib$$name.$$type; done; done
	touch $@
