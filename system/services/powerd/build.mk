PROGRAMS += system/services/powerd

$(BIN)/system/services/powerd: $(addprefix $(MUSL_OBJ)/system/services/powerd/,powerd.o policy.o) $(ULIB)/libsys.so $(ULIB)/libpower.so
