$(SYS)/lib/libdyntest.so: apps/dyntest/libdyntest.c $(SYS)/lib/libc.so $(MUSL_SPECS)
	$(MUSL_CC) -shared -fPIC -O2 -Wall -Werror -s $< -o $@
$(SYS)/lib/libdynplug.so: apps/dyntest/libdynplug.c $(SYS)/lib/libdyntest.so $(MUSL_SPECS)
	$(MUSL_CC) -shared -fPIC -O2 -Wall -Werror -s $< -L$(SYS)/lib -ldyntest $(DYN_RPATH) -o $@
# PIE: loaded at 8 MB like a static-pie; PT_INTERP is MYOS_LDSO (the specs file)
$(BIN)/dyntest: apps/dyntest/dyntest.c $(SYS)/lib/libdyntest.so $(SYS)/lib/libdynplug.so $(MUSL_SPECS)
	@mkdir -p $(dir $@)
	$(MUSL_CC) -fPIE -pie -O2 -Wall -Werror -s $< -L$(SYS)/lib -ldyntest $(DYN_RPATH) -o $@
