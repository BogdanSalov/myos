PROGRAMS += system/services/seatd

$(BIN)/system/services/seatd: $(MUSL_OBJ)/system/services/seatd/seatd.o $(ULIB)/libmyos.so $(ULIB)/libinput.so $(ULIB)/libsys.so
