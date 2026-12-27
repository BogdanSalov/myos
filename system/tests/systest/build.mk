PROGRAMS += system/tests/systest

$(BIN)/system/tests/systest: $(MUSL_OBJ)/system/tests/systest/systest.o $(ULIB)/libmyos.so $(ULIB)/libsys.so
