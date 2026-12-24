PROGRAMS += systest

# The Wi-Fi tests compile selected driver modules in userspace.
$(BUILD)/user/kernel/drivers/net/%.o: private USER_CFLAGS += -I kernel/include
$(BUILD)/user/apps/systest/wpa2.o: private USER_CFLAGS += -I kernel/include

$(BUILD)/user/kernel/drivers/net/mt7921e_resources.o: kernel/drivers/net/mt7921e_resources.c $(CONFIG_MK)
	@mkdir -p $(dir $@)
	$(CC) $(USER_CFLAGS) -DMT7921E_RESOURCES_TEST -c $< -o $@
$(BIN)/systest: $(BUILD)/user/apps/systest/systest.o \
	$(BUILD)/user/apps/systest/threads.o \
	$(BUILD)/user/apps/systest/kobjects.o \
	$(BUILD)/user/apps/systest/tasks.o \
	$(BUILD)/user/apps/systest/subjects.o \
	$(BUILD)/user/apps/systest/wpa2.o \
	$(BUILD)/user/kernel/drivers/net/mt7921e_crypto.o \
	$(BUILD)/user/kernel/drivers/net/mt7921e_ccmp.o \
	$(BUILD)/user/kernel/drivers/net/mt7921e_ccmp_frame.o \
	$(BUILD)/user/kernel/drivers/net/mt7921e_wpa2.o \
	$(BUILD)/user/kernel/drivers/net/mt7921e_tx.o \
	$(BUILD)/user/kernel/drivers/net/mt7921e_assoc.o \
	$(BUILD)/user/kernel/drivers/net/mt7921e_mcu_sta.o \
	$(BUILD)/user/kernel/drivers/net/mt7921e_resources.o \
	$(BUILD)/user/kernel/drivers/net/mt7921e_net.o
