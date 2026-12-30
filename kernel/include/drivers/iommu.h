#ifndef DRIVERS_IOMMU_H
#define DRIVERS_IOMMU_H

#include <types.h>

#define IOMMU_MAX_UNITS 32

enum iommu_kind { IOMMU_INTEL = 1, IOMMU_AMD };
enum iommu_state {
    IOMMU_DISCOVERED, IOMMU_FIRMWARE_ACTIVE, IOMMU_PASSTHROUGH,
    IOMMU_UNSUPPORTED, IOMMU_FAILED
};

/* Boot-time inventory, immutable after iommu_init(). No isolation guarantee. */
typedef struct iommu_unit {
    enum iommu_kind kind;
    enum iommu_state state;
    uint64_t base;
    uint16_t segment, requester; /* requester is the AMD IOMMU function, not a client */
    uint8_t type, flags;
    uint64_t cap, ecap;          /* Intel CAP/ECAP, AMD EFR if available */
} iommu_unit_t;

void iommu_init(void);
void iommu_poll_events(void);
unsigned iommu_unit_count(void);
const iommu_unit_t *iommu_unit_get(unsigned index);

#endif
