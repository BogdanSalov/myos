#include "../kernel/drivers/video/amd/amd_internal.h"
#include <drivers/dma_mem.h>
#define CHECK(x) do {if(!(x))return __LINE__;}while(0)
#define N 80
static uint64_t ram[N][512],ptes[AMD_GART_BYTES/AMD_GPU_PAGE];
static unsigned used[N], live, calls, fail_at;
void *dma_alloc_coherent(size_t size,dma_addr_t mask,dma_addr_t *dma) {
    if(++calls==fail_at || !size || (size&4095) || size/4096>N)return NULL;
    unsigned pages=size/4096;
    for(unsigned i=0;i<=N-pages;i++){
        unsigned j=0;while(j<pages && !used[i+j])j++;
        if(j!=pages)continue;
        uint64_t a=0x200000ULL+i*4096ULL;
        if(a+size-1>mask)return NULL;
        for(j=0;j<pages;j++){
            used[i+j]=1;live++;
            for(unsigned k=0;k<512;k++)ram[i+j][k]=0;
        }
        *dma=a;return ram[i];
    }
    return NULL;
}
void dma_free_coherent(void *cpu,size_t size){
    for(unsigned i=0;i<N;i++)if(cpu==ram[i]){
        for(unsigned j=0;j<size/4096 && i+j<N;j++)
            if(used[i+j]){used[i+j]=0;live--;}
        return;
    }
}
/* Fake translated DMA: the bus address is deliberately not the host
 * physical address. Reject any free with the wrong CPU/IOVA pairing. */
#define IOVA_DELTA 0x100000000ULL
static unsigned translated_allocs,translated_frees,unmap_fail;
static void *translated_alloc(void *owner,size_t size,uint64_t mask,uint64_t *bus){
    (void)owner;
    uint64_t pa;
    if(mask<IOVA_DELTA)return NULL;
    void *p=dma_alloc_coherent(size,mask-IOVA_DELTA,&pa);
    if(p){*bus=pa+IOVA_DELTA;translated_allocs++;}
    return p;
}
static int translated_free(void *owner,void *cpu,size_t size,uint64_t bus){
    (void)owner;
    if(unmap_fail)return -1;
    for(unsigned i=0;i<N;i++)if(cpu==ram[i]){
        if(bus!=IOVA_DELTA+0x200000ULL+i*4096ULL)return -1;
        translated_frees++;dma_free_coherent(cpu,size);return 0;
    }
    return -1;
}
int main(void){
    amd_gpuvm_t v={0};
    uint64_t addr,root;unsigned flags;
    CHECK(amd_gpuvm_init(&v)==0 && v.tables==1 && live==1);
    CHECK(amd_gpuvm_root(&v,&root)==0 && root==0x200007);
    CHECK(amd_gpuvm_map(&v,0x1ff000,0x400000,2,AMD_GPUVM_READ|AMD_GPUVM_WRITE)==0);
    CHECK(v.tables==5 && v.mapped==2);
    CHECK(amd_gpuvm_lookup(&v,0x200123,&addr,&flags)==0 &&
          addr==0x401123 && flags==3);
    CHECK(amd_gpuvm_map(&v,0x200000,0x500000,1,1)<0 && v.mapped==2);
    CHECK(amd_gpuvm_unmap(&v,0x1ff000,3)<0 && v.mapped==2);
    CHECK(amd_gpuvm_map(&v,0x3ffff000,0x600000,2,AMD_GPUVM_READ|AMD_GPUVM_EXEC)==0);
    CHECK(amd_gpuvm_lookup(&v,0x40000000,&addr,&flags)==0 && addr==0x601000 && flags==5);
    CHECK(amd_gpuvm_map(&v,0x8000000000ULL,0x700000,1,7)<0);
    CHECK(amd_gpuvm_map(&v,(1ULL<<47)-4096,0x700000,2,1)<0);
    CHECK(amd_gpuvm_map(&v,0x8000000000ULL,AMD_GFX9_DMA_MASK-4095,2,1)<0);
    unsigned before=v.tables,old_live=live;
    fail_at=calls+2;
    CHECK(amd_gpuvm_map(&v,0x8000000000ULL,0x700000,1,1)<0);
    CHECK(v.tables==before && live==old_live && v.mapped==4);
    fail_at=0;
    v.frozen=1;
    CHECK(amd_gpuvm_unmap(&v,0x1ff000,2)<0 && amd_gpuvm_fini(&v)<0);
    CHECK(amd_gpuvm_map(&v,0x8000000000ULL,0x700000,1,1)<0);
    v.frozen=0;
    CHECK(amd_gpuvm_unmap(&v,0x1ff000,2)==0);
    CHECK(amd_gpuvm_unmap(&v,0x3ffff000,2)==0 && v.tables==1 && !v.mapped);
    CHECK(amd_gpuvm_fini(&v)==0 && !live);
    uint32_t words[8]={0};amd_pm4_t p;
    CHECK(amd_pm4_init(&p,words,8)==0);
    CHECK(amd_pm4_write32(&p,0x400001000ULL,AMD_GFX_TEST_WORD)==0);
    CHECK(words[0]==0xc0033700 && words[1]==0x00100500 &&
          words[2]==0x1000 && words[3]==4 && words[4]==AMD_GFX_TEST_WORD);
    CHECK(amd_pm4_write32(&p,0x1000,1)<0 && p.used==5);
    CHECK(amd_pm4_pad(&p,8)==0 && p.used==8 && words[7]==0x80000000);
    CHECK(amd_pm4_pad(&p,16)<0 && p.used==8);
    CHECK(amd_pm4_init(&p,words,8)==0);
    CHECK(amd_pm4_write32(&p,0x1001,1)<0 && !p.used);
    CHECK(amd_pm4_write32(&p,1ULL<<47,1)<0 && !p.used);
    amd_gpu_t g={.prepare_state=1,.gart={.entries=ptes,
        .aperture=AMD_GART_BYTES,.pages=AMD_GART_BYTES/AMD_GPU_PAGE}};
    CHECK(amd_vm_init(&g.vm,AMD_GART_BYTES)==0);
    fail_at=calls+4;
    CHECK(amd_gfx_prepare(&g)<0 && !live && !g.gart.bound && !g.gfx_test.prepared);
    fail_at=0;
    CHECK(amd_gfx_prepare(&g)==0 && g.gfx_test.prepared && g.gart.bound==2);
    CHECK(g.gfx_test.vm.tables==4 && g.gfx_test.vm.mapped==2 && g.gfx_test.pm4.used==8);
    CHECK(amd_gpuvm_lookup(&g.gfx_test.vm,AMD_GFX_TEST_VA,&addr,&flags)==0 &&
          addr==g.gfx_test.bo.dma && flags==1);
    CHECK(amd_gpuvm_lookup(&g.gfx_test.vm,g.gfx_test.data_va,&addr,&flags)==0 &&
          addr==g.gfx_test.bo.dma+4096 && flags==3);
    CHECK(((uint32_t*)g.gfx_test.bo.cpu)[1024]==0); /* no execution */
    amd_gfx_release(&g);
    CHECK(!live && !g.gart.bound && !g.gfx_test.prepared);
    g.gart_plan=(amd_gart_plan_t){.valid=1,.start=0x100000000ULL,.end=0x103ffffffULL};
    CHECK(amd_psp_queue_prepare(&g)==0 && g.psp_queue.ready && !g.psp_queue.fw_span);
    CHECK(g.gart.bound==3 && live==3);
    CHECK(amd_le32((uint8_t*)g.psp_queue.cpu+4096+8)==AMD_PSP_CMD_QUERY_ATTESTATION);
    CHECK(!((uint32_t*)g.psp_queue.cpu)[0] && !g.psp_queue.next_wptr);
    amd_psp_queue_release(&g);
    CHECK(!g.psp_queue.cpu && !live && !g.gart.bound);
    g.psp.cpu=dma_alloc_coherent(4096,AMD_GFX9_DMA_MASK,&g.psp.dma);
    CHECK(g.psp.cpu);
    g.psp.size=4096;
    CHECK(amd_psp_queue_prepare(&g)==0 && g.psp_queue.fw_span==4096 && g.gart.bound==4);
    CHECK(amd_le32((uint8_t*)g.psp_queue.cpu+4096+8)==AMD_PSP_CMD_LOAD_IP_FW);
    amd_psp_queue_release(&g);
    CHECK(!g.gart.bound && live==1);
    dma_free_coherent(g.psp.cpu,4096);
    CHECK(!live);
    amd_dma_allocator_t a={.alloc=translated_alloc,.free=translated_free};
    amd_gpuvm_t translated={.allocator=a};
    CHECK(amd_gpuvm_init(&translated)==0);
    CHECK(amd_gpuvm_root(&translated,&root)==0 && root==IOVA_DELTA+0x200007);
    CHECK(amd_gpuvm_map(&translated,0x4000,IOVA_DELTA+0x800000,1,AMD_GPUVM_READ)==0);
    CHECK(amd_gpuvm_lookup(&translated,0x4000,&addr,&flags)==0 &&
          addr==IOVA_DELTA+0x800000);
    CHECK(amd_gpuvm_unmap(&translated,0x4000,1)==0);
    CHECK(amd_gpuvm_fini(&translated)==0 && !live && translated_allocs==translated_frees);
    g.gart.allocator=a;
    amd_bo_t bo={0};
    CHECK(amd_bo_alloc(&g,&bo,4096,4096,1)==0 && bo.dma>=IOVA_DELTA);
    uint64_t expected;
    CHECK(amd_gfx9_pte(bo.dma,1,&expected)==0 && ptes[bo.offset/4096]==expected);
    CHECK(amd_bo_release(&g,&bo)==0 && !live && translated_allocs==translated_frees);
    /* Fixed graphics packet and pixel verification; no mock GPU execution. */
    amd_gpuvm_t drawvm={0};
    CHECK(amd_gpuvm_init(&drawvm)==0);
    CHECK(amd_gpuvm_map(&drawvm,0x100000,0x800000,2,AMD_GPUVM_READ|AMD_GPUVM_EXEC)==0);
    CHECK(amd_gpuvm_map(&drawvm,0x200000,0x900000,4,AMD_GPUVM_READ|AMD_GPUVM_WRITE)==0);
    CHECK(amd_gpuvm_map(&drawvm,0x300000,0xa00000,1,AMD_GPUVM_READ|AMD_GPUVM_WRITE)==0);
    uint32_t draw_words[1024];amd_pm4_t draw;
    CHECK(amd_pm4_init(&draw,draw_words,8)==0);
    CHECK(amd_pm4_triangle(&draw,&drawvm,0x100000,0x101000,0x200000,0x300000)<0 && !draw.used);
    CHECK(amd_pm4_init(&draw,draw_words,1024)==0);
    CHECK(amd_pm4_triangle(&draw,&drawvm,0x100000,0x101000,0x200000,0x300000)==0 && !(draw.used&7));
    /* The vertex index limit is 0 after reset; SET_UCONFIG_REG raises it. */
    int limit=0;
    for(unsigned i=0;i+2<draw.used;i++)
        limit|=draw.words[i]==0xc0017900U && draw.words[i+1]==0x248 && draw.words[i+2]==0xffffffffU;
    CHECK(limit);
    unsigned draw_count=0,fence_count=0;
    for(unsigned i=0;i<draw.used;){
        uint32_t header=draw.words[i++];
        if(header==0x80000000U)continue;
        unsigned n=((header>>16)&0x3fffU)+1;
        CHECK((header>>30)==3 && n<=draw.used-i);
        if(header==0xc0012d00U){CHECK(n==2 && draw.words[i]==3 && draw.words[i+1]==2);draw_count++;}
        if(header==0xc0064900U){CHECK(n==7 && draw.words[i+2]==0x300000);fence_count++;}
        i+=n;
    }
    CHECK(draw_count==1 && fence_count==1);
    CHECK(amd_pm4_triangle(&draw,&drawvm,0x200000,0x101000,0x200000,0x300000)<0);
    CHECK(amd_gpuvm_fini(&drawvm)==0 && !live);
    static uint32_t pixels[64*64];
    unsigned red,bad;
    CHECK(amd_triangle_verify(pixels,&red,&bad)<0 && !red);
    for(unsigned y=8;y<56;y++)for(unsigned x=0;x<64;x++){
        int dx=(int)(2*x+1)-64;if(dx<0)dx=-dx;
        if(2*dx<=112-(int)(2*y+1))pixels[y*64+x]=0xff0000ffU;
    }
    CHECK(amd_triangle_verify(pixels,&red,&bad)==0 && red==1152 && !bad);
    pixels[0]=0xff0000ffU;
    CHECK(amd_triangle_verify(pixels,&red,&bad)<0 && bad);
    translated=(amd_gpuvm_t){.allocator=a};
    CHECK(amd_gpuvm_init(&translated)==0 && live==1);
    unmap_fail=1;
    CHECK(amd_gpuvm_fini(&translated)<0 && translated.frozen && translated.tables==1 && live==1);
    return 0;
}
