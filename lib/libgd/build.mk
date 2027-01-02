# Multi-format image codec: PNG, JPEG, WebP, GIF, BMP and TGA.
$(eval $(call port,libgd,system/libs/libgd.so.3,zlib libpng libjpeg-turbo libwebp,))
# Files of pictures <-> RGBA: one interface over the libraries of the formats.
$(eval $(call musl_shlib,gd_rgba,lib/libgd/rgba.c,gd.so.3 jpeg.so.62 png16.so.16 webp.so.7))
$(MUSL_OBJ)/lib/libgd/rgba.o: $(call port_stamp,libgd) $(call port_stamp,libjpeg-turbo) $(call port_stamp,libpng) $(call port_stamp,libwebp)
