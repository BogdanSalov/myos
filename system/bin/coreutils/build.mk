# The commands are dynamic musl programs (apps/build.mk PROGRAMS)
COREUTILS := ls cat write touch mkdir rm ln kill env sleep time date uptime proc meminfo cpuinfo echo grep wc head lspci acpi hexdump dmesg mount evtest ping ifconfig route nc host handles netstat wget wifi pcmplay open su passwd useradd id lsdev
# Same program under another name (it can check argv[0])
ALIASES := read:cat delete:rm append:write cpuid:cpuinfo umount:mount userdel:useradd userrename:useradd whoami:id
PROGRAMS += $(addprefix system/bin/,$(COREUTILS) $(foreach a,$(ALIASES),$(firstword $(subst :, ,$(a)))))

SYSBIN := $(BIN)/system/bin
CU := $(MUSL_OBJ)/system/bin/coreutils
$(foreach c,$(COREUTILS),$(eval $(SYSBIN)/$(c): $(CU)/$(c).o))
$(foreach a,$(ALIASES),$(eval $(SYSBIN)/$(firstword $(subst :, ,$(a))): $(CU)/$(lastword $(subst :, ,$(a))).o))
# The /system/libs libraries they use. First the ones that ask the system object (util.h system_info, system_list)
$(addprefix $(SYSBIN)/,acpi dmesg handles lsdev lspci meminfo mount umount proc uptime): $(ULIB)/libmyos.so $(ULIB)/libsys.so
$(SYSBIN)/evtest: $(ULIB)/libsys.so
$(SYSBIN)/host $(SYSBIN)/ifconfig $(SYSBIN)/netstat $(SYSBIN)/ping $(SYSBIN)/route $(SYSBIN)/wifi: $(ULIB)/libnetd.so $(ULIB)/libsys.so
# wget speaks TLS (lib/libtls, Mbed TLS) and resolves names through netd
$(SYSBIN)/wget: $(ULIB)/libtls.so $(ULIB)/libnetd.so $(ULIB)/libsys.so
$(SYSBIN)/lsdev: $(ULIB)/libdrvclient.so
$(SYSBIN)/evtest: $(ULIB)/libinput.so
$(SYSBIN)/wifi: $(ULIB)/libvtscreen.so
$(SYSBIN)/su $(SYSBIN)/passwd $(SYSBIN)/useradd $(SYSBIN)/userdel $(SYSBIN)/userrename: $(ULIB)/libauth.so $(ULIB)/libsys.so
$(SYSBIN)/open: $(ULIB)/libapp.so $(ULIB)/libsys.so
$(SYSBIN)/env $(SYSBIN)/su $(SYSBIN)/time: $(ULIB)/libmyos.so
$(SYSBIN)/pcmplay: $(ULIB)/libmedia.so $(ULIB)/libaudio.so $(ULIB)/libsys.so
