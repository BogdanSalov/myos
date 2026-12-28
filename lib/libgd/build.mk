# Multi-format image codec: PNG, JPEG, WebP, GIF, BMP and TGA.
$(eval $(call port,libgd,system/libs/libgd.so.3,zlib libpng libjpeg-turbo libwebp,))
