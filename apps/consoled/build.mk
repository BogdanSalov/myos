PROGRAMS += system/services/consoled

$(BIN)/system/services/consoled: $(MUSL_OBJ)/apps/consoled/consoled.o $(ULIB)/libgui.so $(ULIB)/libmyos.so $(ULIB)/libvtscreen.so $(ULIB)/libinput.so $(ULIB)/libseat.so $(ULIB)/libsys.so
