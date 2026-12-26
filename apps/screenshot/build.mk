PROGRAMS += apps/screenshot/screenshot

$(BIN)/apps/screenshot/screenshot: $(MUSL_OBJ)/apps/screenshot/screenshot.o $(ULIB)/libgui.so $(ULIB)/libimage.so
