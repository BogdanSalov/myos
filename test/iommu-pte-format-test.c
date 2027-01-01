#include "../kernel/drivers/iommu/pte_format.h"
#define CHECK(x) do {if(!(x))return __LINE__;} while(0)
int main(void){
    CHECK(!iommu_pte_format(IOMMU_FMT_AMD_V2));
    for(unsigned fmt=IOMMU_FMT_VTD_SL;fmt<=IOMMU_FMT_AMD_V1;fmt++){
        const iommu_pte_ops_t *p=iommu_pte_format(fmt);
        CHECK(p && p->levels==4 && p->iova_bits==48 && !p->terminal(0,4));
        uint64_t e=p->table(0x200000,4);
        CHECK((e&p->pa_mask)==0x200000 && (e&p->present_mask) && !p->terminal(e,4));
        for(unsigned level=1;level<=3;level++)for(unsigned prot=1;prot<=3;prot++){
            e=p->leaf(0x40000000,level,prot);
            CHECK(p->terminal(e,level) && (e&p->present_mask));
            CHECK(p->permissions(e)==prot);
            CHECK((e&p->pa_mask)==0x40000000);
            uint64_t retired=e&p->retired_mask;
            CHECK(!(retired&p->present_mask) && p->terminal(retired,level));
        }
    }
    return 0;
}
