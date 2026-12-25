# Only for musl programs, like libpng; png.h comes from the sysroot
$(eval $(call musl_shlib,image,lib/libimage/image_png.c,png16.so.16))
$(MUSL_OBJ)/lib/libimage/image_png.o: $(PNG_STAMP)
