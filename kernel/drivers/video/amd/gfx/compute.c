#include "gfx9.h"

/* GFX9 GC segment 0 (0x2000 DWORDs), SH register window 0x2c00.
 * The register offsets below are relative to that window, not MMIO.
 * Only specific compute state fields are emitted. */
#define CS_START 0x204U
#define CS_THREADS 0x207U
#define CS_PGM 0x20cU
#define CS_RSRC 0x212U
#define CS_LIMITS 0x215U
#define CS_USER 0x240U
static void sh(amd_pm4_t *p,unsigned reg,const uint32_t *v,unsigned n) {
    p->words[p->used++]=0xc0007602U|(n<<16);
    p->words[p->used++]=reg;
    for(unsigned i=0;i<n;i++)p->words[p->used++]=v[i];
}
int amd_pm4_compute(amd_pm4_t *p,const amd_gpuvm_t *vm,const amd_compute_dispatch_t *d) {
    if(!p || !p->words || p->used>p->capacity || !d || !vm ||
       !d->code_va || (d->code_va&255U) || !d->code_bytes || (d->code_bytes&3U) ||
       !d->vgprs || d->vgprs>256 || !d->sgprs || d->sgprs>104 ||
       d->lds_bytes>65536 || d->user_count>16 || d->user_count+3>d->sgprs || /* + workgroup IDs */
       !d->fence_value || (d->fence_va&7U) ||
       amd_gpuvm_validate_range(vm,d->code_va,d->code_bytes,AMD_GPUVM_READ|AMD_GPUVM_EXEC)<0 ||
       amd_gpuvm_validate_range(vm,d->fence_va,8,AMD_GPUVM_WRITE)<0)return -1;
    uint64_t threads=1;
    for(unsigned i=0;i<3;i++){
        if(!d->local[i] || d->local[i]>1024 || !d->groups[i] || d->groups[i]>65535)return -1;
        threads*=d->local[i];
    }
    if(threads>1024)return -1;
    /* Preflight entire command sequence; failure cannot publish a partial
     * dispatch. Three start + three local + program + resource + limits +
     * optional user SGPRs + DISPATCH_DIRECT + RELEASE_MEM. */
    unsigned count=5+5+4+4+3+(d->user_count?2+d->user_count:0)+5+8;
    if(count>p->capacity-p->used)return -1;
    unsigned start=p->used;
    const uint32_t zero[3]={0},local[]={d->local[0],d->local[1],d->local[2]};
    const uint32_t program[]={(uint32_t)(d->code_va>>8),(uint32_t)(d->code_va>>40)};
    /* Wave64 GFX9 allocation granularity: VGPR groups of 4, SGPR groups
     * of 8; 512-byte LDS blocks. No privilege, trap or scratch bits. */
    uint32_t rsrc1=((d->vgprs-1)/4)|(((d->sgprs-1)/8)<<6)|(0xc0U<<12)|(1U<<23);
    uint32_t rsrc2=(d->user_count<<1)|(7U<<7)|(2U<<11)|(((d->lds_bytes+511)/512)<<15);
    const uint32_t resources[]={rsrc1,rsrc2};
    sh(p,CS_START,zero,3);sh(p,CS_THREADS,local,3);
    sh(p,CS_PGM,program,2);sh(p,CS_RSRC,resources,2);
    sh(p,CS_LIMITS,zero,1);
    if(d->user_count)sh(p,CS_USER,d->user_data,d->user_count);
    p->words[p->used++]=0xc0031502U; /* DISPATCH_DIRECT, compute shader type */
    for(unsigned i=0;i<3;i++)p->words[p->used++]=d->groups[i];
    p->words[p->used++]=5U; /* COMPUTE_SHADER_EN | FORCE_START_AT_000 */
    if(amd_pm4_release64(p,d->fence_va,d->fence_value)<0){p->used=start;return -1;}
    return 0;
}
