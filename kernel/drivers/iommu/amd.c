/* AMD-Vi read-only hardware probe. IVRS scopes, aliasing and DTE/command
 * queue ownership must be implemented before taking control of this unit. */
#include <drivers/iommu.h>
#include <mm/paging.h>

void iommu_amd_probe(iommu_unit_t *u) {
    volatile uint8_t *r = vmm_map_mmio(u->base, PAGE_SIZE, 0);
    if(!r) {
        u->state = IOMMU_FAILED;
        return;
    }
    uint64_t control = *(volatile uint64_t *)(r + 0x18);
    if(control == ~0ULL) {
        u->state = IOMMU_FAILED;
        return;
    }
    u->cap = control; /* raw control snapshot, not an Intel-style CAP */
    if(u->type != 0x10)
        u->ecap = *(volatile uint64_t *)(r + 0x30); /* extended features */
    if(control & 1)
        u->state = IOMMU_FIRMWARE_ACTIVE;
}
