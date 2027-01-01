#ifndef MYOS_IOMMU_IVHD_ENTRY_H
#define MYOS_IOMMU_IVHD_ENTRY_H
#include <types.h>
#include <shared/errno.h>

/* AMD IVRS IVHD device entries: fixed 4/8-byte entries, plus the
 * variable-length ACPI HID descriptor in type 40h (22-byte header).
 * Never read UID length before validating the fixed header. */
static inline int ivhd_entry_size(unsigned ivhd_type,const uint8_t *p,unsigned left) {
    if(!left)return -EINVAL;
    unsigned n;
    if(p[0]<0x80)n=4u<<(p[0]>>6);
    else if(p[0]==0xf0 && ivhd_type==0x40){
        if(left<22 || !p[4])return -EINVAL;
        n=22u+p[21];
        if(p[20]>2 || (!p[20] && p[21]) || (p[20]==1 && !p[21]))return -EINVAL;
    }else return -ENOSYS;
    return n<=left?(int)n:-EINVAL;
}
#endif
