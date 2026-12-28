PROGRAMS += system/tests/webtest/webtest

$(BIN)/system/tests/webtest/webtest: $(MUSL_OBJ)/system/tests/webtest/main.o $(ULIB)/libweb.so $(ULIB)/libgd_rgba.so
