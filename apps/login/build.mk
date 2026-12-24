MUSL_PROGRAMS += core/login

$(BIN)/core/login: $(MUSL_OBJ)/apps/login/login.o $(ULIB)/libauth.so $(ULIB)/libsys.so
