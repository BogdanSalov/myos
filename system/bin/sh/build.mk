# Static: the recovery shell (init= default chain, "single") needs no /system/libs
STATIC_PROGRAMS += system/bin/sh

$(BIN)/system/bin/sh: $(MUSL_OBJ)/system/bin/sh/sh.o $(addprefix $(MUSL_ARLIB)/,libmyos.a libinput.a libsys.a)
