PROGRAMS += apps/fileman/fileman

$(BIN)/apps/fileman/fileman: $(MUSL_OBJ)/apps/fileman/fileman.o $(MUSL_OBJ)/apps/fileman/fileops.o \
	$(ULIB)/libarchive.so.13 $(ULIB)/libgui.so $(ULIB)/libmyos.so $(ULIB)/libinput.so $(ULIB)/libclipboard.so $(ULIB)/libsys.so $(ULIB)/libapp.so

# Archive headers must exist before compiling on a fresh parallel build.
$(MUSL_OBJ)/apps/fileman/fileops.o: $(libarchive_STAMP)
