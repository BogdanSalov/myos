PROGRAMS += core/appd

$(BIN)/core/appd: $(MUSL_OBJ)/apps/appd/appd.o $(ULIB)/libapp.so $(ULIB)/libauth.so $(ULIB)/libsys.so
