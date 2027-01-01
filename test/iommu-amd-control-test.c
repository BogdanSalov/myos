#include "../kernel/drivers/iommu/amd_control.h"
#define CHECK(x) do { if(!(x))return __LINE__; } while(0)
int main(void) {
    const uint64_t ctrl=0x220000000400ULL,efr=0x206d73ef22254adeULL;
    CHECK(amd_iommu_control_idle(ctrl,0,efr));
    CHECK(amd_iommu_control_idle(ctrl,7,efr)); /* stale W1C bits */
    CHECK(!amd_iommu_control_idle(ctrl,0,0));
    CHECK(!amd_iommu_control_idle(ctrl,0,~0ULL));
    CHECK(!amd_iommu_control_idle(ctrl,0,efr&~(1ULL<<44)));
    CHECK(!amd_iommu_control_idle(ctrl,0,efr&~(1ULL<<50)));
    for(unsigned i=0;i<64;i++){
        if(!(amd_iommu_passive_control(efr)&(1ULL<<i)))
            CHECK(!amd_iommu_control_idle(ctrl|(1ULL<<i),0,efr));
    }
    const unsigned active[]={3,4,7,8};
    for(unsigned i=0;i<sizeof(active)/sizeof(active[0]);i++)
        CHECK(!amd_iommu_control_idle(ctrl,1ULL<<active[i],efr));
    CHECK(!amd_iommu_control_idle(ctrl,~0ULL,efr));
    CHECK(!amd_iommu_control_idle(~0ULL,0,efr));
    CHECK(amd_iommu_control_idle(0,0,0));
    return 0;
}
