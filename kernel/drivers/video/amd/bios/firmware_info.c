#include "amd_internal.h"

/* FirmwareInfo slot 4: v3.4/v3.5 extra firmware reservation at byte 84.
 * v3.5 also describes a protected top-of-FB area at byte 20. They
 * may overlap, so take the larger extent, not their sum.
 * Return 1 for no supported descriptor, -1 for a malformed known one. */
int amd_atom_fw_top(const amd_atom_t *atom,uint64_t *bytes) {
    if(!atom || !bytes)return -1;
    *bytes=0;
    const uint8_t *p;uint16_t n;
    if(amd_atom_data_table(atom,4,&p,&n)<0)return 1;
    if(p[2]!=3 || (p[3]!=4 && p[3]!=5))return 1;
    if(n<88)return -1;
    uint32_t kb=amd_le32(p+84);
    if(p[3]==5 && amd_le32(p+20)>kb)kb=amd_le32(p+20);
    *bytes=(uint64_t)kb<<10;
    return 0;
}
