#include "amd_memory.h"

/* A posted GPU may have scanout, VBIOS, PSP and stolen UMA allocations.
 * No allocation is legal until all reserved ranges have been established.
 * In this stage the entire reported VRAM is therefore unavailable. */
void amd_vram_init(amd_vram_t *vram, uint64_t capacity) {
    *vram = (amd_vram_t) { .capacity = capacity, .firmware_reserved = capacity };
}

/* The observations are exclusions, not an ownership grant. Keep source
 * entries separate; compute the exact union so overlapping hints aren't
 * counted twice. All offsets are relative to the reported VRAM base. */
static void recount(amd_vram_t *v) {
    amd_range_t sorted[AMD_VRAM_OBSERVATIONS];
    unsigned n=v->observation_count;
    for(unsigned i=0;i<n;i++){
        unsigned j=i;
        amd_range_t r=v->observed[i].range;
        while(j && sorted[j-1].start>r.start){sorted[j]=sorted[j-1];j--;}
        sorted[j]=r;
    }
    uint64_t end=0,total=0;
    for(unsigned i=0;i<n;i++){
        uint64_t lo=sorted[i].start,hi=lo+sorted[i].size;
        if(hi>end){total+=hi-(lo>end?lo:end);end=hi;}
    }
    v->observed_bytes=total;
}
int amd_vram_observe(amd_vram_t *v,uint64_t off,uint64_t bytes,enum amd_vram_kind kind) {
    if(!v || v->available || !bytes || off>=v->capacity || bytes>v->capacity-off ||
       kind<AMD_VRAM_SCANOUT || kind>AMD_VRAM_DRIVER_HINT ||
       v->observation_count>=AMD_VRAM_OBSERVATIONS)return -1;
    uint64_t lo=off&~(AMD_GPU_PAGE-1),hi=off+bytes;
    if(hi>~(uint64_t)0-(AMD_GPU_PAGE-1))return -1;
    hi=(hi+AMD_GPU_PAGE-1)&~(AMD_GPU_PAGE-1);
    if(hi>v->capacity)return -1;
    v->observed[v->observation_count++]=(amd_vram_observation_t){.range={lo,hi-lo},.kind=kind};
    recount(v);return 0;
}
int amd_vram_scanout(amd_vram_t *v,uint64_t bar,uint64_t bar_size,uint64_t fb,uint64_t bytes) {
    if(!v || v->scanout_known || !bar || !bytes || fb<bar || fb-bar>=bar_size ||
       bytes>bar_size-(fb-bar))return -1;
    if(amd_vram_observe(v,fb-bar,bytes,AMD_VRAM_SCANOUT)<0)return -1;
    v->scanout_known=1;return 0;
}
int amd_vram_contains_observation(const amd_vram_t *v,uint64_t off,uint64_t bytes) {
    if(!v || !bytes || off>=v->capacity || bytes>v->capacity-off)return 1;
    for(unsigned i=0;i<v->observation_count;i++){
        amd_range_t r=v->observed[i].range;
        if(r.start<off+bytes && off<r.start+r.size)return 1;
    }
    return 0;
}
/* An owner must supply a verified free pool. Never allocate across an
 * observation, even if the proposed pool is wrong. The current boot path
 * does not provide an ownership grant. */
int amd_vram_alloc(amd_vram_t *v,uint64_t bytes,uint64_t align,uint64_t *offset) {
    if(!v || !v->available || !offset || !bytes || (bytes&(AMD_GPU_PAGE-1)) ||
       align<AMD_GPU_PAGE || v->pool.region.start>=v->capacity ||
       v->pool.region.size>v->capacity-v->pool.region.start)return -1;
    /* Temporary reservations allow first-fit to skip exclusions, without
     * publishing or permitting the caller to free those exclusions. */
    amd_range_pool_t trial=v->pool;
    unsigned slot=AMD_RANGE_SLOTS;
    for(unsigned i=0;i<AMD_RANGE_SLOTS;i++)
        if(!v->pool.used[i].size){slot=i;break;}
    if(slot==AMD_RANGE_SLOTS)return -1;
    uint64_t start=trial.region.start,end=start+trial.region.size;
    for(unsigned i=0;i<v->observation_count;i++){
        amd_range_t r=v->observed[i].range;
        uint64_t lo=r.start>start?r.start:start;
        uint64_t hi=r.start+r.size<end?r.start+r.size:end;
        if(lo>=hi)continue;
        unsigned j=0;
        while(j<AMD_RANGE_SLOTS && trial.used[j].size)j++;
        if(j==AMD_RANGE_SLOTS)return -1;
        trial.used[j]=(amd_range_t){lo,hi-lo};
    }
    uint64_t off;
    if(amd_range_alloc(&trial,bytes,align,&off)<0 ||
       amd_vram_contains_observation(v,off,bytes))return -1;
    v->pool.used[slot]=(amd_range_t){off,bytes};
    *offset=off;return 0;
}
int amd_vram_free(amd_vram_t *v,uint64_t offset,uint64_t bytes) {
    if(!v || !v->available)return -1;
    return amd_range_free(&v->pool,offset,bytes);
}
