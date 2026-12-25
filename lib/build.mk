# These first and in this order: later ones use the variables of the earlier ones
# (musl_shlib, ZLIB_STAMP, PNG_STAMP)
LIB_RULES_FIRST := lib/musl/build.mk lib/libz/build.mk lib/libpng/build.mk
include $(LIB_RULES_FIRST)
include $(filter-out $(LIB_RULES_FIRST),$(sort $(wildcard lib/*/build.mk)))

.SECONDEXPANSION:
# Objects of programs and libraries (lib/musl/build.mk)
$(MUSL_OBJ)/%.o: %.c $(MUSL_SPECS) $$(BUILD_RULES)
	@mkdir -p $(dir $@)
	$(MUSL_CC) $(MUSL_CFLAGS) -c $< -o $@

# Shared libraries for /system/libs: the libraries they need are prerequisites (.so),
# so they become DT_NEEDED by their SONAME
ROOTFS_FILES += $(MUSL_SHLIBS)
$(MUSL_SHLIBS): $(MUSL_SPECS)
	@mkdir -p $(dir $@)
	$(MUSL_CC) -shared -s -Wl,-soname,$(notdir $@) -Wl,-z,defs -Wl,-rpath-link,$(ULIB) $(MUSL_LDFLAGS) -o $@ $(filter %.o,$^) $(call so_files,$^)

# The same objects for static programs; an archive is made only when one needs it
$(MUSL_ARCHIVES):
	@mkdir -p $(dir $@)
	@rm -f $@
	$(AR) rcs $@ $(filter %.o,$^)
