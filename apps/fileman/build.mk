PROGRAMS += apps/fileman/fileman

$(BIN)/apps/fileman/fileman: $(MUSL_OBJ)/apps/fileman/fileman.o $(MUSL_OBJ)/apps/fileman/fileops.o \
	$(ULIB)/libarchive.so.13 $(ULIB)/libgui.so $(ULIB)/libmyos.so $(ULIB)/libinput.so $(ULIB)/libclipboard.so $(ULIB)/libsys.so $(ULIB)/libapp.so

# archive.h
$(MUSL_OBJ)/apps/fileman/fileops.o: $(call port_stamp,libarchive)
