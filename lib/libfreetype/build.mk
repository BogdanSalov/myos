# FreeType (unmodified, like lib/libz/build.mk): /system/libs/libfreetype.so.6 on the
# disks; headers, libfreetype.a, the link names and freetype2.pc in the sysroot.
# Programs of MyOS draw text with lib/libgui (gui_font.h), the only user of it here
FREETYPE_DIR := $(call third_party,freetype)
# The files its docs/INSTALL.ANY names: each one includes the rest of its directory.
# With all the drivers of the default ftmodule.h, so other people's programs find them
FREETYPE_C := $(addprefix $(FREETYPE_DIR)/,builds/unix/ftsystem.c $(addprefix src/, \
	$(patsubst %,base/ft%.c,init debug base bbox bdf bitmap cid fstype gasp glyph gxval mm \
		otval patent pfr stroke synth type1 winfnt) \
	bdf/bdf.c cff/cff.c cid/type1cid.c pcf/pcf.c pfr/pfr.c sfnt/sfnt.c truetype/truetype.c \
	type1/type1.c type42/type42.c winfonts/winfnt.c smooth/smooth.c raster/raster.c sdf/sdf.c \
	svg/svg.c autofit/autofit.c cache/ftcache.c gzip/ftgzip.c lzw/ftlzw.c bzip2/ftbzip2.c \
	gxvalid/gxvalid.c otvalid/otvalid.c psaux/psaux.c pshinter/pshinter.c psnames/psnames.c))
FREETYPE_OBJ := $(patsubst %.c,$(MUSL_OBJ)/%.o,$(FREETYPE_C))
FREETYPE_SO := $(ULIB)/libfreetype.so.6
FREETYPE_STAMP := $(BUILD)/musl/freetype-installed
FREETYPE_GEN := $(BUILD)/libfreetype
FREETYPE_OPTIONS := $(FREETYPE_GEN)/freetype/config/ftoption.h
FREETYPE_SYSROOT := $(MUSL_SYSROOT)/usr

# What its configure would switch on in this file, and kerning from GPOS: most newer
# fonts have no kern table. Brotli is for WOFF2, the format of fonts on web pages
FREETYPE_ENABLE := FT_CONFIG_OPTION_SYSTEM_ZLIB FT_CONFIG_OPTION_USE_PNG FT_CONFIG_OPTION_USE_BROTLI TT_CONFIG_OPTION_GPOS_KERNING
$(FREETYPE_OPTIONS): $(FREETYPE_DIR)/include/freetype/config/ftoption.h $(THIRD_PARTY_STAMP) lib/libfreetype/build.mk
	@mkdir -p $(dir $@)
	sed $(foreach o,$(FREETYPE_ENABLE),-e 's|^/\* *#define $(o) *\*/|#define $(o)|') $< > $@
	for o in $(FREETYPE_ENABLE); do grep -q "^#define $$o" $@ || { echo "freetype: no $$o in ftoption.h"; exit 1; }; done

$(FREETYPE_OBJ): $(FREETYPE_OPTIONS) $(PNG_STAMP) $(BUILD)/musl/brotli-installed
# Only what its headers mark as public is exported. private: not for zlib and libpng, which
# make builds on the way
$(FREETYPE_OBJ): private MUSL_CFLAGS += -I$(FREETYPE_GEN) -I$(FREETYPE_DIR)/include -DFT2_BUILD_LIBRARY \
	-DHAVE_UNISTD_H=1 -DHAVE_FCNTL_H=1 -fvisibility=hidden
$(eval $(call musl_shlib,freetype.so.6,$(FREETYPE_C),png16.so.16 z.so.1 brotlidec.so.1))

# Nothing old can be left in the sysroot: another version makes it anew (MUSL_STAMP).
# The version in the .pc file is the one of libtool, as everywhere
$(FREETYPE_STAMP): $(FREETYPE_SO) $(PNG_STAMP) $(MUSL_STAMP) $(THIRD_PARTY_STAMP) lib/libfreetype/build.mk
	@mkdir -p $(FREETYPE_SYSROOT)/lib/pkgconfig $(FREETYPE_SYSROOT)/include/freetype2/freetype/config
	cp $(FREETYPE_DIR)/include/ft2build.h $(FREETYPE_SYSROOT)/include/freetype2/
	cp $(FREETYPE_DIR)/include/freetype/*.h $(FREETYPE_SYSROOT)/include/freetype2/freetype/
	cp $(FREETYPE_DIR)/include/freetype/config/*.h $(FREETYPE_SYSROOT)/include/freetype2/freetype/config/
	cp $(FREETYPE_OPTIONS) $(FREETYPE_SYSROOT)/include/freetype2/freetype/config/
	$(AR) rcs $(FREETYPE_SYSROOT)/lib/libfreetype.a $(FREETYPE_OBJ)
	cp $(FREETYPE_SO) $(FREETYPE_SYSROOT)/lib/
	ln -sf libfreetype.so.6 $(FREETYPE_SYSROOT)/lib/libfreetype.so
	version=$$(sed -n "s/^version_info='\(.*\)'/\1/p" $(FREETYPE_DIR)/builds/unix/configure.raw | tr : .); \
	sed -e 's|%prefix%|/usr|' -e 's|%exec_prefix%|/usr|' -e 's|%libdir%|/usr/lib|' \
		-e 's|%includedir%|/usr/include|' -e "s|%ft_version%|$$version|" \
		-e 's|%PKGCONFIG_REQUIRES%||' -e 's|%PKGCONFIG_REQUIRES_PRIVATE%|zlib, libpng, libbrotlidec|' \
		-e 's|%PKGCONFIG_LIBS%|-L$${libdir} -lfreetype|' -e 's|%PKGCONFIG_LIBS_PRIVATE%||' \
		$(FREETYPE_DIR)/builds/unix/freetype2.in > $(FREETYPE_SYSROOT)/lib/pkgconfig/freetype2.pc
	touch $@
