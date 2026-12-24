MUSL_PROGRAMS += core/authd

$(BIN)/core/authd: $(MUSL_OBJ)/apps/authd/authd.o $(ULIB)/libauth.so $(ULIB)/libsys.so
