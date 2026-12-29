#include "../kernel/drivers/video/amd/amd_internal.h"
#define CHECK(x) do {if(!(x))return __LINE__;}while(0)
static void put16(uint8_t *p,uint16_t v){p[0]=v;p[1]=v>>8;}
static void put32(uint8_t *p,uint32_t v){put16(p,v);put16(p+2,v>>16);}
int main(void){
    amd_vram_t v;
    amd_vram_init(&v,64U*1024U*1024U);
    CHECK(amd_vram_scanout(&v,0x10000000,0x4000000,0x10001001,8192)==0);
    CHECK(v.scanout_known && v.observed[0].range.start==4096 && v.observed_bytes==12288);
    CHECK(amd_vram_scanout(&v,0x10000000,0x4000000,0x10001001,8192)<0);
    uint8_t bios[128]={0};
    put16(bios+4,28);put16(bios+4+4+11*2,48);
    put16(bios+48,48);bios[50]=2;bios[51]=2;
    put32(bios+52,8);put16(bios+56,8);
    put32(bios+60,16);put32(bios+64,4);
    amd_atom_t a={.image=bios,.size=sizeof(bios),.data=4};
    CHECK(amd_atom_vram_usage(&a,&v)==0 && v.atom_usage_valid);
    CHECK(v.observation_count==3 && v.observed_bytes==16384);
    CHECK(v.firmware_reserved==v.capacity && !v.available);
    uint64_t off;
    CHECK(amd_vram_alloc(&v,4096,4096,&off)<0);
    CHECK(amd_vram_contains_observation(&v,4096,4096));
    CHECK(!amd_vram_contains_observation(&v,20480,4096));
    v.available=1; /* test fixture only: real boot never sets this */
    CHECK(amd_range_init(&v.pool,4096,65536)==0);
    CHECK(amd_vram_alloc(&v,4096,4096,&off)==0 && off==20480);
    CHECK(amd_vram_free(&v,4096,4096)<0);
    CHECK(amd_vram_free(&v,off,4096)==0);
    amd_vram_init(&v,64U*1024U*1024U);
    put32(bios+60,0xc0000000);
    CHECK(amd_atom_vram_usage(&a,&v)<0 && !v.observation_count && !v.atom_usage_valid);
    put32(bios+60,0x40000010);
    CHECK(amd_atom_vram_usage(&a,&v)==0 && v.observation_count==1);
    amd_vram_init(&v,64U*1024U*1024U);
    put16(bios+48,12);bios[51]=1;
    CHECK(amd_atom_vram_usage(&a,&v)==0 && v.observation_count==1);
    CHECK(amd_vram_observe(&v,v.capacity-4096,8192,AMD_VRAM_FIRMWARE)<0);
    CHECK(amd_vram_scanout(&v,0x10000000,4096,0x10000800,4096)<0);
    return 0;
}
