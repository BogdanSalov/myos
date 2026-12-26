PROGRAMS += system/services/fontd

$(BIN)/system/services/fontd: $(MUSL_OBJ)/system/services/fontd/fontd.o $(ULIB)/libgui.so $(ULIB)/libsys.so
