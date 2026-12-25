PROGRAMS += system/core/login

$(BIN)/system/core/login: $(MUSL_OBJ)/system/core/login/login.o $(ULIB)/libauth.so $(ULIB)/libmyos.so $(ULIB)/libsys.so
