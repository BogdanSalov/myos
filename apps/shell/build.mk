PROGRAMS += shell

$(BIN)/shell: $(BUILD)/user/apps/shell/shell.o $(BUILD)/user/apps/shell/desktop.o $(BUILD)/user/apps/shell/desktop_shortcut.o \
	$(addprefix $(BUILD)/user/apps/shell/,panel_applets.o applet_clock.o applet_network.o)
