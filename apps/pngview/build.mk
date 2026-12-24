MUSL_PROGRAMS += pngview

$(BIN)/pngview: $(MUSL_OBJ)/apps/pngview/pngview.o $(ULIB)/libgui.so $(ULIB)/libmyos.so $(ULIB)/libinput.so $(ULIB)/libsys.so $(ULIB)/libimage.so
