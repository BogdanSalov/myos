USER_LIB_C += lib/libvtscreen/vtscreen.c
$(eval $(call musl_shlib,vtscreen,lib/libvtscreen/vtscreen.c))
