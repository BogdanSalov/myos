#include "../kernel/drivers/video/amd/amd_internal.h"
#define CHECK(x) do {if(!(x))return __LINE__;}while(0)
static boot_info_t boot;
static pci_dev_t dev={.segment=0,.bus=3,.dev=0,.func=0};
static const amd_asic_t asic={.device=AMD_DEVICE_LUCIENNE};
static void put16(uint8_t *p,uint16_t v){p[0]=v;p[1]=v>>8;}
static void put32(uint8_t *p,uint32_t v){put16(p,v);put16(p+2,v>>16);}
static void put64(uint8_t *p,uint64_t v){put32(p,v);put32(p+4,v>>32);}
static void reset(amd_gpu_t *g){
    *g=(amd_gpu_t){.asic=&asic,.dev=&dev,.gmc={.valid=1,.fb_base=0x80000000ULL,
        .fb_offset=0x400000000ULL,.fb_size=64ULL<<20}};
    amd_vram_init(&g->vram,64ULL<<20);
    amd_vram_scanout(&g->vram,0x10000000,64ULL<<20,0x10000000,10ULL<<20);
    amd_vram_platform_exclusions(&g->vram,2ULL<<20);
    boot=(boot_info_t){.ram_count=1,.ram={{.base=0x100000,.size=0x10000000}},
        .gpu_tmr={.valid=1,.bus=3,.offset=12ULL<<20,.physical=0x400c00000ULL,
                  .size=AMD_PSP_TMR_BYTES}};
}
int main(void){
    amd_gpu_t g;reset(&g);
    CHECK(g.vram.platform_exclusions_valid && g.vram.observed_bytes==(12ULL<<20));
    CHECK(g.vram.firmware_top_bytes==(2ULL<<20));
    CHECK(amd_tmr_claim(&g,NULL)<0 && g.tmr_owner_status==AMD_TMR_OWNER_NO_GRANT);
    boot.gpu_tmr.bus=4;
    CHECK(amd_tmr_claim(&g,&boot)<0 && g.tmr_owner_status==AMD_TMR_OWNER_DEVICE);
    reset(&g);boot.gpu_tmr.physical+=4096;
    CHECK(amd_tmr_claim(&g,&boot)<0 && g.tmr_owner_status==AMD_TMR_OWNER_LAYOUT);
    reset(&g);boot.gpu_tmr.offset=0;boot.gpu_tmr.physical=g.gmc.fb_offset;
    CHECK(amd_tmr_claim(&g,&boot)<0 && g.tmr_owner_status==AMD_TMR_OWNER_EXCLUSION);
    reset(&g);boot.gpu_tmr.offset=60ULL<<20;boot.gpu_tmr.physical=g.gmc.fb_offset+boot.gpu_tmr.offset;
    CHECK(amd_tmr_claim(&g,&boot)<0 && g.tmr_owner_status==AMD_TMR_OWNER_EXCLUSION);
    reset(&g);boot.ram[0]=(ram_range_t){.base=boot.gpu_tmr.physical+4096,.size=4096};
    CHECK(amd_tmr_claim(&g,&boot)<0 && g.tmr_owner_status==AMD_TMR_OWNER_RAM);
    reset(&g);g.vram.scanout_known=0;
    CHECK(amd_tmr_claim(&g,&boot)<0 && !g.tmr_owner_verified && !g.vram.available);
    reset(&g);
    CHECK(amd_tmr_claim(&g,&boot)==0 && g.tmr_owner_verified && g.vram.available &&
          g.vram.pool.region.start==(12ULL<<20) && g.vram.pool.region.size==AMD_PSP_TMR_BYTES);
    uint64_t off;
    CHECK(amd_vram_alloc(&g.vram,AMD_PSP_TMR_BYTES,AMD_PSP_TMR_BYTES,&off)==0 && off==(12ULL<<20));
    CHECK(amd_vram_alloc(&g.vram,4096,4096,&off)<0);
    CHECK(amd_vram_free(&g.vram,12ULL<<20,AMD_PSP_TMR_BYTES)==0);
    CHECK(amd_tmr_claim(&g,&boot)<0);
    uint8_t bios[160]={0};
    put16(bios+4,16);put16(bios+4+4+4*2,32);
    put16(bios+32,88);bios[34]=3;bios[35]=4;put32(bios+32+84,2048);
    amd_atom_t a={.image=bios,.size=sizeof(bios),.data=4};
    CHECK(amd_atom_fw_top(&a,&off)==0 && off==(2ULL<<20));
    bios[35]=5;put32(bios+32+20,3072);
    CHECK(amd_atom_fw_top(&a,&off)==0 && off==(3ULL<<20));
    put16(bios+32,87);CHECK(amd_atom_fw_top(&a,&off)<0);
    /* Synthetic UBS root with mandatory records, one RAM RDR and TMR grant.
     * No GOP descriptor required for parsing; hardware claim still requires scanout. */
    uint8_t u[392]={0};
    u[0]='U';u[1]='B';u[2]='S';u[4]=13;u[5]=10;u[6]=26;u[7]=10;
    put32(u+8,1);put32(u+12,72);put64(u+16,sizeof(u));put64(u+24,72);
    put64(u+32,sizeof(u)-72);put32(u+40,7);
    put32(u+44,1);put32(u+48,1);put32(u+52,0x10001);put32(u+56,0x10001);
    put32(u+60,1);put32(u+64,1);put32(u+68,1);
    unsigned pos=72;
    const uint32_t ids[]={1,2,3,4,6};
    for(unsigned i=0;i<5;i++,pos+=24){
        put32(u+pos,ids[i]);put32(u+pos+4,1);put16(u+pos+8,24);
        put16(u+pos+10,1);put32(u+pos+12,24);put32(u+pos+16,i+1);
    }
    uint8_t *r=u+pos;
    put32(r,5);put32(r+4,1);put16(r+8,24);put32(r+12,136);put32(r+16,6);
    put16(r+32,1);put16(r+34,1);put16(r+36,1);put16(r+38,1);
    put64(r+40,0x100000);put64(r+48,0x10000000);
    put16(r+56,1);put16(r+58,2);put32(r+60,0x1b);put16(r+66,2);put16(r+70,5);
    r+=136;
    put32(r,0x80004d54);put32(r+4,1);put16(r+8,24);put32(r+12,64);put32(r+16,7);
    r[26]=3;put32(r+28,3);put64(r+32,12ULL<<20);put64(r+40,0x400c00000ULL);
    put64(r+48,AMD_PSP_TMR_BYTES);
    CHECK(ubs_parse(u,&boot)==1 && boot.gpu_tmr.valid && boot.gpu_tmr.bus==3);
    CHECK(boot.gpu_tmr.physical==0x400c00000ULL);
    put32(r+28,1);CHECK(ubs_parse(u,&boot)==0);
    put32(r+28,3);put64(r+40,0x400000);CHECK(ubs_parse(u,&boot)==0);
    return 0;
}
