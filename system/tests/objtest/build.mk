PROGRAMS += system/tests/objtest

$(BIN)/system/tests/objtest: $(addprefix $(MUSL_OBJ)/system/tests/,objtest/objtest.o objtest/handles.o objtest/kobjects.o objtest/ports.o objtest/events.o objtest/tasks.o objtest/subjects.o common/test.o) \
	$(ULIB)/libauth.so $(ULIB)/libclipboard.so $(ULIB)/libmyos.so $(ULIB)/libsys.so
