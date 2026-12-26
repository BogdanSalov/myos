PROGRAMS += apps/music/music

$(BIN)/apps/music/music: $(patsubst %.c,$(MUSL_OBJ)/%.o,$(wildcard apps/music/*.c)) \
	$(ULIB)/libgui.so $(ULIB)/libmyos.so $(ULIB)/libinput.so $(ULIB)/libsys.so \
	$(ULIB)/libaudio.so $(ULIB)/libmedia.so $(ULIB)/libimage.so
