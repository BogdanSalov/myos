PROGRAMS += core/clipd

$(BIN)/core/clipd: $(MUSL_OBJ)/apps/clipd/clipd.o $(ULIB)/libsys.so
