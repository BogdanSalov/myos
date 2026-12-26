# Dynamic linking test (systest test_dynamic): dyntest (PIE) needs libdyntest.so and
# dlopens libdynplug.so (which needs libdyntest.so), both in /system/libs. Also decodes a
# PNG with libimage.so, which brings in libpng16.so.16 and libz.so.1
ROOTFS_FILES += $(ULIB)/libdyntest.so $(ULIB)/libdynplug.so
OPTIONAL_APPS += $(BIN)/system/tests/dyntest
$(ULIB)/libdyntest.so: system/tests/dyntest/libdyntest.c $(MUSL_SPECS) $(ROOTFS)$(MUSL_LDSO)
	$(call begin_step,Programs,Building $@)
	@mkdir -p $(dir $@)
	$(MUSL_CC) -shared -fPIC -O2 -Wall -Werror -s -Wl,-soname,libdyntest.so $< -o $@
	$(end_step)
$(ULIB)/libdynplug.so: system/tests/dyntest/libdynplug.c $(ULIB)/libdyntest.so $(MUSL_SPECS)
	$(call begin_step,Programs,Building $@)
	$(MUSL_CC) -shared -fPIC -O2 -Wall -Werror -s -Wl,-soname,libdynplug.so $< $(ULIB)/libdyntest.so -o $@
	$(end_step)
$(BIN)/system/tests/dyntest: system/tests/dyntest/dyntest.c $(ULIB)/libdyntest.so $(ULIB)/libimage.so $(ULIB)/libdynplug.so $(MUSL_SPECS)
	$(call begin_step,Programs,Building $@)
	@mkdir -p $(dir $@)
	$(MUSL_CC) -fPIE -pie -O2 -Wall -Werror -s -I lib/libimage/include -Wl,-rpath-link,$(ULIB) \
		$< $(ULIB)/libdyntest.so $(ULIB)/libimage.so -o $@
	$(end_step)
