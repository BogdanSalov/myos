#include "../kernel/drivers/video/amd/amd_internal.h"
#define CHECK(x) do {if(!(x))return __LINE__;}while(0)
static uint32_t mmio[2][0x1000],mp[0x100],ih[0x100];
static uint64_t now;
static unsigned fail_read_reg,unstable_cmd,cmd_reads;
static unsigned writes,fail_at,fail_restore,tlbs,no_ack,psp_commands,psp_reply_error,psp_rptr_hidden;
static uint32_t ring[AMD_PSP_QUEUE_BYTES/4];
static uint64_t table[16];
static pci_dev_t dev;
static const amd_asic_t asic={.device=AMD_DEVICE_LUCIENNE};
const amd_hub_regs_t *const amd_hubs[AMD_HUB_COUNT]={&amd_gfxhub_v1,&amd_mmhub_v1};
uint64_t amd_now_ns(void){now+=1000000;return now;}
static uint32_t *reg(uint32_t base,uint32_t r){
    if(base==0x16000 && r<0x100)return &mp[r];
    if(base==AMD_IH_SEG && r<0x100)return &ih[r];
    for(unsigned i=0;i<AMD_HUB_COUNT;i++)
        if(base==amd_hubs[i]->base && r<0x1000)return &mmio[i][r];
    return NULL;
}
int amd_soc15_read(const amd_gpu_t *g,uint32_t base,uint32_t r,uint32_t *out){
    (void)g;uint32_t *p=reg(base,r);if(!p)return -1;
    if(base==0x16000 && r==fail_read_reg)return -1;
    *out=*p;
    if(base==0x16000 && r==0x80 && unstable_cmd && ++cmd_reads>1)*out^=1U;
    return 0;
}
int amd_soc15_write(const amd_gpu_t *g,uint32_t base,uint32_t r,uint32_t v){
    (void)g;uint32_t *p=reg(base,r);if(!p)return -1;
    if(fail_restore && base==amd_hubs[0]->base && r==amd_hubs[0]->context0 && !v)return -1;
    *p=v;
    if(base==0x16000 && r==0x80){
        psp_commands++;
        if(!no_ack)*p=0x80000000U | psp_reply_error;
        if(psp_rptr_hidden)mp[0x84]=0xffffffffU;
    }
    return ++writes==fail_at?-1:0;
}
int amd_pci_accessible(pci_dev_t *d){return d==&dev;}
int pci_enable_busmaster(pci_dev_t *d){return d==&dev?0:-1;}
int pci_disable_busmaster(pci_dev_t *d){return d==&dev?0:-1;}
uint16_t pci_config_read16(uint16_t s,uint8_t b,uint8_t d,uint8_t f,uint16_t o){
    (void)s;(void)b;(void)d;(void)f;return o==4?6:0;
}
void amd_sdma_inspect(amd_gpu_t *g){g->sdma_hw=(amd_sdma_hw_t){.valid=1,.status=1};}
void amd_hub_snapshot(amd_gpu_t *g,const amd_hub_regs_t *h,amd_hub_state_t *s){
    (void)g;*s=(amd_hub_state_t){.state=AMD_HW_READY};
    for(unsigned i=0;i<16;i++)if(*reg(h->base,h->context0+i)&1)s->enabled_mask|=1U<<i;
}
void amd_hub_apertures(amd_gpu_t *g,const amd_hub_regs_t *h,amd_hub_state_t *s){
    (void)g;(void)h;s->l1=s->l2=1;s->apertures_valid=1;
}
int amd_gart_plan_avoids_apertures(const amd_gart_plan_t *p,const amd_hub_state_t *s){
    return p->valid && s->apertures_valid;
}
enum amd_hw_status amd_tlb_invalidate_owned(amd_gpu_t *g,const amd_hub_regs_t *h){
    (void)h;tlbs++;return g->gart.frozen?AMD_HW_READY:AMD_HW_UNAVAILABLE;
}
static void reset(amd_gpu_t *g){
    *g=(amd_gpu_t){.dev=&dev,.asic=&asic,.prepare_state=1,.gmc={.valid=1},
       .nbio={.valid=1,.fb_read=1},.gart={.entries=table,.bound=4,.aperture=AMD_GART_BYTES},
       .gart_plan={.valid=1,.root=0x200007,.start=0x100000000ULL,.end=0x103ffffffULL},
       .sdma_test={.prepared=1},.psp_queue={.ready=1,.cpu=ring,.offset=4096}};
    for(unsigned i=0;i<2;i++)for(unsigned j=0;j<0x1000;j++)mmio[i][j]=0;
    for(unsigned i=0;i<0x100;i++)mp[i]=ih[i]=0;
    for(unsigned i=0;i<sizeof(ring)/4;i++)ring[i]=0;
    writes=fail_at=fail_restore=tlbs=no_ack=psp_commands=psp_reply_error=psp_rptr_hidden=0;now=0;
    fail_read_reg=unstable_cmd=cmd_reads=0;
    mp[0x80]=0x80000000U;mp[0x91]=1;
}
static uint32_t ctrl(unsigned i){return *reg(amd_hubs[i]->base,amd_hubs[i]->context0);}
int main(void){
    amd_gpu_t g;
    reset(&g);*reg(amd_hubs[1]->base,amd_hubs[1]->context0)=1;
    CHECK(amd_gart_activate(&g)==AMD_HW_BUSY && !writes && !g.gart.frozen);
    CHECK(g.gart_blocker==AMD_GART_BLOCK_CONTEXT && g.gart_blocker_hub==1);
    reset(&g);
    CHECK(amd_gart_activate(&g)==AMD_HW_READY && g.gart_active && g.gart.frozen);
    CHECK(ctrl(0)==1 && ctrl(1)==1 && tlbs==4);
    CHECK(amd_gart_deactivate(&g)==AMD_HW_READY && !ctrl(0) && !ctrl(1) && !g.gart.frozen);
    /* VRAM outside the system aperture: it is moved to end one granule after */
    reset(&g);g.gart_native=1;g.gmc.fb_base=0xf400000000ULL;g.gmc.fb_size=0x20000000;
    CHECK(amd_gart_activate(&g)==AMD_HW_READY);
    for(unsigned i=0;i<2;i++)
        CHECK(*reg(amd_hubs[i]->base,amd_hubs[i]->sys_low)==0x3d0000 &&
              *reg(amd_hubs[i]->base,amd_hubs[i]->sys_high)==0x3d0800);
    CHECK(amd_gart_deactivate(&g)==AMD_HW_READY && !*reg(amd_hubs[0]->base,amd_hubs[0]->sys_high));
    reset(&g);CHECK(amd_gart_check(&g)==AMD_HW_READY && !g.gart_active && !g.gart.frozen && tlbs==6);
    CHECK(g.gart_check_restore==AMD_HW_READY && !ctrl(0) && !ctrl(1));
    reset(&g);g.sdma_test.prepared=0;
    CHECK(amd_gart_check(&g)==AMD_HW_UNAVAILABLE && g.gart_blocker==AMD_GART_BLOCK_RESOURCES && !writes);
    reset(&g);fail_at=9;
    CHECK(amd_gart_activate(&g)==AMD_HW_UNAVAILABLE && !g.gart_active && !g.gart.frozen);
    CHECK(!ctrl(0) && !ctrl(1));
    reset(&g);fail_at=9;fail_restore=1;
    CHECK(amd_gart_activate(&g)==AMD_HW_RESTORE_FAILED && g.hw_unsafe && g.gart.frozen);
    reset(&g);mp[0x63]=0xffffffffU;
    amd_psp_hw_inspect(&g);
    CHECK(g.psp_hw.state==AMD_HW_READY && g.psp_hw.ring_empty &&
          g.psp_hw.read_mask==0xff && g.psp_hw.invalid_mask==1 && !writes);
    reset(&g);fail_read_reg=0x80;mp[0x85]=0xffffffffU;
    amd_psp_hw_inspect(&g);
    CHECK(g.psp_hw.state==AMD_HW_UNAVAILABLE && !g.psp_hw.snapshot_valid &&
          g.psp_hw.read_mask==0xfd && g.psp_hw.invalid_mask==0x10 && g.psp_hw.sign_of_life==1);
    reset(&g);unstable_cmd=1;
    amd_psp_hw_inspect(&g);
    CHECK(g.psp_hw.snapshot_valid && !g.psp_hw.stable && g.psp_hw.state==AMD_HW_BUSY && !g.psp_hw.ring_empty);
    reset(&g);CHECK(amd_gart_activate(&g)==AMD_HW_READY);
    unsigned prior=writes;mp[0x84]=16;
    CHECK(amd_psp_ring_start(&g)==AMD_HW_BUSY && writes==prior && !psp_commands);
    mp[0x84]=0;mp[0x87]=0xffffffffU;
    CHECK(amd_psp_ring_start(&g)==AMD_HW_UNAVAILABLE && writes==prior && !psp_commands);
    reset(&g);
    CHECK(amd_psp_ring_start(&g)==AMD_HW_UNAVAILABLE && !writes);
    CHECK(amd_gart_activate(&g)==AMD_HW_READY);
    unsigned before=writes;mp[0x87]=4096;
    CHECK(amd_psp_ring_start(&g)==AMD_HW_BUSY && writes==before && !psp_commands);
    mp[0x87]=0;ring[0]=123;
    CHECK(amd_psp_ring_start(&g)==AMD_HW_READY && g.psp_hw.ring_active && psp_commands==1);
    CHECK(!ring[0] && mp[0x87]==4096 && !mp[0x83] && !g.psp_queue.submitted);
    CHECK(amd_gart_deactivate(&g)==AMD_HW_UNAVAILABLE);
    reset(&g);CHECK(amd_gart_activate(&g)==AMD_HW_READY);
    no_ack=1;
    CHECK(amd_psp_ring_start(&g)==AMD_HW_TIMEOUT && g.hw_unsafe && g.gart.frozen);
    reset(&g);CHECK(amd_gart_activate(&g)==AMD_HW_READY);
    psp_reply_error=2;
    CHECK(amd_psp_ring_start(&g)==AMD_HW_REJECTED && g.hw_unsafe && g.gart.frozen);
    CHECK(g.psp_hw.mailbox==0x80000002U && !g.psp_hw.ring_active);
    reset(&g);CHECK(amd_gart_activate(&g)==AMD_HW_READY);
    psp_rptr_hidden=1;
    CHECK(amd_psp_ring_start(&g)==AMD_HW_READY && g.psp_hw.ring_active);
    CHECK(g.psp_hw.invalid_mask&AMD_PSP_REG_BIT(AMD_PSP_REG_RPTR));
    uint8_t cmd[AMD_PSP_CMD_BYTES];amd_psp_response_t resp;
    CHECK(amd_psp_encode_tmr(cmd,sizeof(cmd),0x100000000ULL,0x400000,AMD_PSP_TMR_BYTES)==0);
    CHECK(amd_le32(cmd+8)==5 && amd_le32(cmd+40)==2 && amd_le32(cmd+44)==0x400000);
    CHECK(amd_psp_encode_tmr(cmd,sizeof(cmd),0x100001000ULL,0x400000,AMD_PSP_TMR_BYTES)<0);
    CHECK(amd_psp_decode_response(cmd,sizeof(cmd),&resp)==0 && !resp.status);
    cmd[AMD_PSP_RESPONSE_OFFSET]=1;
    CHECK(amd_psp_decode_response(cmd,sizeof(cmd),&resp)<0 && resp.status==1);
    uint32_t off,next;
    CHECK(amd_psp_frame_slot(1008,&off,&next)==0 && off==4032 && !next);
    CHECK(amd_psp_frame_slot(1009,&off,&next)<0);
    return 0;
}
