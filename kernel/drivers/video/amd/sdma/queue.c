#include "amd_internal.h"
#include "sdma_regs.h"
#include "core/timeout.h"
#include <drivers/dma_mem.h>
#include <proc/mutex.h>
#include <shared/string.h>

/* The runtime copy queue: SDMA0's GFX ring, started once after the boot
 * test and left running. Jobs are asynchronous and complete in order; the
 * fence of each one is its sequence number. Every address comes from the
 * kernel. Any doubt about the engine quarantines the GPU, the pages stay. */
#define RING_DW (AMD_SDMA_QUEUE_RING/4U)
#define FENCE (AMD_SDMA_QUEUE_RING/4U)
/* Linux pads each submission of SDMA 4 to 256 DWORDs */
#define JOB_DW 256U
#define JOB_PACKETS 16U

static mutex_t lock=MUTEX_INIT;

static int rd(amd_gpu_t *g,uint32_t r,uint32_t *v){
    return amd_soc15_read(g,AMD_SDMA0_SEG,r,v)<0 || *v==0xffffffffU?-1:0;
}
static int wr(amd_gpu_t *g,uint32_t r,uint32_t v){
    return amd_soc15_write(g,AMD_SDMA0_SEG,r,v);
}
static int set(amd_gpu_t *g,uint32_t r,uint32_t v){
    uint32_t a;
    return wr(g,r,v)<0 || rd(g,r,&a)<0 || a!=v?-1:0;
}
static const uint16_t regs[AMD_SDMA_QUEUE_REGS]={AMD_SDMA_RB_CNTL,AMD_SDMA_RB_BASE,
    AMD_SDMA_RB_BASE_HI,AMD_SDMA_WB_HI,AMD_SDMA_WB_LO,AMD_SDMA_POLL_CNTL,AMD_SDMA_DOORBELL};

int amd_sdma_queue_prepare(amd_gpu_t *g){
    if(!g || g->hw_unsafe || g->gart.frozen || g->sdma_queue.bo.cpu)return -1;
    amd_sdma_queue_t *q=&g->sdma_queue;
    *q=(amd_sdma_queue_t){0};
    if(amd_bo_alloc(g,&q->bo,AMD_SDMA_QUEUE_RING+AMD_GPU_PAGE,AMD_GPU_PAGE,1)<0)return -1;
    if(amd_bo_gpu_address(g,&q->bo,0,q->bo.size,&q->va)==0 &&
       amd_sdma_ring_init(&q->ring,q->bo.cpu,RING_DW)==0 &&
       amd_sdma_ring_config(q->va,q->va+AMD_SDMA_QUEUE_RING+8,AMD_SDMA_QUEUE_RING,JOB_DW,&q->config)==0)
        return 0;
    amd_sdma_queue_release(g);return -1;
}
void amd_sdma_queue_release(amd_gpu_t *g){
    if(!g || g->hw_unsafe || g->gart.frozen || !g->sdma_queue.bo.cpu)return;
    if(amd_bo_release(g,&g->sdma_queue.bo)==0)g->sdma_queue=(amd_sdma_queue_t){0};
}
static enum amd_hw_status broken(amd_gpu_t *g,enum amd_hw_status why){
    amd_sdma_queue_t *q=&g->sdma_queue;
    /* Best effort: stop fetching, then halt the engine */
    (void)wr(g,AMD_SDMA_RB_CNTL,q->control&~1U);
    (void)wr(g,AMD_SDMA_F32,q->saved_f32|1U);
    q->active=0;q->failures++;
    amd_quarantine(g);return why;
}
static int restore(amd_gpu_t *g){
    amd_sdma_queue_t *q=&g->sdma_queue;
    while(q->touched){
        unsigned i=q->touched-1;
        if(set(g,regs[i],q->saved[i])<0)return -1;
        q->touched=i;
    }
    return 0;
}
/* Same conditions as the boot test, which must have passed and must have
 * left the engine halted with zero pointers. */
enum amd_hw_status amd_sdma_queue_start(amd_gpu_t *g){
    if(!g || g->hw_unsafe || !g->sdma_queue.bo.cpu || !g->sdma_queue.config.valid || g->sdma_queue.active ||
       !g->gart_active || !g->gart.frozen || !g->tmr.active || !g->sdma_fw_loaded ||
       g->sdma_run_result!=AMD_HW_READY || !g->sdma_test.restored ||
       !amd_dma_healthy(&g->gart.allocator))return AMD_HW_UNAVAILABLE;
    amd_sdma_queue_t *q=&g->sdma_queue;
    uint32_t v;
    if(rd(g,AMD_SDMA_F32,&q->saved_f32)<0 || !(q->saved_f32&1U) ||
       rd(g,AMD_SDMA_STATUS,&v)<0 || !(v&1U) || rd(g,AMD_SDMA_IB_CNTL,&v)<0 || (v&1U))return AMD_HW_BUSY;
    for(unsigned i=AMD_SDMA_RPTR;i<=AMD_SDMA_WPTR_HI;i++)
        if(rd(g,i,&v)<0 || v)return AMD_HW_BUSY;
    for(unsigned i=0;i<AMD_SDMA_QUEUE_REGS;i++)
        if(rd(g,regs[i],&q->saved[i])<0)return AMD_HW_UNAVAILABLE;
    if(q->saved[0]&1U)return AMD_HW_BUSY;
    const amd_sdma_ring_config_t *c=&q->config;
    q->control=(q->saved[0]&~0x0f80327fU)|c->rb_control;
    const uint32_t values[AMD_SDMA_QUEUE_REGS]={q->control,c->base_lo,c->base_hi,
        c->rptr_addr_hi,c->rptr_addr_lo,q->saved[5]&~5U,q->saved[6]&~0x10000000U};
    memset(q->bo.cpu,0,q->bo.size);
    (void)amd_sdma_ring_init(&q->ring,q->bo.cpu,RING_DW);
    q->sequence=q->done=0;q->head=q->tail=0;
    dma_wmb();
    for(unsigned i=0;i<AMD_SDMA_QUEUE_REGS;i++){
        q->touched=i+1;
        if(set(g,regs[i],values[i])<0){
            if(restore(g)<0)return broken(g,AMD_HW_RESTORE_FAILED);
            return AMD_HW_UNAVAILABLE;
        }
    }
    q->control|=1U;
    if(set(g,AMD_SDMA_RB_CNTL,q->control)<0 ||
       set(g,AMD_SDMA_F32,q->saved_f32&~1U)<0)return broken(g,AMD_HW_RESTORE_FAILED);
    q->active=1;return AMD_HW_READY;
}
static int reached(uint32_t now,uint32_t seq){return (int32_t)(now-seq)>=0;}
/* Frees the ring space of finished jobs */
static void retire(amd_sdma_queue_t *q){
    q->done=((volatile uint32_t*)q->bo.cpu)[FENCE];
    dma_rmb();
    while(q->tail!=q->head && reached(q->done,q->job[q->tail%AMD_SDMA_QUEUE_JOBS].sequence))
        q->ring.read=q->job[q->tail++%AMD_SDMA_QUEUE_JOBS].end;
}
static enum amd_hw_status wait_locked(amd_gpu_t *g,uint32_t seq){
    amd_sdma_queue_t *q=&g->sdma_queue;
    retire(q);
    if(reached(q->done,seq))return AMD_HW_READY;
    amd_timeout_t t=amd_timeout_start(1000000000ULL,100000000U);
    for(unsigned n=1;amd_timeout_next(&t);n++){
        retire(q);
        if(reached(q->done,seq))return AMD_HW_READY;
        if(!(n&1023U) && !amd_dma_healthy(&g->gart.allocator))return broken(g,AMD_HW_UNAVAILABLE);
        amd_wait_relax(n);
    }
    return broken(g,AMD_HW_TIMEOUT);
}
static int usable(amd_gpu_t *g){
    return g && !g->hw_unsafe && g->sdma_queue.active && amd_dma_healthy(&g->gart.allocator);
}
/* Starts a copy; *seq is what to wait for. Source and destination stay as
 * they are until then. */
enum amd_hw_status amd_sdma_queue_copy(amd_gpu_t *g,uint64_t src,uint64_t dst,uint64_t bytes,uint32_t *seq){
    if(!g || !seq || !bytes || bytes>(uint64_t)JOB_PACKETS*AMD_SDMA_COPY_MAX)return AMD_HW_UNAVAILABLE;
    mutex_lock(&lock);
    enum amd_hw_status s=AMD_HW_UNAVAILABLE;
    if(!usable(g))goto out;
    amd_sdma_queue_t *q=&g->sdma_queue;
    retire(q);
    /* One job of space stays free: a full ring looks like an empty one */
    if(q->head-q->tail==AMD_SDMA_QUEUE_JOBS){
        s=wait_locked(g,q->job[q->tail%AMD_SDMA_QUEUE_JOBS].sequence);
        if(s!=AMD_HW_READY)goto out;
        s=AMD_HW_UNAVAILABLE;
    }
    uint64_t start=q->ring.write;
    for(uint64_t done=0;done<bytes;){
        uint32_t n=bytes-done>AMD_SDMA_COPY_MAX?AMD_SDMA_COPY_MAX:(uint32_t)(bytes-done);
        if(amd_sdma_copy(&q->ring,src+done,dst+done,n)<0){q->ring.write=start;goto out;}
        done+=n;
    }
    uint32_t next=q->sequence+1?q->sequence+1:1;
    if(amd_sdma_fence(&q->ring,q->va+AMD_SDMA_QUEUE_RING,next)<0 ||
       amd_sdma_ring_pad(&q->ring,JOB_DW)<0){q->ring.write=start;goto out;}
    q->sequence=next;
    q->job[q->head%AMD_SDMA_QUEUE_JOBS].sequence=next;
    q->job[q->head++%AMD_SDMA_QUEUE_JOBS].end=q->ring.write;
    dma_wmb();
    uint64_t w=q->ring.write*4;
    /* Hold the pointer while its low half wraps before the high one follows */
    int wraps=(w>>32)!=((start*4)>>32);
    if((wraps && wr(g,AMD_SDMA_MINOR_PTR,1)<0) ||
       wr(g,AMD_SDMA_WPTR,(uint32_t)w)<0 || wr(g,AMD_SDMA_WPTR_HI,(uint32_t)(w>>32))<0 ||
       (wraps && wr(g,AMD_SDMA_MINOR_PTR,0)<0)){s=broken(g,AMD_HW_RESTORE_FAILED);goto out;}
    q->jobs++;q->bytes+=bytes;*seq=next;s=AMD_HW_READY;
out:
    mutex_unlock(&lock);return s;
}
enum amd_hw_status amd_sdma_queue_wait(amd_gpu_t *g,uint32_t seq){
    mutex_lock(&lock);
    enum amd_hw_status s=usable(g)?wait_locked(g,seq):AMD_HW_UNAVAILABLE;
    mutex_unlock(&lock);return s;
}
/* Before the machine goes down: no DMA may outlive the kernel */
enum amd_hw_status amd_sdma_queue_stop(amd_gpu_t *g){
    mutex_lock(&lock);
    enum amd_hw_status s=AMD_HW_UNAVAILABLE;
    if(!usable(g))goto out;
    amd_sdma_queue_t *q=&g->sdma_queue;
    s=wait_locked(g,q->sequence);
    if(s!=AMD_HW_READY)goto out;
    amd_timeout_t t=amd_timeout_start(100000000ULL,1000000U);
    uint32_t v=0;
    while(amd_timeout_next(&t) && rd(g,AMD_SDMA_STATUS,&v)==0 && !(v&1U))asm volatile("pause");
    if(!(v&1U) || set(g,AMD_SDMA_F32,q->saved_f32)<0 ||
       set(g,AMD_SDMA_RB_CNTL,q->control&~1U)<0 || set(g,AMD_SDMA_MINOR_PTR,1)<0 ||
       set(g,AMD_SDMA_RPTR,0)<0 || set(g,AMD_SDMA_RPTR_HI,0)<0 ||
       set(g,AMD_SDMA_WPTR,0)<0 || set(g,AMD_SDMA_WPTR_HI,0)<0 ||
       set(g,AMD_SDMA_MINOR_PTR,0)<0 || restore(g)<0){s=broken(g,AMD_HW_RESTORE_FAILED);goto out;}
    q->active=0;
out:
    mutex_unlock(&lock);return s;
}
