PROGRAMS += system/services/authd

$(BIN)/system/services/authd: $(MUSL_OBJ)/system/services/authd/authd.o $(ULIB)/libauth.so $(ULIB)/libsys.so
