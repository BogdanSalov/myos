PROGRAMS += system/tests/guitest

$(BIN)/system/tests/guitest: $(MUSL_OBJ)/apps/guitest/guitest.o $(ULIB)/libgui.so $(ULIB)/libmyos.so $(ULIB)/libinput.so $(ULIB)/libsys.so
