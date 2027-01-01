#include "../kernel/drivers/iommu/context_format.h"
#define CHECK(x) do{if(!(x))return __LINE__;}while(0)
int main(void){
    uint64_t e=amd_v1_context_word0(0);
    CHECK(e==3 && !(e&((3ULL<<61)|(7ULL<<9))));
    CHECK(vtd_sl_context_word0(0)==0);
    CHECK(vtd_sl_context_word1(0,65535)==0);
    uint64_t root=0x12345000ULL;
    e=amd_v1_context_word0(root);
    CHECK((e&3)==3 && ((e>>9)&7)==4 && ((e>>61)&3)==3);
    CHECK((e&0x000ffffffffff000ULL)==root);
    CHECK(vtd_sl_context_word0(root)==(root|1));
    CHECK(vtd_sl_context_word1(root,65535)==0xffff02);
    return 0;
}
