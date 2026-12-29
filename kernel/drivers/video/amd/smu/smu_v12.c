#include "amd_internal.h"
#include "core/timeout.h"

/* SMU12 Renoir mailbox. Only the two informational commands are allowed.
 * This is serialized by the boot thread; no power/clock/voltage changes. */
static int rd(amd_gpu_t *g,uint32_t r,uint32_t *v) {
    return amd_soc15_read(g,AMD_SMU_SEG,r,v)<0 || *v==0xffffffffU ? -1:0;
}
static int wr(amd_gpu_t *g,uint32_t r,uint32_t v) {
    return amd_soc15_write(g,AMD_SMU_SEG,r,v);
}
void amd_smu_discover(amd_gpu_t *g) {
    if(!g || !g->asic || g->asic->device!=AMD_DEVICE_LUCIENNE ||
       g->hw_unsafe || g->smu.attempted)return;
    g->smu=(amd_smu_t){0};
    if(rd(g,AMD_SMU_RESP,&g->smu.response)==0)g->smu.valid=1;
}
static enum amd_hw_status query(amd_gpu_t *g,uint32_t msg,uint32_t *arg) {
    uint32_t r;
    if(rd(g,AMD_SMU_RESP,&r)<0)return AMD_HW_UNAVAILABLE;
    /* Zero is in progress. Refuse unknown initial response or failure;
     * only a completed successful firmware response is accepted. */
    if(r!=1)return AMD_HW_BUSY;
    if(wr(g,AMD_SMU_RESP,0)<0 || rd(g,AMD_SMU_RESP,&r)<0 || r ||
       wr(g,AMD_SMU_PARAM,0)<0 || wr(g,AMD_SMU_MSG,msg)<0)goto uncertain;
    amd_timeout_t t=amd_timeout_start(100000000ULL,1000000U);
    while(amd_timeout_next(&t)){
        if(rd(g,AMD_SMU_RESP,&r)<0)goto uncertain;
        g->smu.response=r;
        if(r==1){
            if(rd(g,AMD_SMU_PARAM,arg)<0)goto uncertain;
            return AMD_HW_READY;
        }
        if(r==0xfc || r==0xfd || r==0xfe || r==0xff)return AMD_HW_REJECTED;
        if(r)goto uncertain;
        asm volatile("pause");
    }
    g->smu.blocked=1;return AMD_HW_TIMEOUT;
uncertain:
    g->smu.blocked=1;return AMD_HW_RESTORE_FAILED;
}
enum amd_hw_status amd_smu_query_versions(amd_gpu_t *g) {
    if(!g || !g->asic || !g->dev || g->asic->device!=AMD_DEVICE_LUCIENNE ||
       g->hw_unsafe || g->smu.attempted || !amd_pci_accessible(g->dev))
        return AMD_HW_UNAVAILABLE;
    amd_smu_discover(g);
    if(!g->smu.valid)return g->smu.result=AMD_HW_UNAVAILABLE;
    g->smu.attempted=1;
    enum amd_hw_status s=query(g,2,&g->smu.fw_version);
    if(s==AMD_HW_READY){
        g->smu.fw_valid=1;
        s=query(g,3,&g->smu.if_version);
        if(s==AMD_HW_READY)g->smu.if_valid=1;
    }
    return g->smu.result=s;
}
