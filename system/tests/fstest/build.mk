PROGRAMS += system/tests/fstest

$(BIN)/system/tests/fstest: $(addprefix $(MUSL_OBJ)/system/tests/,fstest/fstest.o fstest/posix.o fstest/io.o common/test.o) \
	$(ULIB)/libmyos.so $(ULIB)/libsys.so
