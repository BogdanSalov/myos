FONTLIB := $(BUILD)/libfont/libfont.a

# OpenType reader: link only into programs that explicitly need font parsing.
$(BUILD)/libfont/font_ot.o: lib/libfont/font_ot.c
	@mkdir -p $(dir $@)
	$(CC) $(USER_CFLAGS) -c $< -o $@

$(BUILD)/libfont/font_render.o: lib/libfont/font_render.c lib/libfont/include/font_render.h lib/libfont/include/font_ot.h
	@mkdir -p $(dir $@)
	$(CC) $(USER_CFLAGS) -c $< -o $@

$(FONTLIB): $(BUILD)/libfont/font_ot.o $(BUILD)/libfont/font_render.o
	@mkdir -p $(dir $@)
	$(AR) rcs $@ $^
# musl programs: /system/libs/libfont.so
$(eval $(call musl_shlib,font,lib/libfont/font_ot.c lib/libfont/font_render.c))
