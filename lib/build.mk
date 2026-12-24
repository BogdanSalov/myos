USER_LIB_C :=
# These first and in this order: later ones use the variables of the earlier ones
# (musl_shlib, ZLIB_STAMP, PNG_STAMP)
LIB_RULES_FIRST := lib/musl/build.mk lib/libz/build.mk lib/libpng/build.mk
include $(LIB_RULES_FIRST)
include $(filter-out $(LIB_RULES_FIRST),$(sort $(wildcard lib/*/build.mk)))
USER_LIB_OBJ := $(patsubst %.c,$(BUILD)/user/%.o,$(USER_LIB_C))

.SECONDEXPANSION:
$(BUILD)/user/%.o: %.c $$(BUILD_RULES)
	@mkdir -p $(dir $@)
	$(CC) $(USER_CFLAGS) -c $< -o $@

# Objects of programs and libraries built with musl (lib/musl/build.mk)
$(MUSL_OBJ)/%.o: %.c $(MUSL_SPECS) $$(BUILD_RULES)
	@mkdir -p $(dir $@)
	$(MUSL_CC) $(MUSL_CFLAGS) -c $< -o $@

# Shared libraries for /system/libs: the libraries they need are prerequisites (.so),
# so they become DT_NEEDED by their SONAME
ROOTFS_FILES += $(MUSL_SHLIBS)
$(MUSL_SHLIBS): $(MUSL_SPECS)
	@mkdir -p $(dir $@)
	$(MUSL_CC) -shared -s -Wl,-soname,$(notdir $@) -Wl,-z,defs -Wl,-rpath-link,$(ULIB) $(MUSL_LDFLAGS) -o $@ $(filter %.o,$^) $(call so_files,$^)
