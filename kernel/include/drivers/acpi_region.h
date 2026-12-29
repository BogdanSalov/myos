#ifndef ACPI_REGION_H
#define ACPI_REGION_H
#include <drivers/aml.h>
#include <drivers/pci.h>

/* Explicit, kernel-owned region grants. No implicit physical mappings.
 * The owner ensures exclusive access, a live MMIO mapping or PCI device,
 * and serialization of the whole AML evaluation against other users. */
#define ACPI_REGION_WRITE 1u
struct acpi_region_grant {
    const char *path;
    unsigned space;
    unsigned permissions;
    uint64_t base, length;
    volatile void *mmio;
    const pci_dev_t *pci;
};
struct acpi_region_context {
    const struct acpi_region_grant *grants;
    size_t count;
};
int acpi_region_access(void *context, const char *region, unsigned space,
                       uint64_t address, unsigned width, int write,
                       uint64_t *value);
#endif
