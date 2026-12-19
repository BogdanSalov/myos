MUSL_PROGRAMS += term

$(BIN)/term: $(MUSL_OBJ)/apps/term/term.o $(ULIB)/libgui.so $(ULIB)/libmyos.so $(ULIB)/libinput.so $(ULIB)/libsys.so $(ULIB)/libvtscreen.so
