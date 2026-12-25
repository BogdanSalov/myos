PROGRAMS += system/services/audiod

$(BIN)/system/services/audiod: $(MUSL_OBJ)/system/services/audiod/audiod.o $(ULIB)/libsys.so
