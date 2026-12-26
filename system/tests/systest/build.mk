PROGRAMS += system/tests/systest

# The Wi-Fi tests compile selected driver modules in userspace: with the kernel's
# private headers, whose string functions don't have the standard prototypes
SYSTEST_WIFI := $(addprefix $(MUSL_OBJ)/kernel/drivers/net/mt7921e_,crypto.o ccmp.o ccmp_frame.o wpa2.o link.o tx.o \
	assoc.o mcu_sta.o resources.o net.o)
$(SYSTEST_WIFI): private MUSL_CFLAGS += -ffreestanding -fno-builtin -I kernel/include
$(MUSL_OBJ)/kernel/drivers/net/mt7921e_resources.o: private MUSL_CFLAGS += -DMT7921E_RESOURCES_TEST
$(MUSL_OBJ)/system/tests/systest/wpa2.o: private MUSL_CFLAGS += -I kernel/include

$(BIN)/system/tests/systest: $(addprefix $(MUSL_OBJ)/system/tests/systest/,systest.o threads.o kobjects.o ports.o tasks.o subjects.o drivers.o audio.o wpa2.o) $(SYSTEST_WIFI) \
	$(addprefix $(ULIB)/,libgui.so libmyos.so libinput.so libseat.so libvtscreen.so libproctext.so libauth.so libclipboard.so libdrvclient.so libaudio.so libsys.so)
