#include "amd_internal.h"

/* ATOM master data table slot 11, VRAM_UsageByFirmware v2.1/v2.2.
 * Flags occupy the top two address bits; the units are KiB. These
 * are advisory reservations, NOT an exhaustive map or transfer of ownership. */
static int hint(amd_vram_t *v,uint32_t addr,uint32_t kb,enum amd_vram_kind kind) {
    unsigned flags=addr>>30;
    if(flags==3)return -1;
    if(!kb || flags==1)return 0; /* no reservation requested */
    return amd_vram_observe(v,(uint64_t)(addr&0x3fffffffU)<<10,(uint64_t)kb<<10,kind);
}
int amd_atom_vram_usage(const amd_atom_t *atom,amd_vram_t *v) {
    if(!atom || !v || v->available || v->atom_usage_valid)return -1;
    const uint8_t *p;uint16_t n;
    if(amd_atom_data_table(atom,11,&p,&n)<0 || n<12 || p[2]!=2 ||
       (p[3]!=1 && p[3]!=2))return -1;
    amd_vram_t tmp=*v;
    if(hint(&tmp,amd_le32(p+4),amd_le16(p+8),AMD_VRAM_FIRMWARE)<0)return -1;
    /* v2.1 supplies driver scratch size but no independent start.
     * v2.2 describes an explicit driver-region hint. */
    if(p[3]==2 && (n<48 ||
       hint(&tmp,amd_le32(p+12),amd_le32(p+16),AMD_VRAM_DRIVER_HINT)<0))return -1;
    tmp.atom_usage_valid=1;*v=tmp;return 0;
}
