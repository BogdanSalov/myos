#ifndef ACPI_POWER_H
#define ACPI_POWER_H
#include <proc/info.h>
/* Thread-context snapshot; firmware evaluation serialized and rate limited. */
void acpi_power_supplies(info_buf_t *b);
#endif
