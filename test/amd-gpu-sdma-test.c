#include "../kernel/drivers/video/amd/amd_internal.h"
#include <drivers/dma_mem.h>
#define CHECK(x) do {if(!(x))return __LINE__;}while(0)
static uint32_t ram[AMD_SDMA_TEST_BYTES/4];
static uint64_t ptes[AMD_GART_BYTES/AMD_GPU_PAGE];
static int allocated,fail_alloc;
void *dma_alloc_coherent(size_t size,dma_addr_t mask,dma_addr_t *dma){
    if(fail_alloc || allocated || size!=sizeof(ram) || mask<0x203fff)return NULL;
    allocated=1;
    for(unsigned i=0;i<sizeof(ram)/4;i++)ram[i]=0;
    *dma=0x200000;return ram;
}
void dma_free_coherent(void *cpu,size_t size){
    if(cpu==ram && size==sizeof(ram))allocated=0;
}
static void put32(uint8_t *p,uint32_t v){
    for(unsigned i=0;i<4;i++)p[i]=(uint8_t)(v>>(8*i));
}
int main(void){
    uint32_t words[16]={0};
    amd_sdma_ring_t r;
    CHECK(amd_sdma_ring_init(&r,words,16)==0);
    CHECK(amd_sdma_write32(&r,0x100000004ULL,0x1234)==0);
    CHECK(words[0]==2 && words[1]==4 && words[2]==1 && words[3]==0 && words[4]==0x1234);
    CHECK(amd_sdma_copy(&r,0x1000,0x2000,4)==0 && words[5]==1 && words[6]==3);
    CHECK(amd_sdma_fence(&r,0x3000,1)<0 && r.write==12);
    CHECK(amd_sdma_ring_retire(&r,20)==0);
    CHECK(amd_sdma_fence(&r,0x3000,1)==0 && words[12]==5 && words[15]==1);
    CHECK(amd_sdma_trap(&r)==0 && words[0]==6 && words[1]==0);
    CHECK(amd_sdma_ring_retire(&r,72)==0 && r.read==18);
    CHECK(amd_sdma_ring_retire(&r,68)<0 && amd_sdma_ring_retire(&r,76)<0);
    CHECK(amd_sdma_ring_pad(&r,8)==0 && r.write==24);
    for(unsigned i=2;i<8;i++)CHECK(words[i]==0);
    CHECK(amd_sdma_copy(&r,0x1000,0x1002,4)<0);
    CHECK(amd_sdma_copy(&r,0x1000,0x2000,0)<0);
    CHECK(amd_sdma_write32(&r,0x1001,1)<0);
    CHECK(amd_sdma_fence(&r,0x1000,0)<0);
    CHECK(amd_sdma_copy(&r,AMD_GFX9_MC_MASK-1,0x2000,4)<0);
    CHECK(r.write==24);
    amd_gpu_t g={.prepare_state=1,.gart_plan={.valid=1,.start=0x100000000ULL,.end=0x103ffffffULL},
        .gart={.entries=ptes,.pages=AMD_GART_BYTES/AMD_GPU_PAGE,.aperture=AMD_GART_BYTES}};
    CHECK(amd_vm_init(&g.vm,AMD_GART_BYTES)==0);
    fail_alloc=1;
    CHECK(amd_sdma_prepare(&g)<0 && !g.gart.bound);
    fail_alloc=0;
    CHECK(amd_sdma_prepare(&g)==0 && allocated && g.gart.bound==4);
    CHECK(g.sdma_test.bo.offset==4096 && g.sdma_test.ring.write==64);
    CHECK(g.sdma_test.config.valid && g.sdma_test.config.wptr_lo==256 &&
          !(g.sdma_test.config.rb_control&1U));
    amd_sdma_ring_config_t cfg;
    CHECK(amd_sdma_ring_config(0x100000000ULL,0x100002000ULL,4096,64,&cfg)==0);
    CHECK(cfg.base_lo==0x1000000 && cfg.base_hi==0 && cfg.rptr_addr_hi==1);
    CHECK(amd_sdma_ring_config(0x100000000ULL,0x100000008ULL,4096,64,&cfg)<0 && !cfg.valid);
    CHECK(amd_sdma_ring_config(0x100000001ULL,0x100002000ULL,4096,64,&cfg)<0);
    CHECK(amd_sdma_ring_config(0x100000000ULL,0x100002000ULL,4096,63,&cfg)<0);
    CHECK(amd_sdma_test_result(&g.sdma_test)==0);
    ram[3072]=1;
    CHECK(amd_sdma_test_result(&g.sdma_test)<0);
    ram[1024]=ram[2048]=AMD_SDMA_TEST_WORD;
    CHECK(amd_sdma_test_result(&g.sdma_test)==1);
    g.gart.frozen=1;
    CHECK(amd_gart_unbind(&g.gart,g.sdma_test.bo.offset,4)<0);
    amd_sdma_release(&g);
    CHECK(allocated && g.gart.bound==4);
    g.gart.frozen=0;
    amd_sdma_release(&g);
    CHECK(!allocated && !g.gart.bound && !g.sdma_test.prepared);
    /* BOs round to pages and return only addresses in their own mapping. */
    amd_bo_t bo={0};
    uint64_t va=0;
    CHECK(amd_bo_alloc(&g,&bo,AMD_SDMA_TEST_BYTES-1,8192,0)==0);
    CHECK(bo.size==AMD_SDMA_TEST_BYTES && bo.offset==8192 && !bo.writable);
    CHECK(amd_bo_gpu_address(&g,&bo,bo.size-4,4,&va)==0 &&
          va==g.gart_plan.start+bo.offset+bo.size-4);
    CHECK(amd_bo_gpu_address(&g,&bo,bo.size-4,5,&va)<0);
    CHECK(amd_bo_gpu_address(&g,&bo,~(uint64_t)0,4,&va)<0);
    CHECK(amd_bo_alloc(&g,&bo,AMD_SDMA_TEST_BYTES,4096,1)<0);
    g.gart.frozen=1;
    CHECK(amd_bo_release(&g,&bo)<0 && allocated && !g.hw_unsafe);
    g.gart.frozen=0;
    CHECK(amd_bo_release(&g,&bo)==0 && !allocated && !g.gart.bound);
    CHECK(amd_bo_release(&g,&bo)==0);
    CHECK(amd_bo_alloc(&g,&bo,AMD_SDMA_TEST_BYTES,4096,1)==0);
    ptes[bo.offset/AMD_GPU_PAGE+1]=0;
    CHECK(amd_bo_release(&g,&bo)<0 && g.hw_unsafe && allocated);
    CHECK(bo.cpu && g.gart.bound==4);
    uint8_t fw[80]={0};
    put32(fw,sizeof(fw));put32(fw+4,48);put32(fw+8,1);
    put32(fw+12,4);put32(fw+16,123);put32(fw+20,32);put32(fw+24,48);
    put32(fw+32,7);put32(fw+40,6);put32(fw+44,2);
    amd_fw_info_t info;
    CHECK(amd_sdma_fw_parse(fw,sizeof(fw),&info)==0 && info.jt_size==2 && info.feature_version==7);
    put32(fw+44,3);
    CHECK(amd_sdma_fw_parse(fw,sizeof(fw),&info)<0 && !info.payload_size);
    put32(fw+44,2);put32(fw+12,9);
    CHECK(amd_sdma_fw_parse(fw,sizeof(fw),&info)<0);
    return 0;
}
