PROGRAMS += apps/pngview/pngview

$(BIN)/apps/pngview/pngview: $(MUSL_OBJ)/apps/pngview/pngview.o $(ULIB)/libgui.so $(ULIB)/libmyos.so $(ULIB)/libinput.so $(ULIB)/libsys.so $(ULIB)/libgd_rgba.so
