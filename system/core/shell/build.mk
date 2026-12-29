PROGRAMS += system/core/shell

$(BIN)/system/core/shell: $(addprefix $(MUSL_OBJ)/system/core/shell/,shell.o start_state.o desktop.o wallpaper.o screenshot.o panel_applets.o applet_clock.o applet_network.o applet_keyboard.o applet_volume.o applet_battery.o) \
	$(ULIB)/libfileops.so $(ULIB)/libgui.so $(ULIB)/libmyos.so $(ULIB)/libinput.so $(ULIB)/libsys.so $(ULIB)/libnetd.so $(ULIB)/libapp.so $(ULIB)/libimage.so $(ULIB)/libaudio.so $(ULIB)/libpower.so
