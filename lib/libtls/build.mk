# libtls (lib/libtls/): a TLS client on Mbed TLS 3.6 (third_party/mbedtls, Apache-2.0).
# One archive with Mbed TLS and tls.c; only programs that list $(TLSLIB) as a
# prerequisite link it (wget). Built with -O2: public-key math at -O0 is slow
TLSLIB := $(BUILD)/libtls/libtls.a
MBEDTLS_DIR := third_party/mbedtls
MBEDTLS_C := $(wildcard $(MBEDTLS_DIR)/library/*.c)
MBEDTLS_OBJ := $(patsubst $(MBEDTLS_DIR)/library/%.c,$(BUILD)/libtls/mbedtls/%.o,$(MBEDTLS_C))
TLS_CFLAGS = $(USER_CFLAGS) -O2 -I $(MBEDTLS_DIR)/include -I lib/libtls \
	-DMBEDTLS_USER_CONFIG_FILE='"mbedtls_myos_config.h"'

$(BUILD)/libtls/mbedtls/%.o: $(MBEDTLS_DIR)/library/%.c lib/libtls/mbedtls_myos_config.h
	@mkdir -p $(dir $@)
	$(CC) $(TLS_CFLAGS) -c $< -o $@

$(BUILD)/libtls/tls.o: lib/libtls/tls.c lib/libtls/mbedtls_myos_config.h
	@mkdir -p $(dir $@)
	$(CC) $(TLS_CFLAGS) -c $< -o $@

$(TLSLIB): $(BUILD)/libtls/tls.o $(MBEDTLS_OBJ)
	@rm -f $@
	$(AR) rcs $@ $^

# The same for dynamic musl programs: /system/libs/libtls.so (Mbed TLS inside)
TLS_MUSL_FLAGS := -I $(MBEDTLS_DIR)/include -I lib/libtls -DMBEDTLS_USER_CONFIG_FILE='"mbedtls_myos_config.h"'
$(MUSL_OBJ)/$(MBEDTLS_DIR)/library/%.o $(MUSL_OBJ)/lib/libtls/%.o: MUSL_CFLAGS += $(TLS_MUSL_FLAGS)
$(MUSL_OBJ)/$(MBEDTLS_DIR)/library/%.o $(MUSL_OBJ)/lib/libtls/%.o: lib/libtls/mbedtls_myos_config.h
$(eval $(call musl_shlib,tls,lib/libtls/tls.c $(MBEDTLS_C)))
