LIBWEB_C := $(addprefix lib/libweb/,base/arena.c page/dates.c \
    $(addprefix style/,animate.c color.c kept.c mix.c props.c reuse.c selector.c sheet.c styler.c syntax.c ua.c values.c) \
    $(addprefix layout/,build.c flex.c flow.c geometry.c grid.c inline.c table.c) \
    $(addprefix paint/,box.c filter.c paint.c path.c raster.c svg.c svgfilter.c text.c) \
    $(addprefix gl/,compile.c draw.c lex.c run.c state.c texture.c) \
    wasm/compile.c wasm/run.c text/font.c security/csp.c network/loader.c network/url.c \
    $(addprefix page/,engine.c forms.c input.c load.c media.c moves.c print.c page.c parse.c shadow.c snap.c update.c view.c) \
    $(addprefix script/,canvas.c core.c cssom.c db.c dom.c keys.c media.c native.c net.c ports.c storage.c wasm.c webgl.c))
LIBWEB_OBJ := $(LIBWEB_C:%.c=$(MUSL_OBJ)/%.o)
$(eval $(call musl_shlib,web,$(LIBWEB_C),curl.so.4 lexbor.so.3 gd_rgba quickjs.so.0 mbedtls z.so.1 freetype.so.6 webpdemux.so.2))

$(LIBWEB_OBJ): private MUSL_CFLAGS += -I$(FREETYPE_SYSROOT)/include/freetype2
$(LIBWEB_OBJ): $(call port_stamp,lexbor) $(call port_stamp,quickjs) $(call port_stamp,curl) $(MBEDTLS_STAMP) $(FREETYPE_STAMP) $(call port_stamp,libwebp)

# The part of the web API written in JavaScript is inside core.o
$(MUSL_OBJ)/lib/libweb/script/core.o: $(wildcard lib/libweb/script/js/*.js)

# Films and sound: a library of its own, loaded at the first <video> (media/media.h)
ifneq ($(wildcard $(FFMPEG_CURRENT)),)
WEBMEDIA_C := $(addprefix lib/libweb/media/,media.c tracks.c demux.c decode.c)
$(eval $(call musl_shlib,webmedia,$(WEBMEDIA_C),audio))
$(WEBMEDIA_C:%.c=$(MUSL_OBJ)/%.o): $(FFMPEG_STAMP)
$(ULIB)/libwebmedia.so: private so_files += -lavformat -lavcodec -lswscale -lswresample -lavutil
endif
