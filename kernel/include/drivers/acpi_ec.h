#ifndef ACPI_EC_H
#define ACPI_EC_H
#include <drivers/aml.h>
/* Thread context, serialized by the ACPI power driver. */
int acpi_ec_bind(const char *path);
int acpi_ec_access(void *context, const char *region, unsigned space,
                   uint64_t address, unsigned width, int write, uint64_t *value);
int acpi_ec_owned(void);
int acpi_ec_query(uint8_t *code);
int acpi_ec_ready(void);
const char *acpi_ec_path(void);
#endif
