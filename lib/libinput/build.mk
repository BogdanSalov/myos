USER_LIB_C += lib/libinput/input.c lib/libinput/keymap.c
$(eval $(call musl_shlib,input,lib/libinput/input.c lib/libinput/keymap.c,sys))
