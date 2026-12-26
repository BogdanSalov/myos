# One Mbed TLS implementation, shared by libtls (wget) and foreign programs.
# Only the native SONAME goes on FAT; upstream -lmbedtls/-lmbedx509/-lmbedcrypto
# link names are aliases of this single implementation in the build sysroot.
MBEDTLS_DIR := $(call third_party,mbedtls)
MBEDTLS_C := $(wildcard $(MBEDTLS_DIR)/library/*.c) lib/libtls/mbedtls_platform.c
MBEDTLS_OBJ := $(patsubst %.c,$(MUSL_OBJ)/%.o,$(MBEDTLS_C))
TLS_FLAGS := -I $(MBEDTLS_DIR)/include -I lib/libtls -DMBEDTLS_USER_CONFIG_FILE='"mbedtls_myos_config.h"'
$(MBEDTLS_OBJ) $(MUSL_OBJ)/lib/libtls/tls.o: private MUSL_CFLAGS += $(TLS_FLAGS)
$(MBEDTLS_OBJ) $(MUSL_OBJ)/lib/libtls/tls.o: lib/libtls/mbedtls_myos_config.h
$(eval $(call musl_shlib,mbedtls,$(MBEDTLS_C)))
$(eval $(call musl_shlib,tls,lib/libtls/tls.c,mbedtls))
# Preserve the previous standalone static libtls archive for static clients.
$(call musl_ar,tls): $(MBEDTLS_OBJ)

MBEDTLS_STAMP := $(BUILD)/musl/mbedtls-installed
MBEDTLS_SDK_FILES := $(addprefix $(MUSL_SYSROOT)/usr/,include/mbedtls/ssl.h include/mbedtls/mbedtls_myos_config.h include/psa/crypto.h lib/libmbedtls.so lib/libmbedx509.so lib/libmbedcrypto.so lib/libmbedtls.a lib/libmbedx509.a lib/libmbedcrypto.a)
MBEDTLS_SDK_MISSING := $(filter-out $(wildcard $(MBEDTLS_SDK_FILES)),$(MBEDTLS_SDK_FILES))
$(MBEDTLS_STAMP): $(call musl_so,mbedtls) $(call musl_ar,mbedtls) $(MUSL_STAMP) $(THIRD_PARTY_STAMP) \
		lib/libtls/build.mk lib/libtls/mbedtls_myos_config.h $(if $(MBEDTLS_SDK_MISSING),FORCE)
	$(call begin_step,Libraries,Installing Mbed TLS development files)
	@mkdir -p $(MUSL_SYSROOT)/usr/include $(MUSL_SYSROOT)/usr/lib
	cp -R $(MBEDTLS_DIR)/include/. $(MUSL_SYSROOT)/usr/include/
	cp lib/libtls/mbedtls_myos_config.h $(MUSL_SYSROOT)/usr/include/mbedtls/
	printf '\n#ifndef MBEDTLS_USER_CONFIG_FILE\n#define MBEDTLS_USER_CONFIG_FILE "mbedtls/mbedtls_myos_config.h"\n#endif\n' >> $(MUSL_SYSROOT)/usr/include/mbedtls/mbedtls_config.h
	cp $(call musl_so,mbedtls) $(MUSL_SYSROOT)/usr/lib/
	cp $(call musl_ar,mbedtls) $(MUSL_SYSROOT)/usr/lib/libmbedtls.a
	ln -sf libmbedtls.so $(MUSL_SYSROOT)/usr/lib/libmbedx509.so
	ln -sf libmbedtls.so $(MUSL_SYSROOT)/usr/lib/libmbedcrypto.so
	ln -sf libmbedtls.a $(MUSL_SYSROOT)/usr/lib/libmbedx509.a
	ln -sf libmbedtls.a $(MUSL_SYSROOT)/usr/lib/libmbedcrypto.a
	touch $@
	$(end_step)
