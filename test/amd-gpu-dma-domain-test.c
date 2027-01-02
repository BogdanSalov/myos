/* Which DMA the driver chooses (memory/dma_domain.c) in every state the IOMMU
 * code can leave a unit in. Tables and registers are mocked. */
#include "../kernel/drivers/video/amd/amd_internal.h"
#include <drivers/acpi.h>
#include <drivers/iommu.h>
#define CHECK(x) do {if(!(x)) return __LINE__;}while(0)

static uint8_t ivrs[48+40];
static acpi_table_t table={.data=ivrs,.length=sizeof(ivrs),.checksum_ok=1};
static uint64_t control[4];     /* CONTROL is at 0x18 */
static iommu_unit_t unit;
static unsigned units;
static int present,strict,requested,available,attached;

acpi_table_t *acpi_find(const char *n){return present && n[0]=='I'?&table:NULL;}
unsigned iommu_unit_count(void){return units;}
const iommu_unit_t *iommu_unit_get(unsigned i){return i<units?&unit:NULL;}
int iommu_dma_strict(void){return strict;}
int iommu_translation_requested(void){return requested;}
int iommu_translation_available(void){return available;}
int iommu_domain_healthy(const iommu_domain_t *d){return d!=NULL;}
int iommu_domain_faulted(const iommu_domain_t *d){(void)d;return 0;}
void iommu_domain_quarantine(iommu_domain_t *d){(void)d;}
void iommu_poll_events(void){}
int iommu_pci_group(uint16_t s,uint8_t b,uint8_t d,uint8_t f,iommu_group_info_t *o){
    (void)s;(void)b;(void)d;(void)f;(void)o;return -1;
}
int pci_iommu_attach_kernel_gpu(pci_dev_t *d,iommu_domain_t **o){
    (void)d;attached++;*o=(iommu_domain_t*)&unit;return 0;
}
int pci_count(void){return 0;}
pci_dev_t *pci_get(int i){(void)i;return NULL;}
void *pci_dma_alloc(pci_dev_t *d,size_t n,uint64_t m,uint64_t *b){(void)d;(void)n;(void)m;(void)b;return NULL;}
int pci_dma_free(pci_dev_t *d,void *c,size_t n,uint64_t b){(void)d;(void)c;(void)n;(void)b;return -1;}
void *vmm_map_mmio(uint64_t p,uint64_t n,int wc){(void)p;(void)n;(void)wc;return control;}
int printk(const char *f,...){(void)f;return 0;}
void amd_quarantine(amd_gpu_t *g){g->hw_unsafe=1;}
const char *amd_hw_status_name(enum amd_hw_status s){(void)s;return "";}
const amd_hub_regs_t *const amd_hubs[AMD_HUB_COUNT];
void amd_hub_snapshot(amd_gpu_t *g,const amd_hub_regs_t *h,amd_hub_state_t *s){
    (void)g;(void)h;s->state=AMD_HW_READY;
}
void amd_ih_hw_inspect(amd_gpu_t *g){g->ih_hw.state=AMD_HW_READY;}
void amd_psp_hw_inspect(amd_gpu_t *g){g->psp_hw.state=AMD_HW_READY;g->psp_hw.ring_empty=1;}
void amd_sdma_inspect(amd_gpu_t *g){g->sdma_hw.valid=1;g->sdma_hw.status=1;}
int amd_soc15_read(const amd_gpu_t *g,uint32_t b,uint32_t r,uint32_t *v){(void)g;(void)b;(void)r;*v=0;return 0;}

static enum amd_dma_domain probe(enum iommu_state state){
    static amd_gpu_t g;
    static pci_dev_t d;
    for(size_t i=0;i<sizeof(g);i++)((uint8_t*)&g)[i]=0;
    for(size_t i=0;i<sizeof(d);i++)((uint8_t*)&d)[i]=0;
    g.dev=&d;unit.kind=IOMMU_AMD;unit.state=state;attached=0;
    enum amd_dma_domain r=amd_dma_domain_probe(&g);
    /* Without a proven domain no buffer may be handed out */
    return d.dma_prepared==(r==AMD_DMA_IDENTITY || r==AMD_DMA_TRANSLATED)?r:AMD_DMA_UNCHECKED;
}
int main(void){
    ivrs[4]=sizeof(ivrs);ivrs[48]=0x40;ivrs[50]=40;ivrs[48+9]=0x10;ivrs[48+10]=0xfd;
    present=requested=1;units=1;
    control[3]=0x220000000400ULL;       /* an idle Lucienne */
    /* The startup policy left the idle unit alone (seen on real hardware) */
    CHECK(probe(IOMMU_DISCOVERED)==AMD_DMA_IDENTITY && !attached);
    CHECK(probe(IOMMU_UNSUPPORTED)==AMD_DMA_IDENTITY);
    CHECK(probe(IOMMU_FAILED)==AMD_DMA_UNKNOWN);
    CHECK(probe(IOMMU_FIRMWARE_ACTIVE)==AMD_DMA_UNKNOWN);
    CHECK(probe(IOMMU_PASSTHROUGH)==AMD_DMA_UNKNOWN);
    strict=1;CHECK(probe(IOMMU_DISCOVERED)==AMD_DMA_UNKNOWN);strict=0;
    /* The live enable bit wins over what was recorded at boot */
    control[3]|=1;CHECK(probe(IOMMU_DISCOVERED)==AMD_DMA_UNKNOWN);
    /* A working unit is used, never bypassed */
    available=1;CHECK(probe(IOMMU_PASSTHROUGH)==AMD_DMA_TRANSLATED && attached==1);
    return 0;
}
