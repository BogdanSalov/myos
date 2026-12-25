PROGRAMS += system/services/fontd

$(BIN)/system/services/fontd: $(MUSL_OBJ)/apps/fontd/fontd.o $(ULIB)/libgui.so $(ULIB)/libfont.so $(ULIB)/libsys.so
