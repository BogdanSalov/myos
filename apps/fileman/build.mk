PROGRAMS += apps/fileman/fileman

$(BIN)/apps/fileman/fileman: $(MUSL_OBJ)/apps/fileman/fileman.o $(ULIB)/libgui.so $(ULIB)/libmyos.so $(ULIB)/libinput.so $(ULIB)/libsys.so $(ULIB)/libapp.so
