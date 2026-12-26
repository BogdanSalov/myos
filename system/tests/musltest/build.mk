# A test program built with musl, statically: musltest (-static, linked at 8 MB:
# programs of another C library must start at or above it) and musltest-pie
# (-static-pie). systest runs both. libsys from the archive (-I and libsys.a)
OPTIONAL_APPS += $(BIN)/system/tests/musltest $(BIN)/system/tests/musltest-pie
MUSLTEST_FLAGS := -O2 -Wall -Werror -s -I lib/libsys/include
$(BIN)/system/tests/musltest: system/tests/musltest/musltest.c $(MUSL_SPECS) $(LIBSYS)
	$(call begin_step,Programs,Building $@)
	@mkdir -p $(dir $@)
	$(MUSL_CC) -static $(MUSLTEST_FLAGS) -Wl,-Ttext-segment=0x800000 $< $(LIBSYS) -o $@
	$(end_step)
$(BIN)/system/tests/musltest-pie: system/tests/musltest/musltest.c $(MUSL_SPECS) $(LIBSYS)
	$(call begin_step,Programs,Building $@)
	@mkdir -p $(dir $@)
	$(MUSL_CC) -static-pie -fPIE $(MUSLTEST_FLAGS) $< $(LIBSYS) -o $@
	$(end_step)
