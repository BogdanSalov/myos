PROGRAMS += system/tests/devtest

$(BIN)/system/tests/devtest: $(addprefix $(MUSL_OBJ)/system/tests/,devtest/devtest.o devtest/input.o devtest/drivers.o devtest/audio.o common/test.o) \
	$(ULIB)/libinput.so $(ULIB)/libseat.so $(ULIB)/libdrvclient.so $(ULIB)/libaudio.so $(ULIB)/libmyos.so $(ULIB)/libsys.so
