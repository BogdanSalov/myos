PROGRAMS += system/bin/diag

$(BIN)/system/bin/diag: $(patsubst %.c,$(MUSL_OBJ)/%.o,$(wildcard system/bin/diag/*.c)) $(ULIB)/libmyos.so $(ULIB)/libsys.so
