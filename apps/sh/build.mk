# Static: the recovery shell (init= default chain, "single") needs no /system/libs
STATIC_PROGRAMS += sh

$(BIN)/sh: $(MUSL_OBJ)/apps/sh/sh.o $(addprefix $(MUSL_ARLIB)/,libmyos.a libinput.a libsys.a)
