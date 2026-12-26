PROGRAMS += system/services/consoled

$(BIN)/system/services/consoled: $(MUSL_OBJ)/system/services/consoled/consoled.o $(ULIB)/libgui.so $(ULIB)/libmyos.so $(ULIB)/libvtscreen.so $(ULIB)/libinput.so $(ULIB)/libseat.so $(ULIB)/libauth.so $(ULIB)/libsys.so
