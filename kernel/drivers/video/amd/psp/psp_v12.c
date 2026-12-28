#include "amd_internal.h"

/* PSP v12 (Renoir/Lucienne), MP0 segment 0. Reading a ready response is
 * NOT proof that a firmware-owned ring or TMR may be replaced. */
#define MP0_SEG 0x16000U
static int rd(amd_gpu_t *g,uint32_t reg,uint32_t *out) {
    return amd_soc15_read(g,MP0_SEG,reg,out)<0 || *out==0xffffffffU ? -1:0;
}
void amd_psp_hw_inspect(amd_gpu_t *g) {
    amd_psp_hw_t *s=&g->psp_hw;
    if(s->ring_attempted)return; /* keep ownership/activation result intact */
    *s=(amd_psp_hw_t){.state=AMD_HW_UNAVAILABLE};
    if(g->asic->device!=AMD_DEVICE_LUCIENNE || g->hw_unsafe)return;
    if(rd(g,0x63,&s->bootloader)<0 || rd(g,0x80,&s->mailbox)<0 ||
       rd(g,0x83,&s->wptr)<0 || rd(g,0x85,&s->ring_lo)<0 ||
       rd(g,0x86,&s->ring_hi)<0 || rd(g,0x87,&s->ring_size)<0 ||
       rd(g,0x91,&s->sign_of_life)<0)return;
    s->snapshot_valid=1;
    s->ring_empty=!(s->ring_lo|s->ring_hi|s->ring_size|s->wptr);
    s->state=s->sign_of_life && (s->mailbox&0x8000ffffU)==0x80000000U ?
        AMD_HW_READY:AMD_HW_BUSY;
}
