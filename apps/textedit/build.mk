PROGRAMS += apps/textedit/textedit

$(BIN)/apps/textedit/textedit: $(MUSL_OBJ)/apps/textedit/textedit.o $(ULIB)/libgui.so $(ULIB)/libmyos.so $(ULIB)/libinput.so $(ULIB)/libsys.so
