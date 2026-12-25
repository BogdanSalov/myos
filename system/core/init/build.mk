# Static: pid 1 must start from any disk, before /system/libs can be relied on
STATIC_PROGRAMS += system/core/init

$(BIN)/system/core/init: $(MUSL_OBJ)/system/core/init/init.o $(addprefix $(MUSL_ARLIB)/,libmyos.a libproctext.a libsys.a)
