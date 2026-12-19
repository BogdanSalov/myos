MUSL_PROGRAMS += guitest

$(BIN)/guitest: $(MUSL_OBJ)/apps/guitest/guitest.o $(ULIB)/libgui.so $(ULIB)/libmyos.so $(ULIB)/libinput.so $(ULIB)/libsys.so
