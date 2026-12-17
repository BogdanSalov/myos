USER_LIB_C := 
include $(sort $(wildcard lib/*/build.mk))
USER_LIB_OBJ := $(patsubst %.c,$(BUILD)/user/%.o,$(USER_LIB_C))

.SECONDEXPANSION:
$(BUILD)/user/%.o: %.c $$(BUILD_RULES)
	@mkdir -p $(dir $@)
	$(CC) $(USER_CFLAGS) -c $< -o $@
