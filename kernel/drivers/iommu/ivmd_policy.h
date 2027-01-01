#ifndef MYOS_IOMMU_IVMD_POLICY_H
#define MYOS_IOMMU_IVMD_POLICY_H
#include <types.h>
/* Only unrestricted identity requirements are compatible with the existing
 * default untranslated requesters. A protection restriction is not. */
static inline int ivmd_identity_compatible(unsigned type,unsigned flags,
    unsigned first,unsigned last,uint64_t base,uint64_t size){
    return type>=0x20 && type<=0x22 && flags==7 &&
        (type!=0x22 || first<=last) && size &&
        !((base|size)&4095ULL) && base<(1ULL<<52) &&
        size<=(1ULL<<52)-base;
}
#endif
