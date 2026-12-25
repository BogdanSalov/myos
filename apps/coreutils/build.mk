# The commands are dynamic musl programs (apps/build.mk PROGRAMS)
COREUTILS := ls cat write touch mkdir rm kill env sleep time date uptime proc meminfo cpuinfo echo grep wc head lspci acpi hexdump dmesg mount evtest ping ifconfig route nc host handles netstat wget wifi pcmplay open su passwd useradd id
# Same program under another name (it can check argv[0])
ALIASES := read:cat delete:rm append:write cpuid:cpuinfo umount:mount userdel:useradd whoami:id
PROGRAMS += $(COREUTILS) $(foreach a,$(ALIASES),$(firstword $(subst :, ,$(a))))

CU := $(MUSL_OBJ)/apps/coreutils
$(foreach c,$(COREUTILS),$(eval $(BIN)/$(c): $(CU)/$(c).o))
$(foreach a,$(ALIASES),$(eval $(BIN)/$(firstword $(subst :, ,$(a))): $(CU)/$(lastword $(subst :, ,$(a))).o))
# The /system/libs libraries they use: util.h has the /proc text helpers (libproctext)
$(addprefix $(BIN)/,$(COREUTILS) $(foreach a,$(ALIASES),$(firstword $(subst :, ,$(a))))): $(ULIB)/libproctext.so
$(BIN)/evtest $(BIN)/handles: $(ULIB)/libsys.so
$(BIN)/host $(BIN)/ifconfig $(BIN)/ping $(BIN)/route $(BIN)/wifi: $(ULIB)/libnetd.so $(ULIB)/libsys.so
# wget speaks TLS (lib/libtls, Mbed TLS) and resolves names through netd
$(BIN)/wget: $(ULIB)/libtls.so $(ULIB)/libnetd.so $(ULIB)/libsys.so
$(BIN)/evtest: $(ULIB)/libinput.so
$(BIN)/wifi: $(ULIB)/libvtscreen.so
$(BIN)/su $(BIN)/passwd $(BIN)/useradd $(BIN)/userdel: $(ULIB)/libauth.so $(ULIB)/libsys.so
$(BIN)/open: $(ULIB)/libapp.so $(ULIB)/libsys.so
$(BIN)/env $(BIN)/su $(BIN)/time: $(ULIB)/libmyos.so
