#ifndef ACPI_DEVICES_H
#define ACPI_DEVICES_H
#include <drivers/aml.h>
int acpi_device_eval(const char *device, const char *name,
                     const struct aml_region_io *io, struct aml_value *v);
int acpi_device_is(const char *device, const char *hid, uint32_t eisa);
int acpi_device_status(const char *device, const struct aml_region_io *io,
                       uint64_t *status);
#endif
