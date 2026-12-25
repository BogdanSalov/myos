PROGRAMS += core/audiod

$(BIN)/core/audiod: $(MUSL_OBJ)/apps/audiod/audiod.o $(ULIB)/libsys.so
