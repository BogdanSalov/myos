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
/* The HyperTransport/ordering settings the firmware names for the unit in the
 * flags of its IVHD block, and coherent table walks, which the tables of this
 * driver (ordinary cached memory) need. */
static inline uint64_t amd_iommu_start_control(uint64_t control,unsigned ivhd_flags) {
    const uint64_t named=(1ULL<<1)|(1ULL<<8)|(1ULL<<9)|(1ULL<<11);
    control&=~named;
    if(ivhd_flags&1)control|=1ULL<<1;  /* HtTunEn */
    if(ivhd_flags&2)control|=1ULL<<8;  /* PassPW */
    if(ivhd_flags&4)control|=1ULL<<9;  /* ResPassPW */
    if(ivhd_flags&8)control|=1ULL<<11; /* Isoc */
    return control|(1ULL<<10);
}
/* Device settings of an IVHD entry in a device table entry: system management
 * messages (bits 105:104), and INIT, ExtInt, NMI, LINT0, LINT1 to pass. */
static inline void amd_iommu_device_policy(unsigned flags,uint64_t *dte1,uint64_t *dte2) {
    *dte1=(uint64_t)((flags>>4)&3)<<40;
    *dte2=((uint64_t)(flags&7)<<56)|((uint64_t)((flags>>6)&3)<<62);
}
#endif
