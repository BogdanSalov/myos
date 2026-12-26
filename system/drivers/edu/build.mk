# Drivers are static: one small process each, sharing its code with nothing else
STATIC_PROGRAMS += system/drivers/edu/edu

$(BIN)/system/drivers/edu/edu: $(MUSL_OBJ)/system/drivers/edu/edu.o $(addprefix $(MUSL_ARLIB)/,libdriver.a libsys.a)
