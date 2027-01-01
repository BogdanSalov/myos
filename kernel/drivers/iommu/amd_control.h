#ifndef MYOS_AMD_IOMMU_CONTROL_H
#define MYOS_AMD_IOMMU_CONTROL_H
#include <types.h>

/* AMD 48882: CONTROL 0018h, EFR 0030h, STATUS 2020h.
 * PPR policy bits do not imply ownership of an enabled DMA engine.
 * Preserve only documented inactive policy; never adopt live rings. */
#define AMD_IOMMU_LEGACY_RUN ((1ULL<<3)|(1ULL<<4))
#define AMD_IOMMU_OTHER_RUN ((1ULL<<7)|(1ULL<<8))
static inline uint64_t amd_iommu_passive_control(uint64_t efr) {
    uint64_t mask=(1ULL<<1)|(7ULL<<5)|(15ULL<<8);
    if(efr && efr!=~0ULL) {
        if(efr&(1ULL<<44))mask|=1ULL<<41; /* BlkStopMrkSup/En */
        if(efr&(1ULL<<50))mask|=1ULL<<45; /* EPHSup/En */
    }
    return mask;
}
static inline int amd_iommu_control_idle(uint64_t control,uint64_t status,uint64_t efr) {
    return control!=~0ULL && status!=~0ULL &&
        !(control&~amd_iommu_passive_control(efr)) &&
        !(status&(AMD_IOMMU_LEGACY_RUN|AMD_IOMMU_OTHER_RUN));
}
#endif
