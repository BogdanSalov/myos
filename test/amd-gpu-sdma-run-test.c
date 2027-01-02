#include "../kernel/drivers/video/amd/amd_internal.h"
#include "sdma/sdma_regs.h"
#define CHECK(x) do {if(!(x))return __LINE__;}while(0)
static uint32_t regs[0x200],ram[AMD_SDMA_TEST_BYTES/4];
static unsigned writes,fail_at,timeout,wrong_data;
static uint64_t now;
static pci_dev_t dev;
static const amd_asic_t asic={.device=AMD_DEVICE_LUCIENNE};
uint64_t amd_now_ns(void){now+=10000000ULL;return now;}
int amd_pci_accessible(pci_dev_t *d){return d==&dev;}
int amd_soc15_read(const amd_gpu_t *g,uint32_t base,uint32_t r,uint32_t *v){
    (void)g;if(base!=AMD_SDMA0_SEG || r>=0x200)return -1;
    *v=regs[r];return 0;
}
int amd_soc15_write(const amd_gpu_t *g,uint32_t base,uint32_t r,uint32_t v){
    (void)g;if(base!=AMD_SDMA0_SEG || r>=0x200)return -1;
    regs[r]=v;
    if(r==AMD_SDMA_WPTR && v && !timeout){
        ram[1024]=AMD_SDMA_TEST_WORD;ram[2048]=wrong_data?0:AMD_SDMA_TEST_WORD;
        ram[3072]=1;regs[AMD_SDMA_RPTR]=v;
    }
    return ++writes==fail_at?-1:0;
}
static void reset(amd_gpu_t *g){
    *g=(amd_gpu_t){.dev=&dev,.asic=&asic,.gart_active=1,.gart={.frozen=1},
       .tmr_owner_verified=1,.tmr={.active=1},.sdma_fw_loaded=1,
       .sdma_load_result=AMD_HW_READY,.psp_queue={.completed=1,.last_command=AMD_PSP_CMD_LOAD_IP_FW},
       .sdma_test={.bo={.cpu=ram},.prepared=1,.sequence=1,.config={.valid=1,.rb_control=0x801014,
           .base_lo=0x1000000,.rptr_addr_lo=0x3008,.rptr_addr_hi=1,.wptr_lo=256}}};
    for(unsigned i=0;i<0x200;i++)regs[i]=0;
    for(unsigned i=0;i<sizeof(ram)/4;i++)ram[i]=0;
    regs[0xe0]=0xffffffffU; /* no page queue on SDMA 4.1 */
    regs[AMD_SDMA_F32]=1;regs[AMD_SDMA_STATUS]=1;
    writes=fail_at=timeout=wrong_data=0;now=0;
}
int main(void){
    amd_gpu_t g;
    reset(&g);g.tmr_owner_verified=0;
    CHECK(amd_sdma_run_test(&g)==AMD_HW_UNAVAILABLE && !writes);
    reset(&g);regs[AMD_SDMA_RLC0_CNTL]=1;
    CHECK(amd_sdma_run_test(&g)==AMD_HW_BUSY && !writes);
    reset(&g);fail_at=4;
    CHECK(amd_sdma_run_test(&g)==AMD_HW_UNAVAILABLE && g.sdma_test.restored &&
          !g.sdma_test.submitted && !g.hw_unsafe && !regs[AMD_SDMA_RB_BASE]);
    reset(&g);
    CHECK(amd_sdma_run_test(&g)==AMD_HW_READY && g.sdma_test.submitted &&
          g.sdma_test.completed && g.sdma_test.restored && !g.hw_unsafe);
    CHECK(regs[AMD_SDMA_F32]==1 && !regs[AMD_SDMA_RB_CNTL] && !regs[AMD_SDMA_WPTR] &&
          !regs[AMD_SDMA_RPTR] && !regs[AMD_SDMA_RB_BASE]);
    CHECK(amd_sdma_run_test(&g)==AMD_HW_UNAVAILABLE);
    reset(&g);timeout=1;
    CHECK(amd_sdma_run_test(&g)==AMD_HW_TIMEOUT && g.hw_unsafe && g.gart.frozen &&
          g.sdma_test.submitted && !g.sdma_test.completed);
    reset(&g);wrong_data=1;
    CHECK(amd_sdma_run_test(&g)==AMD_HW_RESTORE_FAILED && g.hw_unsafe && !g.sdma_test.completed);
    return 0;
}
