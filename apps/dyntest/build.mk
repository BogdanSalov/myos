# Dynamic linking test (systest test_dynamic): dyntest (PIE) needs libdyntest.so and
# dlopens libdynplug.so (which needs libdyntest.so), both in /system/libs
ROOTFS_FILES += $(ULIB)/libdyntest.so $(ULIB)/libdynplug.so
OPTIONAL_APPS += $(BIN)/dyntest
$(ULIB)/libdyntest.so: apps/dyntest/libdyntest.c $(MUSL_SPECS) $(ROOTFS)$(MUSL_LDSO)
	@mkdir -p $(dir $@)
	$(MUSL_CC) -shared -fPIC -O2 -Wall -Werror -s -Wl,-soname,libdyntest.so $< -o $@
$(ULIB)/libdynplug.so: apps/dyntest/libdynplug.c $(ULIB)/libdyntest.so $(MUSL_SPECS)
	$(MUSL_CC) -shared -fPIC -O2 -Wall -Werror -s -Wl,-soname,libdynplug.so $< $(ULIB)/libdyntest.so -o $@
$(BIN)/dyntest: apps/dyntest/dyntest.c $(ULIB)/libdyntest.so $(ULIB)/libdynplug.so $(MUSL_SPECS)
	@mkdir -p $(dir $@)
	$(MUSL_CC) -fPIE -pie -O2 -Wall -Werror -s $< $(ULIB)/libdyntest.so -o $@
