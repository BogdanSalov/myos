#include "../kernel/drivers/iommu/ivmd_policy.h"
#define CHECK(x) do{if(!(x))return __LINE__;}while(0)
int main(void){
    for(unsigned t=0x20;t<=0x22;t++)
        CHECK(ivmd_identity_compatible(t,7,0x400,0x407,0x100000,0x2000));
    for(unsigned flags=0;flags<256;flags++)
        CHECK(!!ivmd_identity_compatible(0x21,flags,0,0,0x100000,4096)==(flags==7));
    CHECK(!ivmd_identity_compatible(0x22,7,2,1,0x100000,4096));
    CHECK(!ivmd_identity_compatible(0x21,7,0,0,0x100001,4096));
    CHECK(!ivmd_identity_compatible(0x21,7,0,0,0,0));
    CHECK(!ivmd_identity_compatible(0x21,7,0,0,(1ULL<<52)-4096,8192));
    CHECK(!ivmd_identity_compatible(0x21,7,0,0,0,4097));
    CHECK(!ivmd_identity_compatible(0x21,7,0,0,0,~0ULL));
    return 0;
}
