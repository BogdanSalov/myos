#include "amd_internal.h"

/* Renoir-family conservative exclusions. The first 8 MiB is kept
 * for legacy pre-OS/stolen allocations; keep at least the last MiB
 * for PSP runtime database/discovery even when FirmwareInfo is older.
 * These are exclusions, not a claim that the remaining VRAM is free. */
int amd_vram_platform_exclusions(amd_vram_t *v,uint64_t top) {
    const uint64_t low=8ULL<<20,min_top=1ULL<<20;
    if(!v || v->available || v->platform_exclusions_valid)return -1;
    if(top<min_top)top=min_top;
    if(top>~(uint64_t)0-(AMD_GPU_PAGE-1))return -1;
    top=(top+AMD_GPU_PAGE-1)&~(AMD_GPU_PAGE-1);
    if(v->capacity<low || top>v->capacity-low)return -1;
    amd_vram_t tmp=*v;
    if(amd_vram_observe(&tmp,0,low,AMD_VRAM_STOLEN)<0 ||
       amd_vram_observe(&tmp,v->capacity-top,top,AMD_VRAM_PSP_TOP)<0)return -1;
    tmp.firmware_top_bytes=top;tmp.platform_exclusions_valid=1;
    *v=tmp;return 0;
}
