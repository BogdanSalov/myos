PROGRAMS += system/tests/fsbench

$(BIN)/system/tests/fsbench: $(MUSL_OBJ)/system/tests/fsbench/fsbench.o $(ULIB)/libmyos.so $(ULIB)/libsys.so
