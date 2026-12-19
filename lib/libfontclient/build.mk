USER_LIB_C += lib/libfontclient/font.c
$(eval $(call musl_shlib,fontclient,lib/libfontclient/font.c,sys))
