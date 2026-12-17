PROGRAMS += core/fontd

$(BIN)/core/fontd: $(BUILD)/user/apps/fontd/fontd.o $(FONTLIB)
