#include "sdma.h"

int amd_sdma_ring_init(amd_sdma_ring_t *r,uint32_t *words,uint32_t capacity) {
    if(!r || !words || capacity<8 || (capacity&(capacity-1)))return -1;
    *r=(amd_sdma_ring_t){.words=words,.capacity=capacity};
    return 0;
}
static int room(const amd_sdma_ring_t *r,uint32_t count) {
    return r && r->words && r->capacity>=8 && !(r->capacity&(r->capacity-1)) &&
        r->read<=r->write && r->write-r->read<r->capacity &&
        count<=r->capacity-1-(r->write-r->read) &&
        r->write<=((~(uint64_t)0)>>2)-count;
}
int amd_sdma_ring_push(amd_sdma_ring_t *r,const uint32_t *words,uint32_t count) {
    if(!words || !count || !room(r,count))return -1;
    for(uint32_t i=0;i<count;i++)r->words[(r->write+i)&(r->capacity-1)]=words[i];
    r->write+=count;
    return 0;
}
int amd_sdma_ring_retire(amd_sdma_ring_t *r,uint64_t read_bytes) {
    if(!room(r,0) || (read_bytes&3U))return -1;
    uint64_t p=read_bytes>>2;
    if(p<r->read || p>r->write)return -1;
    r->read=p;return 0;
}
int amd_sdma_ring_pad(amd_sdma_ring_t *r,uint32_t alignment) {
    if(!room(r,0) || !alignment || (alignment&(alignment-1)) ||
       alignment>r->capacity)return -1;
    uint32_t n=(uint32_t)(-r->write)&(alignment-1);
    if(!room(r,n))return -1;
    for(uint32_t i=0;i<n;i++)r->words[(r->write+i)&(r->capacity-1)]=0; /* single NOP */
    r->write+=n;return 0;
}
