# libpng (unmodified, like lib/libz/build.mk): /system/libs/libpng16.so.16 on
# the disks; headers, libpng16.a, the link names and libpng16.pc in the sysroot.
# Programs of MyOS that only want pixels use lib/libimage
PNG_DIR := $(call third_party,libpng)
PNG_VERSION := $(call third_party_version,libpng)
# Without its two programs
PNG_C := $(filter-out %/example.c %/pngtest.c,$(wildcard $(PNG_DIR)/*.c $(PNG_DIR)/intel/*.c))
PNG_OBJ := $(patsubst %.c,$(MUSL_OBJ)/%.o,$(PNG_C))
PNG_SO := $(ULIB)/libpng16.so.16
PNG_STAMP := $(BUILD)/musl/libpng-installed
PNG_GEN := $(BUILD)/libpng
PNG_SYSROOT := $(MUSL_SYSROOT)/usr

# The default configuration that libpng ships for builds without its configure
$(PNG_GEN)/pnglibconf.h: $(PNG_DIR)/scripts/pnglibconf.h.prebuilt $(THIRD_PARTY_STAMP)
	@mkdir -p $(dir $@)
	cp $< $@

# Export the public functions only, with the version node configure gives them
# (--undefined-version below: the list also has the functions that this configuration lacks)
$(PNG_GEN)/libpng.map: $(PNG_DIR)/scripts/symbols.def $(THIRD_PARTY_STAMP) lib/libpng/build.mk
	@mkdir -p $(dir $@)
	{ echo 'PNG16_0 { global:'; sed -n 's/^ \(png_[A-Za-z0-9_]*\) @.*/\1;/p' $<; echo 'local: *; };'; } > $@

$(PNG_OBJ): $(PNG_GEN)/pnglibconf.h
$(PNG_OBJ): MUSL_CFLAGS += -I$(PNG_GEN) -I$(PNG_DIR) -I$(ZLIB_DIR) $(if $(filter x86_64,$(ARCH)),-DPNG_INTEL_SSE)
$(eval $(call musl_shlib,png16.so.16,$(PNG_C),z.so.1))
$(PNG_SO): private MUSL_LDFLAGS := -Wl,--version-script,$(PNG_GEN)/libpng.map,--undefined-version
$(PNG_SO): $(PNG_GEN)/libpng.map

$(PNG_STAMP): $(PNG_SO) $(ZLIB_STAMP) $(MUSL_STAMP) $(THIRD_PARTY_STAMP) lib/libpng/build.mk
	@mkdir -p $(PNG_SYSROOT)/include/libpng16 $(PNG_SYSROOT)/lib/pkgconfig
	cp $(PNG_DIR)/png.h $(PNG_DIR)/pngconf.h $(PNG_GEN)/pnglibconf.h $(PNG_SYSROOT)/include/libpng16/
	for h in png.h pngconf.h pnglibconf.h; do ln -sf libpng16/$$h $(PNG_SYSROOT)/include/$$h; done
	rm -f $(PNG_SYSROOT)/lib/libpng16.a
	$(AR) rcs $(PNG_SYSROOT)/lib/libpng16.a $(PNG_OBJ)
	cp $(PNG_SO) $(PNG_SYSROOT)/lib/
	ln -sf libpng16.so.16 $(PNG_SYSROOT)/lib/libpng16.so
	ln -sf libpng16.so $(PNG_SYSROOT)/lib/libpng.so
	ln -sf libpng16.a $(PNG_SYSROOT)/lib/libpng.a
	sed -e 's|@prefix@|/usr|' -e 's|@exec_prefix@|/usr|' -e 's|@libdir@|/usr/lib|' \
		-e 's|@includedir@|/usr/include|' -e 's|@PNGLIB_MAJOR@@PNGLIB_MINOR@|16|' -e 's|@LIBS@|-lz|' \
		-e 's|@PNGLIB_VERSION@|$(PNG_VERSION)|' \
		$(PNG_DIR)/libpng.pc.in > $(PNG_SYSROOT)/lib/pkgconfig/libpng16.pc
	ln -sf libpng16.pc $(PNG_SYSROOT)/lib/pkgconfig/libpng.pc
	touch $@
