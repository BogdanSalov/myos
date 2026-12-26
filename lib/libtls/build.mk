# libtls (lib/libtls/): a TLS client on Mbed TLS 3.6 (third_party/sources.cfg, Apache-2.0),
# one library with Mbed TLS inside; only programs that list it link it (wget)
MBEDTLS_DIR := $(call third_party,mbedtls)
MBEDTLS_C := $(wildcard $(MBEDTLS_DIR)/library/*.c)
TLS_FLAGS := -I $(MBEDTLS_DIR)/include -I lib/libtls -DMBEDTLS_USER_CONFIG_FILE='"mbedtls_myos_config.h"'
$(MUSL_OBJ)/$(MBEDTLS_DIR)/library/%.o $(MUSL_OBJ)/lib/libtls/%.o: MUSL_CFLAGS += $(TLS_FLAGS)
$(MUSL_OBJ)/$(MBEDTLS_DIR)/library/%.o $(MUSL_OBJ)/lib/libtls/%.o: lib/libtls/mbedtls_myos_config.h
$(eval $(call musl_shlib,tls,lib/libtls/tls.c $(MBEDTLS_C)))


# The same configured Mbed TLS objects are available to foreign programs in
# the sysroot. Its upstream three library names are link-time aliases for
# one archive; the TLS platform callbacks are already in libtls.a.
# Do not install these as shared-library aliases on FAT. libcurl links the
# archive privately, so its PSA/RNG lifecycle is independent of libtls.so.
MBEDTLS_STAMP := $(BUILD)/musl/mbedtls-installed
$(MBEDTLS_STAMP): $(call musl_ar,tls) $(MUSL_STAMP) $(THIRD_PARTY_STAMP) \
		lib/libtls/build.mk lib/libtls/mbedtls_myos_config.h
	$(call begin_step,Libraries,Installing Mbed TLS development files)
	@mkdir -p $(MUSL_SYSROOT)/usr/include $(MUSL_SYSROOT)/usr/lib
	cp -R $(MBEDTLS_DIR)/include/. $(MUSL_SYSROOT)/usr/include/
	cp lib/libtls/mbedtls_myos_config.h $(MUSL_SYSROOT)/usr/include/mbedtls/
	printf '\n#ifndef MBEDTLS_USER_CONFIG_FILE\n#define MBEDTLS_USER_CONFIG_FILE "mbedtls/mbedtls_myos_config.h"\n#endif\n' >> $(MUSL_SYSROOT)/usr/include/mbedtls/mbedtls_config.h
	cp $(call musl_ar,tls) $(MUSL_SYSROOT)/usr/lib/libmbedtls.a
	ln -sf libmbedtls.a $(MUSL_SYSROOT)/usr/lib/libmbedx509.a
	ln -sf libmbedtls.a $(MUSL_SYSROOT)/usr/lib/libmbedcrypto.a
	touch $@
	$(end_step)
