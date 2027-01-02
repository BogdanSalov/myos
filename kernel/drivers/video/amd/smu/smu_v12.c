#include "amd_internal.h"
#include "core/timeout.h"

/* SMU12 Renoir mailbox. Boot-thread serialized informational commands
 * and explicit GFXOFF policy; no clock/voltage changes. */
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
static int completed(uint32_t r){
    return r==1 || (r>=0xfcU && r<=0xffU);
}
static enum amd_hw_status query(amd_gpu_t *g,uint32_t msg,uint32_t *arg) {
    uint32_t r,old_msg=0xffffffffU,old_param=0xffffffffU;
    if(g->smu.blocked || !arg || rd(g,AMD_SMU_RESP,&r)<0)return AMD_HW_UNAVAILABLE;
    g->smu.valid=1;g->smu.previous_response=r;g->smu.response=r;
    g->smu.last_message=msg;
    (void)rd(g,AMD_SMU_MSG,&old_msg);
    g->smu.previous_message=old_msg;
    /* Wait for an outstanding firmware command rather than overwrite it.
     * A never-used, all-zero mailbox may bootstrap with GET_SMU_VERSION
     * only. The next command requires a real completed response. */
    if(!r){
        amd_timeout_t prior=amd_timeout_start(100000000ULL,1000000U);
        while(amd_timeout_next(&prior)){
            if(rd(g,AMD_SMU_RESP,&r)<0)return AMD_HW_UNAVAILABLE;
            g->smu.response=r;
            if(r)break;
            asm volatile("pause");
        }
        if(!r){
            uint32_t current;
            if(g->smu.sent || msg!=2 || old_msg!=0 ||
               rd(g,AMD_SMU_MSG,&current)<0 || current ||
               rd(g,AMD_SMU_PARAM,&old_param)<0 || old_param)
                return AMD_HW_BUSY;
        }
    }
    if(r && !completed(r))return AMD_HW_REJECTED;
    /* Recheck the observed completion before claiming the mailbox. */
    uint32_t current;
    if(rd(g,AMD_SMU_RESP,&current)<0)return AMD_HW_UNAVAILABLE;
    if(current!=r)return AMD_HW_BUSY;
    if(wr(g,AMD_SMU_RESP,0)<0 || rd(g,AMD_SMU_RESP,&r)<0 || r ||
       wr(g,AMD_SMU_PARAM,0)<0)goto uncertain;
    g->smu.sent++;
    if(wr(g,AMD_SMU_MSG,msg)<0)goto uncertain;
    amd_timeout_t t=amd_timeout_start(100000000ULL,1000000U);
    while(amd_timeout_next(&t)){
        if(rd(g,AMD_SMU_RESP,&r)<0)goto uncertain;
        g->smu.response=r;
        if(r==1){
            if(rd(g,AMD_SMU_PARAM,arg)<0)goto uncertain;
            return AMD_HW_READY;
        }
        if(r==0xfc)return AMD_HW_BUSY;
        if(r==0xfd || r==0xfe || r==0xff)return AMD_HW_REJECTED;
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

static int smu_ready(amd_gpu_t *g){
    return g && g->asic && g->dev && g->asic->device==AMD_DEVICE_LUCIENNE &&
        !g->hw_unsafe && !g->smu.blocked && amd_pci_accessible(g->dev);
}
enum amd_hw_status amd_smu_query_clocks(amd_gpu_t *g){
    if(!smu_ready(g))return AMD_HW_UNAVAILABLE;
    g->smu.attempted=1;g->smu.clocks_valid=0;
    uint32_t *out[]={&g->smu.gfx_mhz,&g->smu.fabric_mhz,&g->smu.min_gfx_mhz,&g->smu.max_gfx_mhz};
    for(unsigned i=0;i<4;i++){
        enum amd_hw_status r=query(g,0x2aU+i,out[i]);
        if(r!=AMD_HW_READY)return r;
    }
    if(!g->smu.min_gfx_mhz || g->smu.min_gfx_mhz>g->smu.max_gfx_mhz)return AMD_HW_REJECTED;
    g->smu.clocks_valid=1;return AMD_HW_READY;
}
/* Caller explicitly owns the power policy. Do not guess the original
 * policy from an instantaneous power state. Disallow GFXOFF before
 * touching a powered-down engine; allow only after our queues are idle. */
enum amd_hw_status amd_smu_set_gfxoff(amd_gpu_t *g,int allow){
    if(!smu_ready(g))return AMD_HW_UNAVAILABLE;
    if(g->mec_queue.active || g->mec_queue.inflight ||
       g->client_vm.ctx || g->sdma_queue.active || (g->sdma_test.attempted && !g->sdma_test.restored))
        return AMD_HW_BUSY;
    if(allow && !g->smu.forced_awake)return AMD_HW_UNAVAILABLE;
    if(!allow && g->smu.forced_awake)return AMD_HW_READY;
    uint32_t unused;
    g->smu.attempted=1;
    if(!g->smu.fw_valid){
        enum amd_hw_status s=query(g,2,&g->smu.fw_version);
        if(s!=AMD_HW_READY)return g->smu.result=s;
        if(!g->smu.fw_version)return g->smu.result=AMD_HW_REJECTED;
        g->smu.fw_valid=1;
    }
    enum amd_hw_status r=query(g,allow?7U:8U,&unused);
    g->smu.result=r;
    if(r!=AMD_HW_READY)return r;
    if(allow){g->smu.forced_awake=0;return AMD_HW_READY;}
    g->smu.forced_awake=1;
    amd_timeout_t wait=amd_timeout_start(500000000ULL,5000000U);
    while(amd_timeout_next(&wait)){
        uint32_t v;
        if(amd_soc15_read(g,0x16800U,0xc8U,&v)<0 || v==0xffffffffU)break;
        g->smu.gfxoff_status=(v>>1)&3U;
        if(g->smu.gfxoff_status==2)return AMD_HW_READY;
        asm volatile("pause");
    }
    g->smu.blocked=1;return g->smu.result=AMD_HW_TIMEOUT;
}
