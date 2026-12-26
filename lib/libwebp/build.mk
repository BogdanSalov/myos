# Without libwebpdecoder on the disks: libwebp has all of it
$(eval $(call port,libwebp,$(addprefix system/libs/,libwebp.so.7 libwebpdemux.so.2 libwebpmux.so.3 libsharpyuv.so.0)))
