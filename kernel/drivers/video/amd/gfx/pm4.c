#include "gfx9.h"

/* Kernel-generated PM4 packets. No arbitrary register writes or public
 * user-provided command submission interface. */
int amd_pm4_init(amd_pm4_t *p,uint32_t *words,unsigned capacity) {
    if(!p || !words || !capacity || capacity>1024)return -1;
    *p=(amd_pm4_t){.words=words,.capacity=capacity};return 0;
}
static int room(const amd_pm4_t *p,unsigned count) {
    return p && p->words && p->used<=p->capacity && count<=p->capacity-p->used;
}
int amd_pm4_write32(amd_pm4_t *p,uint64_t va,uint32_t value) {
    if(!room(p,5) || !va || (va&3U) || va>(1ULL<<47)-4)return -1;
    uint32_t a[]={0xc0033700U,0x00100500U,(uint32_t)va,(uint32_t)(va>>32),value};
    for(unsigned i=0;i<5;i++)p->words[p->used++]=a[i];
    return 0;
}
int amd_pm4_pad(amd_pm4_t *p,unsigned align) {
    if(!room(p,0) || !align || align>1024 || (align&(align-1)))return -1;
    unsigned count=(-p->used)&(align-1);
    if(!room(p,count))return -1;
    /* PACKET2: single DWORD NOP. */
    while(count--)p->words[p->used++]=0x80000000U;
    return 0;
}

/* RELEASE_MEM: flush/invalidate data and metadata, then store a 64-bit
 * fence. No interrupt routing is required for a polled completion. */
int amd_pm4_release64(amd_pm4_t *p,uint64_t va,uint64_t sequence) {
    if(!room(p,8) || !va || (va&7U) || va>(1ULL<<47)-8 || !sequence)return -1;
    const uint32_t event=20U|(5U<<8)|(1U<<15)|(1U<<16)|(1U<<17)|(1U<<21);
    const uint32_t a[]={0xc0064900U,event,2U<<29,(uint32_t)va,(uint32_t)(va>>32),
                        (uint32_t)sequence,(uint32_t)(sequence>>32),0};
    for(unsigned i=0;i<8;i++)p->words[p->used++]=a[i];
    return 0;
}
/* GPU-side equality wait. A scheduler must guarantee producer progress;
 * never expose an unrestricted WAIT_REG_MEM to userspace. */
int amd_pm4_wait32(amd_pm4_t *p,uint64_t va,uint32_t value) {
    if(!room(p,7) || !va || (va&3U) || va>(1ULL<<47)-4)return -1;
    const uint32_t a[]={0xc0053c00U,0x13U,(uint32_t)va,(uint32_t)(va>>32),
                        value,0xffffffffU,4U};
    for(unsigned i=0;i<7;i++)p->words[p->used++]=a[i];
    return 0;
}
/* MEC indirect buffer in a selected GPU VMID. Kernel ring owner is
 * responsible for assigning VMID, pinning the IB and ordering VM flush. */
int amd_pm4_ib(amd_pm4_t *p,uint64_t va,unsigned dwords,unsigned vmid) {
    if(!room(p,4) || !va || (va&3U) || !dwords || dwords>0xfffffU ||
       vmid>15 || va>=(1ULL<<47) || (uint64_t)dwords*4>(1ULL<<47)-va)return -1;
    const uint32_t a[]={0xc0023f00U,(uint32_t)va,(uint32_t)(va>>32),
                        dwords|(1U<<23)|(vmid<<24)};
    for(unsigned i=0;i<4;i++)p->words[p->used++]=a[i];
    return 0;
}
