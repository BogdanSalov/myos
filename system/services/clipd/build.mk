PROGRAMS += system/services/clipd

$(BIN)/system/services/clipd: $(MUSL_OBJ)/system/services/clipd/clipd.o $(ULIB)/libsys.so
