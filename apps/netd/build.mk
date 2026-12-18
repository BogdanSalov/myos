PROGRAMS += core/netd

$(BIN)/core/netd: $(BUILD)/user/apps/netd/netd.o $(BUILD)/user/apps/netd/dhcp.o $(BUILD)/user/apps/netd/dns.o $(BUILD)/user/apps/netd/wifi.o
