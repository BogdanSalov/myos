PROGRAMS += compositor

COMPOSITOR_OBJ := $(patsubst apps/compositor/%.c,$(MUSL_OBJ)/apps/compositor/%.o,$(wildcard apps/compositor/*.c))
$(BIN)/compositor: $(COMPOSITOR_OBJ) \
	$(ULIB)/libgui.so $(ULIB)/libmyos.so $(ULIB)/libinput.so $(ULIB)/libsys.so $(ULIB)/libseat.so $(ULIB)/libfont.so $(ULIB)/libfontclient.so
