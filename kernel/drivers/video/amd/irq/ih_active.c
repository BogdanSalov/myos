#include "amd_internal.h"
#include <drivers/dma_mem.h>
#include <kmsg.h>

static int rd(amd_gpu_t *g,uint32_t reg,uint32_t *v) {
    return amd_soc15_read(g,AMD_IH_SEG,reg,v);
}
static int wr(amd_gpu_t *g,uint32_t reg,uint32_t v) {
    return amd_soc15_write(g,AMD_IH_SEG,reg,v);
}
static int set(amd_gpu_t *g,uint32_t base,uint32_t reg,uint32_t v,uint32_t mask) {
    uint32_t actual;
    return amd_soc15_write(g,base,reg,v)<0 ||
        amd_soc15_read(g,base,reg,&actual)<0 || actual==0xffffffffU ||
        ((actual^v)&mask) ? -1:0;
}
static int idle(amd_gpu_t *g) {
    uint32_t c,r1,r2,s,r,w;
    if(rd(g,AMD_IH_CONTROL,&c)<0 || rd(g,AMD_IH_RING1,&r1)<0 ||
       rd(g,AMD_IH_RING2,&r2)<0 || rd(g,AMD_IH_STATUS,&s)<0 ||
       rd(g,AMD_IH_RPTR,&r)<0 || rd(g,AMD_IH_WPTR,&w)<0 ||
       c==0xffffffffU || r1==0xffffffffU || r2==0xffffffffU ||
       s==0xffffffffU || r==0xffffffffU || w==0xffffffffU)
        return 0;
    return !((c|r1|r2)&(AMD_IH_ENABLE|AMD_IH_INTR)) &&
           (s&AMD_IH_IDLE_MASK)==AMD_IH_IDLE_MASK && r==w;
}
/* Ring faults are terminal until reboot. Mask the producer and leave all
 * DMA pages and the vector pinned. No unsafe free or ISR-side reset. */
static void fault(amd_gpu_t *g) {
    __atomic_store_n(&g->ih_hw.fault,1,__ATOMIC_RELEASE);
    __atomic_store_n(&g->ih_hw.running,0,__ATOMIC_RELEASE);
    uint32_t c=g->ih_hw.programmed_control;
    if(wr(g,AMD_IH_CONTROL,c&~(AMD_IH_ENABLE|AMD_IH_INTR))==0 &&
       rd(g,AMD_IH_CONTROL,&c)==0 && c!=0xffffffffU &&
       !(c&(AMD_IH_ENABLE|AMD_IH_INTR)))
        __atomic_store_n(&g->ih_hw.stop_confirmed,1,__ATOMIC_RELEASE);
}
static void consume(const amd_ih_vector_t *v,void *arg) {
    amd_gpu_t *g=arg;
    __atomic_add_fetch(&g->ih_hw.vectors,1,__ATOMIC_RELAXED);
    __atomic_store_n(&g->ih_hw.last_source,((uint32_t)v->client<<8)|v->source,__ATOMIC_RELAXED);
    /* SOC15 VMC / UTCL2 source zero: GPU virtual memory fault. Save the
     * raw fault identity before publishing the count; no ISR-side replay. */
    if(v->source==0 && (v->client==0x12U || v->client==0x1bU)){
        uint64_t va=((uint64_t)v->data[0]<<12)|((uint64_t)(v->data[1]&15U)<<44);
        uint32_t info=((uint32_t)v->client<<16)|((uint32_t)v->vmid<<8)|(v->data[1]&0xa0U);
        __atomic_store_n(&g->ih_hw.vm_fault_address,va,__ATOMIC_RELAXED);
        __atomic_store_n(&g->ih_hw.vm_fault_info,info,__ATOMIC_RELAXED);
        __atomic_store_n(&g->ih_hw.vm_fault_pasid,v->pasid,__ATOMIC_RELAXED);
        __atomic_add_fetch(&g->ih_hw.vm_fault_count,1,__ATOMIC_RELEASE);
    }
}
void amd_ih_handle(amd_gpu_t *g) {
    __atomic_add_fetch(&g->ih_hw.interrupts,1,__ATOMIC_RELAXED);
    if(!__atomic_load_n(&g->ih_hw.running,__ATOMIC_ACQUIRE)) return;
    /* MSI may be retargeted between CPUs by MyOS. Serialize ring reads. */
    if(__atomic_exchange_n(&g->ih_hw.handling,1,__ATOMIC_ACQUIRE)) return;
    if(!__atomic_load_n(&g->ih_hw.running,__ATOMIC_ACQUIRE)) goto out;
    uint32_t raw=*g->ih.wptr_cpu, producer;
    dma_rmb();
    if(amd_ih_producer(raw,g->ih.bytes,&producer)<0 ||
       amd_ih_drain(&g->ih,producer,g->ih.bytes/32,consume,g)<0) {
        fault(g); goto out;
    }
    dma_wmb();
    if(wr(g,AMD_IH_RPTR,g->ih.read_offset)<0) fault(g);
out:
    __atomic_store_n(&g->ih_hw.handling,0,__ATOMIC_RELEASE);
}
/* Explicit opt-in only. Do not turn on PCI bus mastering for all GPU engines.
 * Require existing BME, inactive posted IH rings and idle hardware. */
int amd_ih_start(amd_gpu_t *g) {
    if(!g || g->hw_unsafe || !amd_dma_healthy(&g->gart.allocator) || g->asic->device!=AMD_DEVICE_LUCIENNE ||
       g->prepare_state!=1 || !g->nbio.valid || !g->ih.cpu ||
       g->ih_hw.start_attempted || !amd_pci_accessible(g->dev) || !idle(g))
        return -1;
    pci_dev_t *d=g->dev;
    uint16_t command=pci_config_read16(d->segment,d->bus,d->dev,d->func,4);
    if(command==0xffffU || !(command&4U)) return -1;
    uint32_t control;
    if(amd_ih_config(g->ih.dma,g->ih.wptr_dma,g->ih.bytes,&control)<0)
        return -1;
    uint32_t chicken,nbio;
    if(rd(g,AMD_IH_CHICKEN,&chicken)<0 || chicken==0xffffffffU ||
       amd_soc15_read(g,AMD_NBIO_SEG2,AMD_IH_NBIO_CNTL,&nbio)<0 ||
       nbio==0xffffffffU)
        return -1;
    /* Snapshot all registers changed before arming. Roll back only while
     * the producer is known disabled. After arming, keep the device pinned. */
    struct {uint32_t base,reg,value,mask,old;} regs[]={
        {AMD_IH_SEG,AMD_IH_CHICKEN,chicken|AMD_IH_GPA,AMD_IH_GPA,0},
        {AMD_NBIO_SEG2,AMD_IH_NBIO_DUMMY,0,0xffffffffU,0},
        {AMD_NBIO_SEG2,AMD_IH_NBIO_CNTL,nbio&~9U,9U,0},
        {AMD_IH_SEG,AMD_IH_BASE_LO,(uint32_t)(g->ih.dma>>8),0xffffffffU,0},
        {AMD_IH_SEG,AMD_IH_BASE_HI,(uint32_t)(g->ih.dma>>40),0xffU,0},
        {AMD_IH_SEG,AMD_IH_WB_HI,(uint32_t)(g->ih.wptr_dma>>32),0xffffU,0},
        {AMD_IH_SEG,AMD_IH_WB_LO,(uint32_t)g->ih.wptr_dma,0xfffffffcU,0},
        {AMD_IH_SEG,AMD_IH_DOORBELL,0,AMD_IH_DOORBELL_ENABLE,0},
        {AMD_IH_SEG,AMD_IH_CONTROL,control,0x7fffffffU,0},
        {AMD_IH_SEG,AMD_IH_RPTR,0,AMD_IH_WPTR_OFFSET,0},
        {AMD_IH_SEG,AMD_IH_WPTR,0,AMD_IH_WPTR_OFFSET,0}
    };
    unsigned count=sizeof(regs)/sizeof(regs[0]);
    for(unsigned i=0;i<count;i++)
        if(amd_soc15_read(g,regs[i].base,regs[i].reg,&regs[i].old)<0 ||
           regs[i].old==0xffffffffU) return -1;
    if(!idle(g)) return -1;
    g->ih_hw.dummy_cpu=amd_dma_alloc(&g->gart.allocator,4096,(1ULL<<40)-1,&g->ih_hw.dummy_dma);
    if(!g->ih_hw.dummy_cpu) return -1;
    regs[1].value=(uint32_t)(g->ih_hw.dummy_dma>>8);
    g->ih_hw.start_attempted=1;
    g->ih_hw.programmed_control=control;
    unsigned attempted=0;
    for(unsigned i=0;i<count;i++){
        attempted=i+1;
        if(set(g,regs[i].base,regs[i].reg,regs[i].value,regs[i].mask)<0)
            goto rollback;
    }
    if(amd_ih_msi_attach(g)<0) goto rollback;
    *g->ih.wptr_cpu=0; *g->ih.rptr_cpu=0; g->ih.read_offset=0;
    dma_wmb();
    __atomic_store_n(&g->ih_hw.running,1,__ATOMIC_RELEASE);
    if(set(g,AMD_IH_SEG,AMD_IH_CONTROL,control|AMD_IH_ENABLE|AMD_IH_INTR,
           AMD_IH_ENABLE|AMD_IH_INTR)<0 ||
       __atomic_load_n(&g->ih_hw.fault,__ATOMIC_ACQUIRE)) {
        fault(g);
        /* Do not free DMA memory or undo shared registers after arming. */
        return -2;
    }
    return 0;
rollback:
    while(attempted){
        unsigned i=--attempted;
        if(set(g,regs[i].base,regs[i].reg,regs[i].old,regs[i].mask)<0)
            __atomic_store_n(&g->ih_hw.fault,1,__ATOMIC_RELEASE);
    }
    if(__atomic_load_n(&g->ih_hw.fault,__ATOMIC_ACQUIRE)) amd_quarantine(g);
    /* Even an incomplete MSI setup or dummy-address change may have posted.
     * No attempt at runtime detach until a verified PCI quiesce exists. */
    return -2;
}
