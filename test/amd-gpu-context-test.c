#include "../kernel/drivers/video/amd/amd_internal.h"
#include "core/timeout.h"
#define CHECK(x) do {if(!(x)) return __LINE__;}while(0)
static uint64_t now;
uint64_t amd_now_ns(void){return now;}
static uint32_t ctrl, r[6];
static unsigned writes, fail_disable, enabled, tlb_calls;
static const amd_hub_regs_t *h=&amd_gfxhub_v1;
static int index_of(uint32_t reg) {
    unsigned n=AMD_TEST_VMID*2;
    uint32_t a[]={h->pt_base0+n,h->pt_base0+n+1,h->pt_start0+n,
                  h->pt_start0+n+1,h->pt_end0+n,h->pt_end0+n+1};
    for(int i=0;i<6;i++) if(a[i]==reg)return i;
    return -1;
}
int amd_soc15_read(const amd_gpu_t *g,uint32_t base,uint32_t reg,uint32_t *v) {
    (void)g;
    if(base!=h->base)return -1;
    if(reg>=h->context0 && reg<h->context0+16){
        *v=reg==h->context0+AMD_TEST_VMID?ctrl:0;return 0;
    }
    int i=index_of(reg);if(i<0)return -1;*v=r[i];return 0;
}
int amd_soc15_write(const amd_gpu_t *g,uint32_t base,uint32_t reg,uint32_t v) {
    (void)g;
    if(base!=h->base)return -1;
    writes++;
    if(reg==h->context0+AMD_TEST_VMID){
        if(!v && fail_disable)return -1;
        ctrl=v;if(v&1)enabled++;return 0;
    }
    int i=index_of(reg);if(i<0)return -1;r[i]=v;return 0;
}
enum amd_hw_status amd_tlb_invalidate_test(amd_gpu_t *g,const amd_hub_regs_t *hub){
    (void)g;(void)hub;tlb_calls++;return AMD_HW_READY;
}
int main(void){
    amd_gpu_t g={0};
    CHECK(amd_lifecycle_move(&g,AMD_LIFE_PREPARED)<0);
    CHECK(amd_lifecycle_move(&g,AMD_LIFE_DISCOVERED)==0);
    CHECK(amd_lifecycle_move(&g,AMD_LIFE_PREPARING)==0);
    CHECK(amd_lifecycle_move(&g,AMD_LIFE_PREPARED)==0);
    amd_timeout_t t=amd_timeout_start(10,2);
    CHECK(amd_timeout_next(&t));CHECK(amd_timeout_next(&t));CHECK(!amd_timeout_next(&t));
    t=amd_timeout_start(10,3);now=10;CHECK(!amd_timeout_next(&t));
    uint64_t empty=0;
    g.gart.entries=&empty;
    g.gart_plan=(amd_gart_plan_t){.valid=1,.root=0x200007,.start=0x100000000ULL,.end=0x103ffffffULL};
    for(unsigned i=0;i<6;i++)r[i]=i+10;
    CHECK(amd_hub_context_test(&g,h)==AMD_HW_READY && !ctrl && enabled==1 && tlb_calls==2);
    for(unsigned i=0;i<6;i++)CHECK(r[i]==i+10);
    writes=0;ctrl=1;
    CHECK(amd_hub_context_test(&g,h)==AMD_HW_BUSY && !writes);
    ctrl=0;fail_disable=1;
    CHECK(amd_hub_context_test(&g,h)==AMD_HW_RESTORE_FAILED && ctrl==1);
    amd_quarantine(&g);
    CHECK(g.hw_unsafe && g.lifecycle==AMD_LIFE_QUARANTINED);
    CHECK(amd_lifecycle_move(&g,AMD_LIFE_DISCOVERED)<0);
    CHECK(amd_hub_context_test(&g,h)==AMD_HW_UNAVAILABLE);
    return 0;
}
