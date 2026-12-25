PROGRAMS += system/services/compositor

$(BIN)/system/services/compositor: $(addprefix $(MUSL_OBJ)/system/services/compositor/,compositor.o compositor_client.o compositor_window.o \
	compositor_scene.o compositor_damage.o compositor_render.o) \
	$(ULIB)/libgui.so $(ULIB)/libmyos.so $(ULIB)/libinput.so $(ULIB)/libsys.so $(ULIB)/libseat.so $(ULIB)/libfont.so $(ULIB)/libfontclient.so
