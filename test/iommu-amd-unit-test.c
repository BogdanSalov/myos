/* The AMD-Vi driver (kernel/drivers/iommu/amd.c) against a small model of the
 * hardware, with the registers of a Lucienne laptop. QEMU has an AMD-Vi too, but
 * it writes no events for a refused access and has none of the firmware policy. */
#include <drivers/iommu.h>
#include "../kernel/drivers/iommu/amd.c"
#define CHECK(x) do { if(!(x))return __LINE__; } while(0)

static _Alignas(8) uint8_t regs[3*PAGE_SIZE];
static _Alignas(PAGE_SIZE) uint8_t memory[DTE_LEN+3*PAGE_SIZE];
static size_t used;
static uint64_t now;
static unsigned recorded,fatal_events,overflows,last_rid;
static uint64_t last_address;

static uint64_t *reg(unsigned off){return (uint64_t*)(regs+off);}
/* One step: the run bits follow CONTROL, commands are executed at once */
static void hardware(void){
    uint64_t run=0;
    if(*reg(CONTROL)&EN){
        if(*reg(CONTROL)&EVT_EN)run|=1ULL<<3;
        if(*reg(CONTROL)&CMD_EN)run|=1ULL<<4;
    }
    *reg(STATUS)=(*reg(STATUS)&1)|run;
    while((run&(1ULL<<4)) && *reg(CMD_HEAD)!=*reg(CMD_TAIL)){
        uint32_t *c=(uint32_t*)(memory+(*reg(CMD_BASE)&0xffffff000ULL)+*reg(CMD_HEAD));
        if(c[1]>>28==1)
            *(uint64_t*)(memory+(c[0]&~7U))=c[2]|(uint64_t)c[3]<<32;
        *reg(CMD_HEAD)=(*reg(CMD_HEAD)+16)%RING_LEN;
    }
}
uint64_t clock_ns(void){hardware();return now+=1000;}
void *vmm_map_mmio(uint64_t p,uint64_t n,int wc){(void)p;(void)n;(void)wc;return regs;}
void *dma_alloc_coherent(size_t n,dma_addr_t mask,dma_addr_t *bus){
    (void)mask;*bus=used;used+=n;return used<=sizeof(memory)?memory+*bus:NULL;
}
void dma_free_coherent(void *p,size_t n){(void)p;(void)n;}
void printk(char *f,...){(void)f;}
uint64_t spin_lock_irqsave(spinlock_t *l){(void)l;return 0;}
void spin_unlock_irqrestore(spinlock_t *l,uint64_t f){(void)l;(void)f;}
uint32_t pci_config_read32(uint16_t s,uint8_t b,uint8_t d,uint8_t f,uint16_t o){(void)s;(void)b;(void)d;(void)f;(void)o;return 0;}
int iommu_dma_strict(void){return 0;}
int iommu_fault_record(unsigned u,uint16_t rid,unsigned r,uint64_t a,int fatal){
    (void)u;(void)r;recorded++;fatal_events+=fatal;last_rid=rid;last_address=a;return 1;
}
void iommu_fault_overflow(unsigned u){(void)u;overflows++;}

static void event(unsigned type,uint16_t rid,uint64_t address){
    uint32_t *e=(uint32_t*)((uint8_t*)instances[0].evt+*reg(EVT_TAIL));
    e[0]=rid;e[1]=type<<28|2;e[2]=(uint32_t)address;e[3]=(uint32_t)(address>>32);
    *reg(EVT_TAIL)=(*reg(EVT_TAIL)+16)%RING_LEN;
}

int main(void){
    const uint64_t idle=0x220000000400ULL;
    *reg(CONTROL)=idle;*reg(EFR)=0x206d73ef22254adeULL;
    iommu_unit_t u={.kind=IOMMU_AMD,.base=0xfd000000,.requester=2,.type=0x40,.flags=0xb2};
    iommu_amd_probe(&u,0,1);
    CHECK(u.state==IOMMU_PASSTHROUGH);
    *reg(STATUS)&=~1ULL; /* the driver cleared it: a one written here */
    /* The firmware's own bits stay, PassPW comes from the IVHD flags */
    CHECK(*reg(CONTROL)==(idle|EN|EVT_EN|CMD_EN|1ULL<<8));

    /* A domain keeps the system management and interrupt policy of its requester */
    uint64_t *dte=(uint64_t*)((uint8_t*)instances[0].table+0x100*32);
    CHECK(iommu_amd_context(0,0x100,0x12345000,7,0xd7,1)==0);
    CHECK(dte[0]==(0x12345000ULL|4ULL<<9|3ULL<<61|3));
    CHECK(dte[1]==(7|1ULL<<40) && dte[2]==(7ULL<<56|3ULL<<62) && !dte[3]);
    /* Many more commands than the ring holds */
    for(int i=0;i<1000;i++)CHECK(iommu_amd_context(0,0x100,0x12345000,7,0,0)==0);
    CHECK(iommu_amd_context(0,0x100,0,0,0,1)==0 && !dte[0] && !dte[1] && !dte[2]);

    /* Refused accesses are told, and the unit goes on */
    event(2,0x0300,0x123456789000ULL);
    iommu_amd_poll();
    CHECK(recorded==1 && !fatal_events && last_rid==0x300 && last_address==0x123456789000ULL);
    event(1,0x0301,0);
    iommu_amd_poll();
    CHECK(recorded==2 && fatal_events==1 && *reg(EVT_HEAD)==*reg(EVT_TAIL));
    /* A full log starts again, also for the events after it */
    for(int i=0;i<255;i++)event(2,0x0300,i);
    *reg(STATUS)|=1;
    iommu_amd_poll();
    CHECK(recorded==257 && overflows==1);
    *reg(STATUS)&=~1ULL;
    CHECK((*reg(CONTROL)&EVT_EN) && iommu_amd_status(0)==0);
    event(2,0x0300,5);
    iommu_amd_poll();
    CHECK(recorded==258 && overflows==1);
    return 0;
}
