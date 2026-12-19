COREUTILS := ls cat write touch mkdir rm kill env sleep time date uptime proc meminfo cpuinfo echo grep wc head lspci acpi hexdump dmesg mount evtest ping ifconfig route nc host handles netstat wget wifi pcmplay open
# Same program under another name (it can check argv[0])
ALIASES := read:cat delete:rm append:write cpuid:cpuinfo umount:mount
PROGRAMS += $(COREUTILS) $(foreach a,$(ALIASES),$(firstword $(subst :, ,$(a))))

$(foreach c,$(COREUTILS),$(eval $(BIN)/$(c): $(BUILD)/user/apps/coreutils/$(c).o))
# wget speaks TLS (lib/libtls, Mbed TLS)
$(BIN)/wget: $(TLSLIB)
$(foreach a,$(ALIASES),$(eval $(BIN)/$(firstword $(subst :, ,$(a))): $(BUILD)/user/apps/coreutils/$(lastword $(subst :, ,$(a))).o))
