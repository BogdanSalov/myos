#include "amd_internal.h"
#include "core/timeout.h"
#include <drivers/dma_mem.h>
#include <drivers/mmio.h>
#include <mm/paging.h>

/* GFX9.3 MEC1, pipe0, queue0. Boot-thread ownership only; no KIQ or
 * doorbell dependency. Register window selection is restored on exit.
 * RLC must already be running: power-gating/RLC resume is separate. */
#define GC 0x2000U
#define GRBM_STATUS 4U
#define SELECT 0x22U
#define MEC 0x8dU
#define MEC_HALT 0x40000000U
#define POLL 0x1083U
#define ACTIVE 0x1247U
#define RPTR 0x124fU
#define WPTR_LO 0x127bU
#define WPTR_HI 0x127cU
#define DEQUEUE 0x125dU
#define EOP_RPTR 0x126dU
#define QUEUE_SEL 4U
#define DB_APER 0xc0U
#define DB_LOWER 0x105cU /* CP_MEC_DOORBELL_RANGE, byte offsets */
#define DB_UPPER 0x105dU
#define PQ_STATUS 0x10b8U
#define DOORBELL_ENABLE 2U
static uint32_t selection(const amd_mec_queue_t *q){return QUEUE_SEL|q->pipe|(q->queue<<8);}
int amd_mec_configure(amd_gpu_t *g,unsigned pipe,unsigned queue,int doorbell){
    if(!g || g->hw_unsafe || pipe>=4 || queue>=8 || g->mec_queue.attempted ||
       g->mec_queue.active || g->mec_queue.inflight)return -1;
    amd_mec_queue_t *q=&g->mec_queue;
    if(doorbell && (!g->doorbell_base || g->doorbell_size<4096 || (g->doorbell_base&4095U)))return -1;
    if(doorbell && !q->doorbell_mmio){
        q->doorbell_mmio=vmm_map_mmio(g->doorbell_base,4096,0);
        if(!q->doorbell_mmio)return -1;
    }
    q->pipe=pipe;q->queue=queue;q->doorbell_requested=!!doorbell;q->doorbell_index=0x20U;
    return 0;
}
static const uint16_t regs[]={0x1245,0x1246,0x1267,0x124d,0x124e,0x1250,0x1251,
    0x1252,0x1253,0x1254,0x1256,0x1248,0x1249,0x124a,0x124b,0x124c,
    0x125a,0x126a,0x126b,0x126c,RPTR,WPTR_LO,WPTR_HI,EOP_RPTR};
typedef char register_count_check[sizeof(regs)/sizeof(regs[0])==AMD_MEC_SAVED?1:-1];
static int rd(amd_gpu_t *g,uint32_t r,uint32_t *v){
    return amd_soc15_read(g,GC,r,v)<0 || *v==0xffffffffU?-1:0;
}
/* Bits that the CP owns: status and self-clearing triggers. They never
 * read back as written (EOP_RPTR is 0x40000000 after reset), so an exact
 * comparison would refuse every start on real hardware. */
static uint32_t status_bits(uint32_t r){
    switch(r){
    case EOP_RPTR:return 0xf0000000U; /* fetcher triggers, pending, empty */
    case POLL:return 0x40000000U;     /* POLL_ACTIVE */
    case DEQUEUE:return 0x10U;        /* IQ_REQ_PEND */
    case PQ_STATUS:return 1U;         /* DOORBELL_UPDATED */
    case 0x1267U:return 0x1000U;      /* MQD_CONTROL.PROCESSING_MQD */
    case 0x1249U:return 0x80000001U;  /* PERSISTENT_STATE: DISP_ACTIVE, PRELOAD_REQ */
    case 0x124cU:return 0x80000000U;  /* QUANTUM_ACTIVE */
    case 0x1254U:return 0xa0000000U;  /* DOORBELL_HIT, SCHD_HIT */
    case 0x1256U:return 0x8000U;      /* PQ_EMPTY */
    case 0x125aU:return 0x80000000U;  /* PROCESSING_IB */
    case 0x126cU:return 0x80002100U;  /* PEND_SIG_SEM, PROCESSING_EOP(IB) */
    default:return 0;
    }
}
static int put(amd_gpu_t *g,uint32_t r,uint32_t v){
    uint32_t x;
    return amd_soc15_write(g,GC,r,v)<0 || rd(g,r,&x)<0 || ((x^v)&~status_bits(r))?-1:0;
}
static int aperture(amd_gpu_t *g,uint32_t value){
    uint32_t v;
    return amd_soc15_write(g,AMD_NBIO_SEG2,DB_APER,value)<0 ||
        amd_soc15_read(g,AMD_NBIO_SEG2,DB_APER,&v)<0 || v!=value?-1:0;
}
static enum amd_hw_status uncertain(amd_gpu_t *g){
    amd_quarantine(g);return AMD_HW_RESTORE_FAILED;
}
/* Roll back only when HQD was never armed or has been dequeued.
 * Keep the selector restored even on an incomplete transaction. */
static int restore_inactive(amd_gpu_t *g,amd_mec_queue_t *q){
    uint32_t v;
    if(rd(g,ACTIVE,&v)<0 || (v&1U))return -1;
    while(q->programmed){
        unsigned i=q->programmed-1;
        if(put(g,regs[i],q->saved[i])<0)return -1;
        q->programmed=i;
    }
    if(put(g,POLL,q->saved_poll)<0)return -1;
    if(q->doorbells_changed){
        if(put(g,PQ_STATUS,q->saved_doorbell[2])<0 ||
           put(g,DB_LOWER,q->saved_doorbell[0])<0 ||
           put(g,DB_UPPER,q->saved_doorbell[1])<0)return -1;
        q->doorbells_changed=0;
    }
    if(q->aperture_changed){
        if(aperture(g,q->saved_aperture)<0)return -1;
        q->aperture_changed=0;
    }
    return 0;
}
static int fw_ready(const amd_gpu_t *g){
    return g->gfx_firmware.ready && g->gfx_firmware.count &&
           g->gfx_firmware.loaded==g->gfx_firmware.count;
}
static int all_idle(amd_gpu_t *g,uint32_t old){
    uint32_t v;
    int ok=1;
    for(unsigned me=1;me<=2 && ok;me++)for(unsigned pipe=0;pipe<4 && ok;pipe++)for(unsigned q=0;q<8;q++){
        if(put(g,SELECT,(me<<2)|pipe|(q<<8))<0 ||
           rd(g,ACTIVE,&v)<0 || (v&1U)){ok=0;break;}
    }
    if(put(g,SELECT,old)<0){amd_quarantine(g);return 0;}
    return ok;
}
enum amd_hw_status amd_mec_start(amd_gpu_t *g){
    if(!g || g->hw_unsafe || !amd_dma_healthy(&g->gart.allocator) || !g->gart_active || !g->gart.frozen || !g->tmr.active ||
       !fw_ready(g) || !g->mec_queue.ready || g->mec_queue.attempted ||
       !g->client_vm.active || !amd_pci_accessible(g->dev))return AMD_HW_UNAVAILABLE;
    amd_mec_queue_t *q=&g->mec_queue;
    uint32_t status,rlc,mec,selector,poll,v;
    if(rd(g,GRBM_STATUS,&status)<0 || (status&0xe0000000U) ||
       amd_soc15_read(g,0xa000U,0x4c00U,&rlc)<0 || rlc==0xffffffffU || !(rlc&1U) ||
       rd(g,MEC,&mec)<0 || (mec&0xa03f0000U) ||
       rd(g,SELECT,&selector)<0 || rd(g,POLL,&poll)<0)return AMD_HW_BUSY;
    if(!all_idle(g,selector))return g->hw_unsafe?AMD_HW_RESTORE_FAILED:AMD_HW_BUSY;
    q->saved_selector=selector;q->saved_mec=mec;q->saved_poll=poll;
    if(put(g,SELECT,selection(q))<0)return uncertain(g);
    if(rd(g,ACTIVE,&v)<0 || (v&1U))goto refuse;
    for(unsigned i=0;i<AMD_MEC_SAVED;i++)if(rd(g,regs[i],&q->saved[i])<0)goto refuse;
    /* Refuse pending or stale queue work even if ACTIVE is clear. */
    if(rd(g,DEQUEUE,&v)<0 || (v&~status_bits(DEQUEUE)) || q->saved[20] || q->saved[21] || q->saved[22])goto refuse;
    uint64_t va;
    if(amd_bo_gpu_address(g,&q->backing,0,4*AMD_GPU_PAGE,&va)<0 || va!=q->va)goto refuse;
    q->attempted=1;q->wptr=0;
    uint32_t *m=q->backing.cpu;
    /* The CP may have written queue state back to the MQD on dequeue. */
    amd_mec_mqd_init(q);
    for(unsigned i=AMD_GPU_PAGE/4;i<4*AMD_GPU_PAGE/4;i++)m[i]=0;
    if(q->doorbell_requested){
        if(!q->doorbell_mmio || !g->nbio.valid ||
           amd_soc15_read(g,AMD_NBIO_SEG2,DB_APER,&q->saved_aperture)<0 ||
           q->saved_aperture==0xffffffffU)goto rollback;
        if(!(q->saved_aperture&1U)){
            q->aperture_changed=1;
            if(aperture(g,q->saved_aperture|1U)<0)goto rollback;
        }
        if(rd(g,DB_LOWER,&q->saved_doorbell[0])<0 || rd(g,DB_UPPER,&q->saved_doorbell[1])<0 ||
           rd(g,PQ_STATUS,&q->saved_doorbell[2])<0)goto rollback;
        q->doorbells_changed=1;
        if(put(g,DB_LOWER,q->doorbell_index<<2)<0 ||
           put(g,DB_UPPER,(q->doorbell_index<<2)+4U)<0)goto rollback;
    }
    uint32_t db=q->doorbell_requested?(0x40000000U|(q->doorbell_index<<2)):0;
    m[143]=db;
    uint32_t values[]={m[128],m[129],m[162],m[136],m[137],m[139],m[140],m[141],m[142],
        db,m[145],m[131],m[132],0,0,0,m[149],m[165],m[166],m[167],0,0,0,0};
    dma_wmb();
    if(put(g,POLL,poll&~0x80000000U)<0)goto rollback;
    for(unsigned i=0;i<AMD_MEC_SAVED;i++){
        q->programmed=i+1;
        if(put(g,regs[i],values[i])<0)goto rollback;
    }
    /* Start EOP fetcher (self-clearing trigger), activate HQD, then
     * release MEC1 halt only. Never reset graphics or enable MEC2. */
    if(amd_soc15_write(g,GC,EOP_RPTR,0x80000000U)<0 ||
       amd_soc15_write(g,GC,ACTIVE,1)<0 || rd(g,ACTIVE,&v)<0 || !(v&1U) ||
       /* Without the global enable the CP ignores every queue doorbell. */
       (q->doorbell_requested && put(g,PQ_STATUS,q->saved_doorbell[2]|DOORBELL_ENABLE)<0) ||
       put(g,MEC,mec&~MEC_HALT)<0 || put(g,SELECT,selector)<0)goto fail;
    q->active=1;return AMD_HW_READY;
rollback:
    if(restore_inactive(g,q)<0 || put(g,SELECT,selector)<0)return uncertain(g);
    q->attempted=0;return AMD_HW_UNAVAILABLE;
refuse:
    if(put(g,SELECT,selector)<0)return uncertain(g);
    return AMD_HW_BUSY;
fail:
    /* Unknown activation state; keep ring, MQD, EOP, context and firmware
     * pinned. Do not write a live HQD root back speculatively. */
    (void)put(g,SELECT,selector);
    return uncertain(g);
}
enum amd_hw_status amd_mec_stop(amd_gpu_t *g){
    if(!g || g->hw_unsafe || !g->mec_queue.active || g->mec_queue.inflight)
        return AMD_HW_UNAVAILABLE;
    amd_mec_queue_t *q=&g->mec_queue;uint32_t v,selector;
    if(rd(g,SELECT,&selector)<0 || put(g,SELECT,selection(q))<0)return uncertain(g);
    if(amd_soc15_write(g,GC,DEQUEUE,1)<0)goto fail;
    amd_timeout_t t=amd_timeout_start(100000000ULL,1000000U);
    int inactive=0;
    while(amd_timeout_next(&t)){
        if(rd(g,ACTIVE,&v)<0)goto fail;
        if(!(v&1U)){inactive=1;break;}
        asm volatile("pause");
    }
    if(!inactive || put(g,DEQUEUE,0)<0 || put(g,MEC,q->saved_mec)<0)goto fail;
    if(restore_inactive(g,q)<0 || put(g,SELECT,selector)<0)goto fail;
    q->active=0;q->attempted=0;q->wptr=0;return AMD_HW_READY;
fail:
    (void)put(g,SELECT,selector);return uncertain(g);
}
/* Trusted kernel dispatch. One outstanding IB at a time; use a private
 * context and a typed PM4 encoder instead of accepting raw user PM4. */
enum amd_hw_status amd_mec_dispatch(amd_gpu_t *g,amd_gpu_context_t *ctx,
                    uint32_t ib_handle,uint32_t fence_handle,const amd_compute_dispatch_t *d){
    if(!g || !ctx || !d || g->hw_unsafe || !amd_dma_healthy(&g->gart.allocator) || !g->mec_queue.active ||
       __atomic_load_n(&g->ih_hw.vm_fault_count,__ATOMIC_ACQUIRE) ||
       g->mec_queue.inflight || !g->client_vm.active || g->client_vm.ctx!=ctx ||
       !ctx->vm.frozen || ctx->published)return AMD_HW_UNAVAILABLE;
    amd_mec_queue_t *q=&g->mec_queue;
    const amd_context_bo_t *ib=amd_context_get(ctx,ib_handle),*f=amd_context_get(ctx,fence_handle);
    if(!ib || !f || ib==f || ib->flags!=AMD_GPUVM_READ ||
       !(f->flags&AMD_GPUVM_WRITE) || d->fence_va!=f->va ||
       amd_context_validate_bo(ctx,ib)<0 || amd_context_validate_bo(ctx,f)<0 ||
       !d->fence_value || d->fence_value<=q->last_fence ||
       q->wptr>0xfffffff7U)return AMD_HW_UNAVAILABLE;
    /* The shader span must be within one owned RX BO, not merely mapped. */
    int code_owned=0;
    for(unsigned i=0;i<AMD_CONTEXT_BUFFERS;i++){
        const amd_context_bo_t *b=&ctx->bo[i];
        if(b->handle && b->flags==(AMD_GPUVM_READ|AMD_GPUVM_EXEC) &&
           d->code_va>=b->va && d->code_va-b->va<b->size &&
           d->code_bytes<=b->size-(d->code_va-b->va) &&
           amd_context_validate_bo(ctx,b)==0){code_owned=1;break;}
    }
    if(!code_owned)return AMD_HW_UNAVAILABLE;
    amd_pm4_t commands,packet;
    uint32_t words[8];
    if(amd_pm4_init(&commands,ib->cpu,AMD_GPU_PAGE/4)<0 ||
       amd_pm4_compute(&commands,&ctx->vm,d)<0 || amd_pm4_pad(&commands,8)<0 ||
       amd_gpuvm_validate_range(&ctx->vm,ib->va,commands.used*4,AMD_GPUVM_READ)<0 ||
       amd_pm4_init(&packet,words,8)<0 || amd_pm4_ib(&packet,ib->va,commands.used,AMD_CLIENT_VMID)<0 ||
       amd_pm4_pad(&packet,8)<0)return AMD_HW_UNAVAILABLE;
    volatile uint64_t *fence=f->cpu;
    uint32_t *ring=(uint32_t*)((uint8_t*)q->backing.cpu+AMD_GPU_PAGE);
    uint32_t selector,rptr,lo,hi,v;
    if(rd(g,SELECT,&selector)<0 || put(g,SELECT,selection(q))<0)return uncertain(g);
    if(rd(g,ACTIVE,&v)<0 || !(v&1U) || rd(g,RPTR,&rptr)<0 ||
       rd(g,WPTR_LO,&lo)<0 || rd(g,WPTR_HI,&hi)<0 || hi || lo!=q->wptr ||
       (rptr&(AMD_MEC_RING_DW-1))!=(q->wptr&(AMD_MEC_RING_DW-1))){
        if(put(g,SELECT,selector)<0)return uncertain(g);
        return AMD_HW_BUSY;
    }
    *fence=0;
    for(unsigned i=0;i<8;i++)ring[(q->wptr+i)&(AMD_MEC_RING_DW-1)]=words[i];
    q->wptr+=8;q->inflight=1;ctx->published=1;q->submitted++;
    dma_wmb();
    if(q->doorbell_requested){
        volatile uint64_t *wb=(volatile uint64_t*)((uint8_t*)q->backing.cpu+3*AMD_GPU_PAGE+8);
        *wb=q->wptr;dma_wmb();
        mmio_write64(q->doorbell_mmio,q->doorbell_index*4U,q->wptr);
    }else if(amd_soc15_write(g,GC,WPTR_LO,q->wptr)<0 ||
             amd_soc15_write(g,GC,WPTR_HI,0)<0)goto fail;
    amd_timeout_t t=amd_timeout_start(1000000000ULL,10000000U);
    unsigned poll=0;
    while(amd_timeout_next(&t)){
        if(!(poll++&1023U) && !amd_dma_healthy(&g->gart.allocator))goto fail;
        if(__atomic_load_n(&g->ih_hw.vm_fault_count,__ATOMIC_ACQUIRE))goto fail;
        uint64_t value=*fence;
        if(value && value!=d->fence_value)goto fail;
        if(value==d->fence_value){
            dma_rmb();
            if(!amd_dma_healthy(&g->gart.allocator) || rd(g,RPTR,&rptr)<0)goto fail;
            if((rptr&(AMD_MEC_RING_DW-1))==(q->wptr&(AMD_MEC_RING_DW-1))){
                if(put(g,SELECT,selector)<0)return uncertain(g);
                q->inflight=0;ctx->published=0;q->completed++;q->last_fence=d->fence_value;return AMD_HW_READY;
            }
        }
        asm volatile("pause");
    }
    (void)put(g,SELECT,selector);amd_quarantine(g);return AMD_HW_TIMEOUT;
fail:
    (void)put(g,SELECT,selector);return uncertain(g);
}
