PROGRAMS += system/tests/ttytest

$(BIN)/system/tests/ttytest: $(addprefix $(MUSL_OBJ)/system/tests/,ttytest/ttytest.o common/test.o) \
	$(ULIB)/libinput.so $(ULIB)/libvtscreen.so $(ULIB)/libmyos.so $(ULIB)/libsys.so
