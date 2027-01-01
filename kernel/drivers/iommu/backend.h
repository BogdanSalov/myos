#ifndef MYOS_IOMMU_BACKEND_H
#define MYOS_IOMMU_BACKEND_H
#include <drivers/iommu.h>
/* Per-format hardware context implementation. On an error the caller must
 * assume publication occurred and retain backing memory. Context replacement
 * is synchronous; root=0 with change=1 means block, not identity.
 * Future v2 may add private domain resources behind this interface. */
struct iommu_backend_ops {
    const char *name;
    int (*context)(unsigned,uint16_t,uint64_t,unsigned,int);
    int (*status)(unsigned);
    unsigned (*did_limit)(const iommu_unit_t *);
    unsigned (*large_levels)(const iommu_unit_t *);
};
int iommu_vtd_context(unsigned,uint16_t,uint64_t,unsigned,int);
int iommu_amd_context(unsigned,uint16_t,uint64_t,unsigned,int);
int iommu_amd_status(unsigned);
static inline unsigned amd_did_limit(const iommu_unit_t *u){(void)u;return 65536;}
static inline unsigned vtd_did_limit(const iommu_unit_t *u){unsigned nd=u->cap&7;return nd>=6?65536u:1u<<(4+2*nd);}
static inline unsigned amd_large_levels(const iommu_unit_t *u){(void)u;return (1u<<2)|(1u<<3);}
static inline unsigned vtd_large_levels(const iommu_unit_t *u){return (unsigned)((u->cap>>34)&3)<<2;}
static const struct iommu_backend_ops amd_v1_backend={"amd-v1",iommu_amd_context,iommu_amd_status,amd_did_limit,amd_large_levels};
static const struct iommu_backend_ops vtd_backend={"vtd-sl",iommu_vtd_context,iommu_vtd_qi_status,vtd_did_limit,vtd_large_levels};
static inline const struct iommu_backend_ops *iommu_backend_for(enum iommu_format f){
    switch(f){case IOMMU_FMT_VTD_SL:return &vtd_backend;case IOMMU_FMT_AMD_V1:return &amd_v1_backend;default:return NULL;}
}
#endif
