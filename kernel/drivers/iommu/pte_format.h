#ifndef MYOS_IOMMU_PTE_FORMAT_H
#define MYOS_IOMMU_PTE_FORMAT_H
#include <drivers/iommu.h>
#define IOMMU_PA_MASK 0x000ffffffffff000ULL
#define VTD_PTE_LARGE (1ULL<<7)
#define AMD_V1_R (1ULL<<61)
#define AMD_V1_W (1ULL<<62)
/* Common walker owns lifetime, PMM references and IOVA allocation. The
 * encoding backend owns the representation, including retired leaves. */
typedef struct {
    unsigned levels, iova_bits;
    uint64_t pa_mask, present_mask, retired_mask;
    int (*terminal)(uint64_t,unsigned);
    uint64_t (*table)(uint64_t,unsigned);
    uint64_t (*leaf)(uint64_t,unsigned,unsigned);
    unsigned (*permissions)(uint64_t);
} iommu_pte_ops_t;
static inline int vtd_terminal(uint64_t e,unsigned level){return level==1 || !!(e&VTD_PTE_LARGE);}
static inline int amd_v1_terminal(uint64_t e,unsigned level){return level==1 || (e && !(e&(7ULL<<9)));}
static inline uint64_t vtd_table(uint64_t pa,unsigned level){(void)level;return pa|3;}
static inline uint64_t amd_v1_table(uint64_t pa,unsigned level){return pa|AMD_V1_R|AMD_V1_W|((uint64_t)(level-1)<<9)|1;}
static inline uint64_t vtd_leaf(uint64_t pa,unsigned level,unsigned prot){return pa|(prot&3)|(level>1?VTD_PTE_LARGE:0);}
static inline uint64_t amd_v1_leaf(uint64_t pa,unsigned level,unsigned prot){(void)level;return pa|1|((prot&IOMMU_READ)?AMD_V1_R:0)|((prot&IOMMU_WRITE)?AMD_V1_W:0);}
static inline unsigned vtd_permissions(uint64_t e){return (unsigned)(e&3);}
static inline unsigned amd_v1_permissions(uint64_t e){return ((e&AMD_V1_R)?IOMMU_READ:0)|((e&AMD_V1_W)?IOMMU_WRITE:0);}
static const iommu_pte_ops_t vtd_pte_ops={4,48,IOMMU_PA_MASK,3,IOMMU_PA_MASK|VTD_PTE_LARGE,vtd_terminal,vtd_table,vtd_leaf,vtd_permissions};
static const iommu_pte_ops_t amd_v1_pte_ops={4,48,IOMMU_PA_MASK,1,IOMMU_PA_MASK,amd_v1_terminal,amd_v1_table,amd_v1_leaf,amd_v1_permissions};
static inline const iommu_pte_ops_t *iommu_pte_format(enum iommu_format fmt){
    switch(fmt){case IOMMU_FMT_VTD_SL:return &vtd_pte_ops;case IOMMU_FMT_AMD_V1:return &amd_v1_pte_ops;default:return NULL;}
}
#endif
