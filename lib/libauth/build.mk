USER_LIB_C += lib/libauth/auth.c
$(eval $(call musl_shlib,auth,lib/libauth/auth.c,sys))
