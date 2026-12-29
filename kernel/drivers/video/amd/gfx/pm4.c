#include "gfx9.h"

/* Only trusted, kernel-generated memory WRITE_DATA and NOP.
 * No arbitrary register writes or user-provided command submission. */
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
