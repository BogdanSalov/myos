$(eval $(call musl_shlib,fontclient,lib/libfontclient/font.c lib/libfontclient/match.c,sys freetype.so.6))
$(MUSL_OBJ)/lib/libfontclient/match.o: private MUSL_CFLAGS += -I$(FREETYPE_SYSROOT)/include/freetype2
$(MUSL_OBJ)/lib/libfontclient/match.o: $(FREETYPE_STAMP)
