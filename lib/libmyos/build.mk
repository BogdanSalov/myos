# libmyos (lib/libmyos/): the MyOS calls of lib/libc for musl programs (myos.h),
# /usr/lib/libmyos.so. compat/: headers that musl programs see instead of the
# kernel/include/shared ones (lib/musl/build.mk)
$(eval $(call musl_shlib,myos,lib/libmyos/myos.c,sys))
