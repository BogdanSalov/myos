PROGRAMS += core/fontd

$(BIN)/core/fontd: $(MUSL_OBJ)/apps/fontd/fontd.o $(ULIB)/libgui.so $(ULIB)/libfont.so $(ULIB)/libsys.so
