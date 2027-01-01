#include "../kernel/drivers/iommu/ivhd_entry.h"
#define CHECK(x) do { if(!(x)) return __LINE__; } while(0)
int main(void){
    uint8_t fixed[8]={2};
    CHECK(ivhd_entry_size(0x10,fixed,4)==4);
    CHECK(ivhd_entry_size(0x10,fixed,3)==-EINVAL);
    fixed[0]=0x48;
    CHECK(ivhd_entry_size(0x11,fixed,8)==8);
    CHECK(ivhd_entry_size(0x11,fixed,7)==-EINVAL);
    CHECK(ivhd_entry_size(0x40,0,0)==-EINVAL);
    uint8_t hid[25]={0xf0,0,0,0,'A'};
    CHECK(ivhd_entry_size(0x40,hid,22)==22);
    CHECK(ivhd_entry_size(0x11,hid,22)==-ENOSYS);
    for(unsigned n=1;n<22;n++)CHECK(ivhd_entry_size(0x40,hid,n)==-EINVAL);
    hid[20]=2;hid[21]=3;
    CHECK(ivhd_entry_size(0x40,hid,25)==25);
    CHECK(ivhd_entry_size(0x40,hid,24)==-EINVAL);
    hid[20]=0;
    CHECK(ivhd_entry_size(0x40,hid,25)==-EINVAL);
    hid[20]=1;hid[21]=0;
    CHECK(ivhd_entry_size(0x40,hid,22)==-EINVAL);
    hid[20]=3;
    CHECK(ivhd_entry_size(0x40,hid,22)==-EINVAL);
    hid[0]=0xf1;
    CHECK(ivhd_entry_size(0x40,hid,25)==-ENOSYS);
    return 0;
}
