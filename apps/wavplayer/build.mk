MUSL_PROGRAMS += wavplayer

$(BIN)/wavplayer: $(MUSL_OBJ)/apps/wavplayer/wavplayer.o $(ULIB)/libgui.so $(ULIB)/libmyos.so $(ULIB)/libinput.so $(ULIB)/libsys.so $(ULIB)/libaudio.so
