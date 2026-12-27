PROGRAMS += system/tests/threadtest

$(BIN)/system/tests/threadtest: $(addprefix $(MUSL_OBJ)/system/tests/,threadtest/threadtest.o threadtest/threads.o common/test.o) $(ULIB)/libmyos.so $(ULIB)/libsys.so
