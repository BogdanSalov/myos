PROGRAMS += system/services/netd

NETD_OBJS := $(patsubst %,$(MUSL_OBJ)/system/services/netd/%.o,main service kctl iface dhcp dns wifi online store)
$(BIN)/system/services/netd: $(NETD_OBJS) $(ULIB)/libnetd.so $(ULIB)/libsys.so
