#include "amd_internal.h"
#include <drivers/video.h>
#include <drivers/dma_mem.h>
#include <mm/mm.h>
#include <shared/string.h>
#include <kmsg.h>

/* The desktop on the GPU: SDMA copies finished rows from a buffer in system
 * memory to the framebuffer the firmware left (linear, 32 bits). The CPU
 * only draws in cached memory. Modes and the display engine stay untouched,
 * so the CPU can take over at any moment. */
#define TEST_BYTES 4096U

int amd_screen_prepare(amd_gpu_t *g){
    if(!g || g->hw_unsafe || g->screen.back.cpu || !screen.mem || !g->gmc.valid ||
       !amd_contains_boot_fb(&g->dev->bar[AMD_VRAM_BAR]))return -1;
    uint64_t offset=screen.phys-g->dev->bar[AMD_VRAM_BAR].addr;
    uint64_t bytes=screen.buffer_size;
    if(((offset|bytes)&3U) || bytes<TEST_BYTES || offset>g->gmc.fb_size ||
       bytes>g->gmc.fb_size-offset)return -1;
    g->screen.scanout=g->gmc.fb_base+offset;
    return amd_bo_alloc(g,&g->screen.back,bytes,AMD_GPU_PAGE,1);
}
void amd_screen_release(amd_gpu_t *g){
    if(g->screen.back.cpu && !g->gart.frozen && !g->hw_unsafe)
        (void)amd_bo_release(g,&g->screen.back);
}
static int copy(amd_gpu_t *g,uint64_t src,uint64_t dst,uint64_t bytes){
    uint32_t seq;
    return amd_sdma_queue_copy(g,src,dst,bytes,&seq)==AMD_HW_READY &&
           amd_sdma_queue_wait(g,seq)==AMD_HW_READY?0:-1;
}
/* Proves that the GPU address is the picture the CPU sees, before anything
 * is written there: the CPU writes a pattern and the GPU has to read it.
 * Only then the GPU writes another one, for the CPU to read. */
static int verify(amd_gpu_t *g,uint64_t back){
    uint64_t at=screen.buffer_size-TEST_BYTES;      /* the last rows */
    volatile uint32_t *fb=(volatile uint32_t*)(screen.mem+at);
    uint32_t *ram=g->screen.back.cpu;
    const unsigned n=TEST_BYTES/4;
    uint32_t *saved=ram+2*n;
    int r=-1;
    for(unsigned i=0;i<n;i++)saved[i]=fb[i];
    for(unsigned i=0;i<n;i++){fb[i]=0x5a0000U^i*0x1357U;ram[i]=0;}
    if(amd_hdp_flush(g)<0 || copy(g,g->screen.scanout+at,back,TEST_BYTES)<0)goto out;
    for(unsigned i=0;i<n;i++)if(((ram[i]^0x5a0000U^i*0x1357U)&0xffffffU))goto out;
    for(unsigned i=0;i<n;i++)ram[i]=0xa50000U^i*0x2461U;
    dma_wmb();
    if(copy(g,back,g->screen.scanout+at,TEST_BYTES)<0 || amd_hdp_invalidate(g)<0)goto out;
    for(unsigned i=0;i<n;i++)if(((fb[i]^0xa50000U^i*0x2461U)&0xffffffU))goto out;
    r=0;
out:
    for(unsigned i=0;i<n;i++)fb[i]=saved[i];
    return r;
}
static int blit(void *owner,uint64_t offset,uint64_t bytes){
    amd_gpu_t *g=owner;
    uint32_t seq;
    if(amd_sdma_queue_copy(g,g->screen.back_va+offset,g->screen.scanout+offset,bytes,&seq)!=AMD_HW_READY)
        return -1;
    __atomic_store_n(&g->screen.last,seq,__ATOMIC_RELEASE);
    return 0;
}
static int wait(void *owner){
    amd_gpu_t *g=owner;
    return amd_sdma_queue_wait(g,__atomic_load_n(&g->screen.last,__ATOMIC_ACQUIRE))==AMD_HW_READY?0:-1;
}
int amd_screen_publish(amd_gpu_t *g){
    if(!g || g->hw_unsafe || !g->screen.back.cpu || !g->sdma_queue.active ||
       amd_bo_gpu_address(g,&g->screen.back,0,g->screen.back.size,&g->screen.back_va)<0)return -1;
    /* A console line can scroll the rows away meanwhile: try again */
    int ok=0;
    for(unsigned i=0;i<3 && !ok && g->sdma_queue.active;i++)ok=verify(g,g->screen.back_va)==0;
    /* The whole picture there and back: nothing changes on the screen, and
     * a GPU that fails at this size fails here and not under the desktop. */
    if(!ok || copy(g,g->screen.scanout,g->screen.back_va,screen.buffer_size)<0 ||
       copy(g,g->screen.back_va,g->screen.scanout,screen.buffer_size)<0 || amd_hdp_invalidate(g)<0){
        printk(KERN_WARNING "amdgpu: the GPU does not see the framebuffer, the CPU keeps drawing\n");
        return -1;
    }
    const screen_blit_t b={.owner=g,.phys=virt_to_phys(g->screen.back.cpu),
        .size=g->screen.back.size,.copy=blit,.wait=wait};
    if(screen_blit_register(&b)<0)return -1;
    g->screen.ready=1;
    printk(KERN_INFO "amdgpu: the GPU copies to the screen (%ux%u)\n",screen.xres,screen.yres);
    return 0;
}
