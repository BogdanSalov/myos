PROGRAMS += apps/browser/browser

$(BIN)/apps/browser/browser: $(addprefix $(MUSL_OBJ)/apps/browser/,browser.o navigation.o loader.o document_view.o forms_view.o) \
    $(ULIB)/libweb.so $(ULIB)/libgui.so $(ULIB)/libmyos.so $(ULIB)/libinput.so $(ULIB)/libsys.so
