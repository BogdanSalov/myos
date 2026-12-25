# OpenType reader and rasterizer: link only into programs that parse fonts themselves
$(eval $(call musl_shlib,font,lib/libfont/font_ot.c lib/libfont/font_render.c))
