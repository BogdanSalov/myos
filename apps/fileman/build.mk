MUSL_PROGRAMS += fileman

$(BIN)/fileman: $(MUSL_OBJ)/apps/fileman/fileman.o $(ULIB)/libgui.so $(ULIB)/libmyos.so $(ULIB)/libinput.so $(ULIB)/libsys.so $(ULIB)/libapp.so
