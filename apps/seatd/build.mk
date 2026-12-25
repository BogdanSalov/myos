PROGRAMS += core/seatd

$(BIN)/core/seatd: $(MUSL_OBJ)/apps/seatd/seatd.o $(ULIB)/libmyos.so $(ULIB)/libinput.so $(ULIB)/libsys.so
