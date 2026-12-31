#include "amd_memory.h"
#include "memory/gpuvm.h"
#include <drivers/dma_mem.h>

#define VA_LIMIT (1ULL<<47)
#define ADDR_MASK (AMD_GFX9_DMA_MASK & ~(AMD_GPU_PAGE-1))
#define PDE_FLAGS 7ULL
#define PTE_EXEC (1ULL<<4)
#define PTE_WRITE (1ULL<<6)
static int page_span(uint64_t a,unsigned n,uint64_t limit) {
    return a && n && !(a&(AMD_GPU_PAGE-1)) && a<limit &&
        (uint64_t)n*AMD_GPU_PAGE<=limit-a;
}
static int alloc_node(amd_gpuvm_t *v) {
    for(unsigned i=0;i<AMD_GPUVM_NODES;i++){
        if(v->nodes[i].entries)continue;
        uint64_t dma;
        uint64_t *p=amd_dma_alloc(&v->allocator,AMD_GPU_PAGE,AMD_GFX9_DMA_MASK,&dma);
        if(!p)return -1;
        if(!page_span(dma,1,AMD_GFX9_DMA_MASK+1)){
            if(amd_dma_free(&v->allocator,p,AMD_GPU_PAGE,dma)<0){v->nodes[i]=(amd_gpuvm_node_t){.entries=p,.dma=dma};v->tables++;v->frozen=1;}return -1;
        }
        for(unsigned j=0;j<AMD_GPUVM_ENTRIES;j++)p[j]=0;
        v->nodes[i]=(amd_gpuvm_node_t){.entries=p,.dma=dma};
        v->tables++;
        return (int)i;
    }
    return -1;
}
static int free_node(amd_gpuvm_t *v,unsigned i) {
    if(amd_dma_free(&v->allocator,v->nodes[i].entries,AMD_GPU_PAGE,v->nodes[i].dma)<0){v->frozen=1;return -1;}
    v->nodes[i]=(amd_gpuvm_node_t){0};v->tables--;return 0;
}
static int child(const amd_gpuvm_t *v,uint64_t entry) {
    if((entry&~ADDR_MASK)!=PDE_FLAGS)return -1;
    for(unsigned i=1;i<AMD_GPUVM_NODES;i++)
        if(v->nodes[i].entries && v->nodes[i].dma==(entry&ADDR_MASK))return (int)i;
    return -1;
}
static unsigned slot(uint64_t va,unsigned level) {
    return (unsigned)(va>>(12+9*level))&511U;
}
/* Return 1 for mapped, 0 for absent, -1 for inconsistent directory. */
static int walk(const amd_gpuvm_t *v,uint64_t va,unsigned *leaf) {
    if(!v || !v->nodes[0].entries || !va || va>=VA_LIMIT)return -1;
    unsigned n=0;
    for(unsigned l=3;l;l--){
        uint64_t e=v->nodes[n].entries[slot(va,l)];
        if(!e)return 0;
        int c=child(v,e);
        if(c<0)return -1;
        n=(unsigned)c;
    }
    *leaf=n;
    return v->nodes[n].entries[slot(va,0)]?1:0;
}
int amd_gpuvm_lookup(const amd_gpuvm_t *v,uint64_t va,uint64_t *dma,unsigned *flags) {
    if(!dma || !flags)return -1;
    unsigned leaf;
    if(walk(v,va,&leaf)!=1)return -1;
    uint64_t e=v->nodes[leaf].entries[slot(va,0)],p;
    if(amd_gfx9_pte(e&ADDR_MASK,!!(e&PTE_WRITE),&p)<0 ||
       (e&~PTE_EXEC)!=p)return -1;
    *dma=(e&ADDR_MASK)|(va&(AMD_GPU_PAGE-1));
    *flags=AMD_GPUVM_READ|((e&PTE_WRITE)?AMD_GPUVM_WRITE:0)|
        ((e&PTE_EXEC)?AMD_GPUVM_EXEC:0);
    return 0;
}
int amd_gpuvm_init(amd_gpuvm_t *v) {
    if(!v || v->tables || v->mapped || v->frozen)return -1;
    for(unsigned i=0;i<AMD_GPUVM_NODES;i++)if(v->nodes[i].entries)return -1;
    return alloc_node(v)==0?0:-1;
}
int amd_gpuvm_root(const amd_gpuvm_t *v,uint64_t *root) {
    if(!v || !root || !v->nodes[0].entries)return -1;
    *root=v->nodes[0].dma|PDE_FLAGS;return 0;
}
int amd_gpuvm_fini(amd_gpuvm_t *v) {
    if(!v || v->frozen)return -1;
    /* The caller owns backing pages separately. Only directory pages free. */
    for(unsigned i=0;i<AMD_GPUVM_NODES;i++)
        if(v->nodes[i].entries && free_node(v,i)<0)return -1;
    *v=(amd_gpuvm_t){0};return 0;
}
/* Prune empty descendants after a failed allocation or unmap. */
static void prune(amd_gpuvm_t *v,unsigned n,unsigned level) {
    if(!level)return;
    amd_gpuvm_node_t *p=&v->nodes[n];
    for(unsigned i=0;i<AMD_GPUVM_ENTRIES;i++){
        if(!p->entries[i])continue;
        int c=child(v,p->entries[i]);
        if(c<0)continue;
        prune(v,(unsigned)c,level-1);
        if(v->frozen)return;
        if(!v->nodes[c].used){
            if(free_node(v,(unsigned)c)<0)return;
            p->entries[i]=0;p->used--;
        }
    }
}
static int insert(amd_gpuvm_t *v,uint64_t va,uint64_t pte) {
    unsigned n=0;
    for(unsigned l=3;l;l--){
        unsigned i=slot(va,l);
        amd_gpuvm_node_t *p=&v->nodes[n];
        int c;
        if(!p->entries[i]){
            c=alloc_node(v);
            if(c<0)return -1;
            p->entries[i]=v->nodes[c].dma|PDE_FLAGS;p->used++;
        }else c=child(v,p->entries[i]);
        if(c<0)return -1;
        n=(unsigned)c;
    }
    unsigned i=slot(va,0);
    if(v->nodes[n].entries[i])return -1;
    v->nodes[n].entries[i]=pte;v->nodes[n].used++;v->mapped++;return 0;
}
static void erase(amd_gpuvm_t *v,uint64_t va) {
    unsigned n;
    if(walk(v,va,&n)==1){
        v->nodes[n].entries[slot(va,0)]=0;
        v->nodes[n].used--;v->mapped--;
    }
}
int amd_gpuvm_map(amd_gpuvm_t *v,uint64_t va,uint64_t dma,unsigned pages,unsigned flags) {
    uint64_t pte;
    if(!v || v->frozen || !v->nodes[0].entries ||
       !page_span(va,pages,VA_LIMIT) || !page_span(dma,pages,AMD_GFX9_DMA_MASK+1) ||
       pages>AMD_GPUVM_NODES*AMD_GPUVM_ENTRIES ||
       !(flags&AMD_GPUVM_READ) || (flags&~7U) ||
       ((flags&(AMD_GPUVM_WRITE|AMD_GPUVM_EXEC))==(AMD_GPUVM_WRITE|AMD_GPUVM_EXEC)) ||
       amd_gfx9_pte(dma,!!(flags&AMD_GPUVM_WRITE),&pte)<0)return -1;
    if(flags&AMD_GPUVM_EXEC)pte|=PTE_EXEC;
    for(unsigned i=0;i<pages;i++){
        unsigned n;
        if(walk(v,va+(uint64_t)i*AMD_GPU_PAGE,&n)!=0)return -1;
    }
    unsigned i=0;
    for(;i<pages;i++)
        if(insert(v,va+(uint64_t)i*AMD_GPU_PAGE,pte+(uint64_t)i*AMD_GPU_PAGE)<0)break;
    if(i==pages){dma_wmb();return 0;}
    while(i)erase(v,va+(uint64_t)--i*AMD_GPU_PAGE);
    prune(v,0,3);return -1;
}
int amd_gpuvm_unmap(amd_gpuvm_t *v,uint64_t va,unsigned pages) {
    if(!v || v->frozen || !page_span(va,pages,VA_LIMIT) || pages>v->mapped)return -1;
    for(unsigned i=0;i<pages;i++){
        uint64_t dma;unsigned flags;
        if(amd_gpuvm_lookup(v,va+(uint64_t)i*AMD_GPU_PAGE,&dma,&flags)<0)return -1;
    }
    for(unsigned i=0;i<pages;i++)erase(v,va+(uint64_t)i*AMD_GPU_PAGE);
    prune(v,0,3);dma_wmb();return v->frozen?-1:0;
}

/* Validate every touched page, including partial first/last pages.
 * The caller must serialize against map/unmap or freeze the VM before
 * queue publication. This verifies mappings, not shader memory safety. */
int amd_gpuvm_validate_range(const amd_gpuvm_t *v,uint64_t va,uint64_t bytes,unsigned required) {
    if(!v || !va || !bytes || va>=VA_LIMIT || bytes>VA_LIMIT-va ||
       !required || (required&~7U))return -1;
    uint64_t lo=va&~(AMD_GPU_PAGE-1),hi=(va+bytes-1)&~(AMD_GPU_PAGE-1);
    if((hi-lo)/AMD_GPU_PAGE+1>v->mapped)return -1;
    for(uint64_t page=lo;;page+=AMD_GPU_PAGE){
        uint64_t dma;unsigned flags;
        if(amd_gpuvm_lookup(v,page,&dma,&flags)<0 || (flags&required)!=required)return -1;
        if(page==hi)break;
    }
    return 0;
}
