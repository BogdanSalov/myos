PROGRAMS += shell

$(BIN)/shell: $(BUILD)/user/apps/shell/shell.o $(BUILD)/user/apps/shell/desktop.o $(BUILD)/user/apps/shell/desktop_shortcut.o
