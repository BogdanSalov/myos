PROGRAMS += system/tests/libtest

$(BIN)/system/tests/libtest: $(addprefix $(MUSL_OBJ)/system/tests/,libtest/libtest.o common/test.o) $(ULIB)/libmyos.so $(ULIB)/libsys.so
