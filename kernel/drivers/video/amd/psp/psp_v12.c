#include "amd_internal.h"
#include "psp_regs.h"

/* PSP12 MP0 segment 0. Always sample every register even when one fails.
 * Bootloader status is informational once the secure OS is posted.
 * Unknown ring pointers, descriptor or mailbox never authorize writes. */
static void sample(amd_gpu_t *g,amd_psp_hw_t *s,unsigned slot,uint32_t reg,uint32_t *out) {
    uint32_t bit=AMD_PSP_REG_BIT(slot);
    if(amd_soc15_read(g,AMD_PSP_MP0_SEG,reg,out)<0)return;
    s->read_mask|=bit;
    if(*out==0xffffffffU)s->invalid_mask|=bit;
}
static int unchanged(amd_gpu_t *g,uint32_t reg,uint32_t expected) {
    uint32_t value;
    return amd_soc15_read(g,AMD_PSP_MP0_SEG,reg,&value)==0 && value==expected;
}
/* Sign of life is a heartbeat, not a static ring descriptor. */
static int alive(amd_gpu_t *g) {
    uint32_t v;
    return amd_soc15_read(g,AMD_PSP_MP0_SEG,AMD_PSP_MSG_SOL,&v)==0 &&
           v && v!=0xffffffffU;
}
void amd_psp_hw_inspect(amd_gpu_t *g) {
    if(!g)return;
    amd_psp_hw_t *s=&g->psp_hw;
    if(s->ring_attempted)return;
    *s=(amd_psp_hw_t){.state=AMD_HW_UNAVAILABLE};
    if(!g->asic || g->asic->device!=AMD_DEVICE_LUCIENNE || g->hw_unsafe)return;
    sample(g,s,AMD_PSP_REG_BOOT,AMD_PSP_MSG_BOOT,&s->bootloader);
    sample(g,s,AMD_PSP_REG_CMD,AMD_PSP_MSG_CMD,&s->mailbox);
    sample(g,s,AMD_PSP_REG_WPTR,AMD_PSP_MSG_WPTR,&s->wptr);
    sample(g,s,AMD_PSP_REG_RPTR,AMD_PSP_MSG_RPTR,&s->rptr);
    sample(g,s,AMD_PSP_REG_BASE_LO,AMD_PSP_MSG_BASE_LO,&s->ring_lo);
    sample(g,s,AMD_PSP_REG_BASE_HI,AMD_PSP_MSG_BASE_HI,&s->ring_hi);
    sample(g,s,AMD_PSP_REG_SIZE,AMD_PSP_MSG_SIZE,&s->ring_size);
    sample(g,s,AMD_PSP_REG_SOL,AMD_PSP_MSG_SOL,&s->sign_of_life);
    if(((s->read_mask & ~s->invalid_mask)&AMD_PSP_REQUIRED_MASK)!=AMD_PSP_REQUIRED_MASK)return;
    s->snapshot_valid=1;
    s->stable=unchanged(g,AMD_PSP_MSG_CMD,s->mailbox) &&
        unchanged(g,AMD_PSP_MSG_WPTR,s->wptr) &&
        (!((s->read_mask&~s->invalid_mask)&AMD_PSP_REG_BIT(AMD_PSP_REG_RPTR)) ||
         unchanged(g,AMD_PSP_MSG_RPTR,s->rptr)) &&
        unchanged(g,AMD_PSP_MSG_BASE_LO,s->ring_lo) &&
        unchanged(g,AMD_PSP_MSG_BASE_HI,s->ring_hi) &&
        unchanged(g,AMD_PSP_MSG_SIZE,s->ring_size) &&
        alive(g) &&
        unchanged(g,AMD_PSP_MSG_CMD,s->mailbox);
    /* PSP12 KM protocol uses C2PMSG_67 for producer publication.
     * C2PMSG_68 is supplemental: an available nonzero value still vetoes. */
    s->ring_empty=s->stable && !(s->ring_lo|s->ring_hi|s->ring_size|s->wptr) &&
        (!((s->read_mask&~s->invalid_mask)&AMD_PSP_REG_BIT(AMD_PSP_REG_RPTR)) || !s->rptr);
    s->state=s->stable && s->sign_of_life &&
        (s->mailbox&0x8000ffffU)==0x80000000U ? AMD_HW_READY:AMD_HW_BUSY;
}
