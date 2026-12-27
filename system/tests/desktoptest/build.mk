PROGRAMS += system/tests/desktoptest

$(BIN)/system/tests/desktoptest: $(addprefix $(MUSL_OBJ)/system/tests/,desktoptest/desktoptest.o common/test.o) \
	$(ULIB)/libgui.so $(ULIB)/libinput.so $(ULIB)/libclipboard.so $(ULIB)/libmyos.so $(ULIB)/libsys.so
