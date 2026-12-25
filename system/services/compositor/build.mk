PROGRAMS += system/services/compositor

COMPOSITOR_OBJ := $(patsubst system/services/compositor/%.c,$(MUSL_OBJ)/system/services/compositor/%.o,$(wildcard system/services/compositor/*.c))
$(BIN)/system/services/compositor: $(COMPOSITOR_OBJ) \
	$(ULIB)/libgui.so $(ULIB)/libmyos.so $(ULIB)/libinput.so $(ULIB)/libsys.so $(ULIB)/libseat.so $(ULIB)/libfont.so $(ULIB)/libfontclient.so
