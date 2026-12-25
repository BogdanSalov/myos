PROGRAMS += apps/wavplayer/wavplayer

$(BIN)/apps/wavplayer/wavplayer: $(MUSL_OBJ)/apps/wavplayer/wavplayer.o $(ULIB)/libgui.so $(ULIB)/libmyos.so $(ULIB)/libinput.so $(ULIB)/libsys.so $(ULIB)/libaudio.so
