PROGRAMS += system/services/audiod

$(BIN)/system/services/audiod: $(addprefix $(MUSL_OBJ)/system/services/audiod/,audiod.o stream.o resample.o output.o) $(ULIB)/libsys.so
