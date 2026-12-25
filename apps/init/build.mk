# Static: pid 1 must start from any disk, before /system/libs can be relied on
STATIC_PROGRAMS += core/init

$(BIN)/core/init: $(MUSL_OBJ)/apps/init/init.o $(addprefix $(MUSL_ARLIB)/,libmyos.a libproctext.a libsys.a)
