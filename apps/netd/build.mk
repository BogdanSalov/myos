PROGRAMS += core/netd

NETD_OBJS := $(patsubst %,$(BUILD)/user/apps/netd/%.o,main service kctl iface dhcp dns wifi store)
$(BIN)/core/netd: $(NETD_OBJS)
