MUSL_PROGRAMS += procmon

$(BIN)/procmon: $(MUSL_OBJ)/apps/procmon/procmon.o $(ULIB)/libgui.so $(ULIB)/libmyos.so $(ULIB)/libinput.so $(ULIB)/libsys.so $(ULIB)/libproctext.so
