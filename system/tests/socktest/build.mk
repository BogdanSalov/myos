PROGRAMS += system/tests/socktest

$(BIN)/system/tests/socktest: $(addprefix $(MUSL_OBJ)/system/tests/,socktest/socktest.o socktest/unix.o socktest/inet.o socktest/netctl.o common/test.o) \
	$(ULIB)/libmyos.so $(ULIB)/libsys.so
