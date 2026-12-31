#include "../kernel/drivers/video/amd/amd_internal.h"
#define CHECK(x) do {if(!(x))return __LINE__;}while(0)
static pci_dev_t dev;
static const amd_asic_t asic={.device=AMD_DEVICE_LUCIENNE};
static uint32_t hdp[256],resp,param,message;
static unsigned writes,msgs,mode;
static uint64_t now;
uint64_t amd_now_ns(void){now+=1000000ULL;return now;}
int amd_pci_accessible(pci_dev_t *d){return d==&dev;}
int amd_soc15_read(const amd_gpu_t *g,uint32_t base,uint32_t r,uint32_t *v){
    (void)g;
    if(base==0xf20 && r<256){*v=hdp[r];return 0;}
    if(base!=AMD_SMU_SEG)return -1;
    if(r==AMD_SMU_RESP){*v=resp;return 0;}
    if(r==AMD_SMU_MSG){*v=message;return 0;}
    if(r==AMD_SMU_PARAM){*v=param;return 0;}
    return -1;
}
int amd_soc15_write(const amd_gpu_t *g,uint32_t base,uint32_t r,uint32_t v){
    (void)g;
    if(base!=AMD_SMU_SEG)return -1;
    writes++;
    if(r==AMD_SMU_RESP){resp=v;return 0;}
    if(r==AMD_SMU_PARAM){param=v;return 0;}
    if(r!=AMD_SMU_MSG || (v!=2 && v!=3))return -1;
    msgs++;message=v;
    if(mode==1)return 0;
    if(mode==2){resp=0xfe;return 0;}
    if(mode==3 && v==3){resp=0xfd;return 0;}
    if(mode==4){resp=0x55;return 0;}
    resp=1;param=v==2?0x12345678:12;
    return 0;
}
static void reset(amd_gpu_t *g){
    *g=(amd_gpu_t){.asic=&asic,.dev=&dev,.gmc={.valid=1,.fb_base=0x123400000ULL}};
    for(unsigned i=0;i<256;i++)hdp[i]=0;
    hdp[0x40]=0x1234000;hdp[0xd3]=1;
    resp=1;param=message=writes=msgs=mode=0;now=0;
}
int main(void){
    amd_gpu_t g;
    CHECK(AMD_SMU_SEG==0x16000U && AMD_SMU_SEG+AMD_SMU_MSG==0x16282U);
    CHECK(AMD_SMU_SEG+AMD_SMU_RESP==0x1629aU && AMD_SMU_SEG+AMD_SMU_PARAM==0x16292U);
    reset(&g);
    amd_hdp_discover(&g);
    CHECK(g.hdp.valid && g.hdp.matches_gmc && g.hdp.flush_invalidates && !writes);
    hdp[0x42]=1;amd_hdp_discover(&g);
    CHECK(g.hdp.valid && !g.hdp.matches_gmc);
    hdp[0x42]=0xffffffffU;amd_hdp_discover(&g);
    CHECK(!g.hdp.valid && !writes);
    reset(&g);amd_smu_discover(&g);
    CHECK(g.smu.valid && g.smu.response==1 && !writes);
    CHECK(amd_smu_query_versions(&g)==AMD_HW_READY && msgs==2 && writes==6);
    CHECK(g.smu.fw_valid && g.smu.fw_version==0x12345678 && g.smu.if_valid && g.smu.if_version==12);
    CHECK(amd_smu_query_versions(&g)==AMD_HW_UNAVAILABLE && msgs==2);
    reset(&g);resp=0;message=7;
    CHECK(amd_smu_query_versions(&g)==AMD_HW_BUSY && !writes);
    reset(&g);resp=0;
    CHECK(amd_smu_query_versions(&g)==AMD_HW_READY && msgs==2);
    reset(&g);resp=0xfd;
    CHECK(amd_smu_query_versions(&g)==AMD_HW_READY && msgs==2);
    reset(&g);mode=1;
    CHECK(amd_smu_query_versions(&g)==AMD_HW_TIMEOUT && g.smu.blocked && !g.smu.fw_valid);
    CHECK(amd_smu_query_versions(&g)==AMD_HW_UNAVAILABLE && msgs==1);
    reset(&g);mode=2;
    CHECK(amd_smu_query_versions(&g)==AMD_HW_REJECTED && msgs==1 && !g.smu.fw_valid);
    reset(&g);mode=3;
    CHECK(amd_smu_query_versions(&g)==AMD_HW_REJECTED && g.smu.fw_valid && !g.smu.if_valid);
    reset(&g);mode=4;
    CHECK(amd_smu_query_versions(&g)==AMD_HW_RESTORE_FAILED && g.smu.blocked);
    return 0;
}
