# libtls (lib/libtls/): a TLS client on Mbed TLS 3.6 (third_party/sources.cfg, Apache-2.0),
# one library with Mbed TLS inside; only programs that list it link it (wget)
MBEDTLS_DIR := $(call third_party,mbedtls)
MBEDTLS_C := $(wildcard $(MBEDTLS_DIR)/library/*.c)
TLS_FLAGS := -I $(MBEDTLS_DIR)/include -I lib/libtls -DMBEDTLS_USER_CONFIG_FILE='"mbedtls_myos_config.h"'
$(MUSL_OBJ)/$(MBEDTLS_DIR)/library/%.o $(MUSL_OBJ)/lib/libtls/%.o: MUSL_CFLAGS += $(TLS_FLAGS)
$(MUSL_OBJ)/$(MBEDTLS_DIR)/library/%.o $(MUSL_OBJ)/lib/libtls/%.o: lib/libtls/mbedtls_myos_config.h
$(eval $(call musl_shlib,tls,lib/libtls/tls.c $(MBEDTLS_C)))
