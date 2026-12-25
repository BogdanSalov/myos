# libmyos (lib/libmyos/): MyOS calls that musl doesn't have (myos.h, and the h_*
# handle calls of handle.h). compat/: headers that programs see instead of the
# kernel/include/shared ones (lib/musl/build.mk)
$(eval $(call musl_shlib,myos,lib/libmyos/myos.c lib/libmyos/handle.c,sys))
