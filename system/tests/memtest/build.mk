PROGRAMS += system/tests/memtest

$(BIN)/system/tests/memtest: $(addprefix $(MUSL_OBJ)/system/tests/,memtest/memtest.o common/test.o) $(ULIB)/libmyos.so $(ULIB)/libsys.so
