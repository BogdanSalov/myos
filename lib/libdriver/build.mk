# libdriver: drivers in user space (driver.h, always linked statically) and their
# clients (driver_client.h). Two libraries of one protocol (driver_ring.h)
$(eval $(call musl_shlib,driver,lib/libdriver/driver.c lib/libdriver/log.c,sys))
$(eval $(call musl_shlib,drvclient,lib/libdriver/client.c,sys))
