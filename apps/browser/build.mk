PROGRAMS += apps/browser/browser

$(BIN)/apps/browser/browser: $(addprefix $(MUSL_OBJ)/apps/browser/,browser.o view.o ask.o calendar.o fonts.o) \
    $(addprefix $(ULIB)/,libweb.so libgui.so libfontclient.so libinput.so libsys.so)
