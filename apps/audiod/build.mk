PROGRAMS += system/services/audiod

$(BIN)/system/services/audiod: $(MUSL_OBJ)/apps/audiod/audiod.o $(ULIB)/libsys.so
