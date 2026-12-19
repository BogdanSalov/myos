USER_LIB_C += lib/libproctext/proctext.c
$(eval $(call musl_shlib,proctext,lib/libproctext/proctext.c))
