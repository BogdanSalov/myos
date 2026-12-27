PROGRAMS += system/tests/proctest

$(BIN)/system/tests/proctest: $(addprefix $(MUSL_OBJ)/system/tests/,proctest/proctest.o proctest/fork.o proctest/exec.o proctest/signals.o proctest/cpu.o proctest/init.o common/test.o) \
	$(ULIB)/libmyos.so $(ULIB)/libsys.so
