PROGRAMS += apps/settings/settings

$(BIN)/apps/settings/settings: $(MUSL_OBJ)/apps/settings/settings.o $(ULIB)/libgui.so $(ULIB)/libauth.so $(ULIB)/libsys.so
