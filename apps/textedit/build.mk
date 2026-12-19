MUSL_PROGRAMS += textedit

$(BIN)/textedit: $(MUSL_OBJ)/apps/textedit/textedit.o $(ULIB)/libgui.so $(ULIB)/libmyos.so $(ULIB)/libinput.so $(ULIB)/libsys.so
