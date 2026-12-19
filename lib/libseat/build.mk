USER_LIB_C += lib/libseat/seat.c
$(eval $(call musl_shlib,seat,lib/libseat/seat.c,input sys))
