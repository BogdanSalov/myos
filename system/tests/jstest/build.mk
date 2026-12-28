PROGRAMS += system/tests/jstest/jstest
$(MUSL_OBJ)/system/tests/jstest/main.o: $(call port_stamp,quickjs)
$(BIN)/system/tests/jstest/jstest: $(MUSL_OBJ)/system/tests/jstest/main.o $(ULIB)/libquickjs.so.0
