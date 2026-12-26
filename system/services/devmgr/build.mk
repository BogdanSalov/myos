PROGRAMS += system/services/devmgr

$(BIN)/system/services/devmgr: $(MUSL_OBJ)/system/services/devmgr/devmgr.o $(ULIB)/libmyos.so $(ULIB)/libsys.so
