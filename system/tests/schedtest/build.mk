PROGRAMS += system/tests/schedtest

$(BIN)/system/tests/schedtest: $(addprefix $(MUSL_OBJ)/system/tests/,schedtest/schedtest.o common/test.o) $(ULIB)/libmyos.so $(ULIB)/libsys.so
