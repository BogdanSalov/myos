# C++ test (systest test_cpp): the C++ library in /system/libs (lib/libcxx/build.mk) and
# MyOS's own libraries called from C++
CXX_PROGRAMS += system/tests/cpptest

$(BIN)/system/tests/cpptest: $(MUSL_OBJ)/system/tests/cpptest/cpptest.o $(MUSL_OBJ)/system/tests/cpptest/headers.o \
	$(ULIB)/libmyos.so $(ULIB)/libsys.so
