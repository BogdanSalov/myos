PROGRAMS += apps/procmon/procmon

$(BIN)/apps/procmon/procmon: $(MUSL_OBJ)/apps/procmon/procmon.o $(ULIB)/libgui.so $(ULIB)/libmyos.so $(ULIB)/libinput.so $(ULIB)/libsys.so $(ULIB)/libproctext.so
