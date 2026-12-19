USER_LIB_C += lib/libnetd/netd_client.c
$(eval $(call musl_shlib,netd,lib/libnetd/netd_client.c,sys))
