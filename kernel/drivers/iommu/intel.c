/* Intel VT-d legacy hardware pass-through bootstrap.
 * The identical context table is shared by all buses because no requester
 * receives a different policy. Neither interrupt remapping nor DMA isolation
 * is enabled. Tables are permanent once exposed to the hardware.
 */
#include <drivers/iommu.h>
#include <arch/x86_64/clock.h>
#include <mm/mm.h>
#include <mm/paging.h>
#include <shared/string.h>
#include <kmsg.h>

#define VTD_CAP       0x08
#define VTD_ECAP      0x10
#define VTD_GCMD      0x18
#define VTD_GSTS      0x1c
#define VTD_RTADDR    0x20
#define VTD_CCMD      0x28
#define VTD_PMEN      0x64
#define VTD_TE        (1u << 31)
#define VTD_SRTP      (1u << 30)
#define VTD_WBF       (1u << 27)
#define VTD_BUSY      (1ULL << 63)
/* Persistent firmware settings that must never be silently cleared. */
#define VTD_OWNED     (VTD_TE | (1u << 29) | (1u << 28) | (1u << 26) | (1u << 25))
#define VTD_CFI       (1u << 23)

static uint32_t rd32(volatile uint8_t *r, unsigned off) {
    return *(volatile uint32_t *)(r + off);
}
static uint64_t rd64(volatile uint8_t *r, unsigned off) {
    return *(volatile uint64_t *)(r + off);
}
static void wr32(volatile uint8_t *r, unsigned off, uint32_t value) {
    *(volatile uint32_t *)(r + off) = value;
}
static void wr64(volatile uint8_t *r, unsigned off, uint64_t value) {
    *(volatile uint64_t *)(r + off) = value;
}

/* Bounded even if the clock has not been calibrated. */
static int wait32(volatile uint8_t *r, unsigned off, uint32_t mask, uint32_t value) {
    uint64_t start = clock_ns();
    for(unsigned i = 0; i < 1000000; i++) {
        if((rd32(r, off) & mask) == value)
            return 0;
        if(clock_ns() - start >= 100 * NSEC_PER_MSEC)
            break;
        asm volatile("pause");
    }
    return -1;
}
static int wait64(volatile uint8_t *r, unsigned off) {
    uint64_t start = clock_ns();
    for(unsigned i = 0; i < 1000000; i++) {
        if(!(rd64(r, off) & VTD_BUSY))
            return 0;
        if(clock_ns() - start >= 100 * NSEC_PER_MSEC)
            break;
        asm volatile("pause");
    }
    return -1;
}

void iommu_vtd_probe(iommu_unit_t *u, int enable) {
    volatile uint8_t *r = vmm_map_mmio(u->base, PAGE_SIZE, 0);
    if(!r || rd32(r, 0) == 0xffffffffu || !(rd32(r, 0) & 0xf0)) {
        u->state = IOMMU_FAILED;
        return;
    }
    u->cap = rd64(r, VTD_CAP);
    u->ecap = rd64(r, VTD_ECAP);
    uint32_t status = rd32(r, VTD_GSTS);
    if((status & VTD_OWNED) ||
       ((u->cap & (3ULL << 5)) && (rd32(r, VTD_PMEN) & ((1u << 31) | 1)))) {
        u->state = IOMMU_FIRMWARE_ACTIVE;
        return;
    }
    if(!enable)
        return;

    unsigned sagaw = (u->cap >> 8) & 31, aw = 0;
    unsigned iotlb = ((u->ecap >> 8) & 0x3ff) * 16;
    /* Require coherent table walks, legacy pass-through and register IOTLB
     * inside the mapped page. No queued invalidations or scalable mode. */
    if(!sagaw || !(u->ecap & 1) || !(u->ecap & (1ULL << 6)) ||
       iotlb < 0x80 || iotlb > PAGE_SIZE - 16) {
        u->state = IOMMU_UNSUPPORTED;
        return;
    }
    for(unsigned i = 0; i < 5; i++)
        if(sagaw & (1u << i))
            aw = i;
    if(wait64(r, VTD_CCMD) || wait64(r, iotlb + 8)) {
        u->state = IOMMU_FAILED;
        return;
    }
    /* Below 4 GiB also satisfies the physical address width of legacy units. */
    void *root_phys = pmm_malloc_contiguous_below(1, 0xffffffffULL);
    void *ctx_phys = pmm_malloc_contiguous_below(1, 0xffffffffULL);
    if(!root_phys || !ctx_phys) {
        if(root_phys) pmm_free(root_phys);
        if(ctx_phys) pmm_free(ctx_phys);
        u->state = IOMMU_FAILED;
        return;
    }
    uint64_t *root = PHYS_TO_VIRT(root_phys), *ctx = PHYS_TO_VIRT(ctx_phys);
    memset(root, 0, PAGE_SIZE);
    memset(ctx, 0, PAGE_SIZE);
    for(unsigned i = 0; i < 256; i++) {
        ctx[i * 2 + 1] = (1ULL << 8) | aw; /* DID 1, largest AGAW */
        ctx[i * 2] = (2ULL << 2) | 1;       /* pass-through, present */
        root[i * 2] = (uint64_t)ctx_phys | 1;
    }
    asm volatile("mfence" ::: "memory");

    /* Preserve compatibility interrupt setting. All other persistent
     * facilities were checked inactive; never take over active firmware. */
    uint32_t cmd = status & VTD_CFI;
    if(u->cap & (1ULL << 4)) {
        wr32(r, VTD_GCMD, cmd | VTD_WBF);
        if(wait32(r, VTD_GSTS, VTD_WBF, 0)) {
            pmm_free(root_phys);
            pmm_free(ctx_phys);
            u->state = IOMMU_FAILED;
            return;
        }
    }
    wr64(r, VTD_RTADDR, (uint64_t)root_phys);
    wr32(r, VTD_GCMD, cmd | VTD_SRTP);
    if(wait32(r, VTD_GSTS, VTD_SRTP, VTD_SRTP))
        goto failed;
    wr64(r, VTD_CCMD, VTD_BUSY | (1ULL << 61));
    if(wait64(r, VTD_CCMD) || ((rd64(r, VTD_CCMD) >> 59) & 3) != 1)
        goto failed;
    uint64_t inv = VTD_BUSY | (1ULL << 60);
    if(u->cap & (1ULL << 55)) inv |= 1ULL << 49;
    if(u->cap & (1ULL << 54)) inv |= 1ULL << 48;
    wr64(r, iotlb + 8, inv);
    if(wait64(r, iotlb + 8) || ((rd64(r, iotlb + 8) >> 57) & 3) != 1)
        goto failed;
    wr32(r, VTD_GCMD, cmd | VTD_TE);
    if(wait32(r, VTD_GSTS, VTD_TE, VTD_TE))
        goto failed;
    u->state = IOMMU_PASSTHROUGH;
    return;

failed:
    /* The hardware may still reference the new tables. Keep them pinned;
     * request translation off and report failure, not successful fallback. */
    wr32(r, VTD_GCMD, cmd);
    if(wait32(r, VTD_GSTS, VTD_TE, 0))
        printk(KERN_ERR "iommu: VT-d at 0x%lx did not acknowledge disable\n", u->base);
    u->state = IOMMU_FAILED;
}
