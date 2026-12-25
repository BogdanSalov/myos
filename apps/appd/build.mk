PROGRAMS += system/services/appd

$(BIN)/system/services/appd: $(MUSL_OBJ)/apps/appd/appd.o $(ULIB)/libapp.so $(ULIB)/libmyos.so $(ULIB)/libauth.so $(ULIB)/libsys.so
