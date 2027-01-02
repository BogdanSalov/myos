#include "amd_internal.h"

/* Four GART pages: MQD, PM4 ring, EOP storage, pointer writeback.
 * MQD v9 is 512 dwords followed by four allocation metadata dwords.
 * Indices 128..183 mirror CP_MQD_BASE_ADDR..CP_HQD_PQ_WPTR_HI. */
void amd_mec_mqd_init(amd_mec_queue_t *q){
    uint32_t *m=q->backing.cpu;
    uint64_t ring=q->va+AMD_GPU_PAGE,eop=ring+AMD_GPU_PAGE,wb=eop+AMD_GPU_PAGE;
    for(unsigned i=0;i<AMD_GPU_PAGE/4;i++)m[i]=0;
    m[0]=0xc0310800U;m[11]=1;m[32]=3;
    m[23]=m[24]=m[26]=m[27]=m[39]=m[40]=m[41]=m[42]=0xffffffffU;
    uint64_t mask=q->va+514*4;
    m[126]=(uint32_t)mask;m[127]=(uint32_t)(mask>>32);
    m[128]=(uint32_t)q->va;m[129]=(uint32_t)(q->va>>32);
    m[131]=0; /* kernel queue VMID0; IB explicitly selects client VMID */
    m[132]=0x0be05301U; /* reset value: PRELOAD_SIZE 0x53, PRELOAD_REQ, QoS */
    m[136]=(uint32_t)(ring>>8);m[137]=(uint32_t)(ring>>40);
    m[139]=(uint32_t)wb;m[140]=(uint32_t)(wb>>32);
    m[141]=(uint32_t)(wb+8);m[142]=(uint32_t)((wb+8)>>32);
    m[145]=0xc0000000U|(9U<<8)|9U;
    m[149]=3U<<20;
    m[162]=0x100; /* CP_MQD_CONTROL.PRIV_STATE, VMID0 */
    m[165]=(uint32_t)(eop>>8);m[166]=(uint32_t)(eop>>40);m[167]=9;
}
int amd_mec_prepare(amd_gpu_t *g){
    if(!g || g->hw_unsafe || g->gart.frozen || g->mec_queue.ready ||
       g->mec_queue.backing.cpu || !g->gart_plan.valid)return -1;
    amd_mec_queue_t *q=&g->mec_queue;
    if(amd_bo_alloc(g,&q->backing,4*AMD_GPU_PAGE,AMD_GPU_PAGE,1)<0)return -1;
    if(amd_bo_gpu_address(g,&q->backing,0,4*AMD_GPU_PAGE,&q->va)<0){
        amd_mec_release(g);return -1;
    }
    amd_mec_mqd_init(q);
    q->ready=1;return 0;
}
void amd_mec_release(amd_gpu_t *g){
    if(!g || g->hw_unsafe || g->gart.frozen || g->mec_queue.attempted)return;
    if(amd_bo_release(g,&g->mec_queue.backing)<0)return;
    g->mec_queue=(amd_mec_queue_t){0};
}
