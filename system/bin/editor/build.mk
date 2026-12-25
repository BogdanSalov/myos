PROGRAMS += system/bin/editor

$(BIN)/system/bin/editor: $(MUSL_OBJ)/system/bin/editor/editor.o $(ULIB)/libmyos.so $(ULIB)/libvtscreen.so $(ULIB)/libinput.so
