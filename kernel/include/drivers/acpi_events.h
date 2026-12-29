#ifndef ACPI_EVENTS_H
#define ACPI_EVENTS_H
#include <drivers/aml.h>
/* Experimental legacy I/O SCI for a single EC GPE. No mode takeover. */
int acpi_events_start(void);
int acpi_events_pending(void);
void acpi_events_service(const struct aml_region_io *io);
#endif
