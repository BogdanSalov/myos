# zlib (third_party/zlib: the files of the release that are compiled, unmodified,
# version in VERSION), only for musl programs. On the disks /system/libs/libz.so.1:
# the SONAME other people's programs ask for. FAT has no links and a second copy
# named libz.so would be loaded twice, so the link name exists only in the sysroot,
# where `$(MUSL_CC) ... -lz` and pkg-config find the library, its headers and libz.a
ZLIB_DIR := third_party/zlib
ZLIB_C := $(wildcard $(ZLIB_DIR)/*.c)
ZLIB_OBJ := $(patsubst %.c,$(MUSL_OBJ)/%.o,$(ZLIB_C))
ZLIB_SO := $(ULIB)/libz.so.1
ZLIB_STAMP := $(BUILD)/musl/zlib-installed

$(ZLIB_OBJ): MUSL_CFLAGS += -DHAVE_UNISTD_H=1 -DHAVE_STDARG_H=1 -DHAVE_HIDDEN -D_LARGEFILE64_SOURCE=1
$(eval $(call musl_shlib,z.so.1,$(ZLIB_C)))
$(ZLIB_SO): private MUSL_LDFLAGS := -Wl,--version-script,$(ZLIB_DIR)/zlib.map
$(ZLIB_SO): $(ZLIB_DIR)/zlib.map

# After MUSL_STAMP: a rebuild of musl makes the sysroot anew. The two sed edits of
# zconf.h are the ones zlib's configure makes
$(ZLIB_STAMP): $(ZLIB_SO) $(ZLIB_DIR)/VERSION $(MUSL_STAMP) lib/libz/build.mk
	@mkdir -p $(MUSL_SYSROOT)/usr/include $(MUSL_SYSROOT)/usr/lib/pkgconfig
	cp $(ZLIB_DIR)/zlib.h $(MUSL_SYSROOT)/usr/include/
	sed -e 's/^#if HAVE_UNISTD_H-0/#if 1/' -e 's/^#if HAVE_STDARG_H-0/#if 1/' \
		$(ZLIB_DIR)/zconf.h > $(MUSL_SYSROOT)/usr/include/zconf.h
	rm -f $(MUSL_SYSROOT)/usr/lib/libz.a
	$(AR) rcs $(MUSL_SYSROOT)/usr/lib/libz.a $(ZLIB_OBJ)
	cp $(ZLIB_SO) $(MUSL_SYSROOT)/usr/lib/
	ln -sf libz.so.1 $(MUSL_SYSROOT)/usr/lib/libz.so
	sed -e 's|@prefix@|/usr|' -e 's|@exec_prefix@|/usr|' -e 's|@libdir@|/usr/lib|' \
		-e 's|@sharedlibdir@|/usr/lib|' -e 's|@includedir@|/usr/include|' \
		-e "s|@VERSION@|$$(cat $(ZLIB_DIR)/VERSION)|" \
		$(ZLIB_DIR)/zlib.pc.in > $(MUSL_SYSROOT)/usr/lib/pkgconfig/zlib.pc
	touch $@
