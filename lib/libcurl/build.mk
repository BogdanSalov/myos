# curl and libcurl: HTTP(S), FTP, WebSockets and the rest of its protocols over the Mbed TLS
# and zlib of MyOS. The structures of Mbed TLS that libcurl uses depend on its configuration
$(eval $(call port,curl,system/libs/libcurl.so.4 system/bin/curl,zlib mbedtls,lib/libtls/mbedtls_myos_config.h))
