USER_LIB_C += lib/libpng/png.c
$(eval $(call musl_shlib,png,lib/libpng/png.c,z))
