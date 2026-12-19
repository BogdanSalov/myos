# libmyos (lib/libmyos/): the MyOS calls of lib/libc for musl programs (myos.h,
# and the h_* handle calls of handle.h, lib/libc/handle.c built as it is),
# /system/libs/libmyos.so. compat/: headers that musl programs see instead of the
# kernel/include/shared and lib/libc ones (lib/musl/build.mk)
$(eval $(call musl_shlib,myos,lib/libmyos/myos.c lib/libc/handle.c,sys))
