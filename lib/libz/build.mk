USER_LIB_C += lib/libz/zlib.c
$(eval $(call musl_shlib,z,lib/libz/zlib.c))
