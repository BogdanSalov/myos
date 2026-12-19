USER_LIB_C += lib/libapp/app.c
$(eval $(call musl_shlib,app,lib/libapp/app.c,sys))
