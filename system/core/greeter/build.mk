PROGRAMS += system/core/greeter

$(BIN)/system/core/greeter: $(addprefix $(MUSL_OBJ)/system/core/,greeter/greeter.o greeter/screen.o shell/wallpaper.o) \
	$(ULIB)/libauth.so $(ULIB)/libgui.so $(ULIB)/libinput.so $(ULIB)/libimage.so $(ULIB)/libmyos.so $(ULIB)/libsys.so
