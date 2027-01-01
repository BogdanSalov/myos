#ifndef AMD_MEMORY_INTERNAL_H
#define AMD_MEMORY_INTERNAL_H
#include <types.h>
#include <drivers/dma_mem.h>

/* DMA addresses are PCI bus addresses (IOVA with a translated domain).
 * Standalone CPU-side tests may use the empty/direct allocator; production
 * installs a device-specific backend before any resource allocation. */
typedef struct {
    void *owner;
    void *(*alloc)(void *,size_t,uint64_t,uint64_t *);
    int (*free)(void *,void *,size_t,uint64_t);
    void (*quarantine)(void *);
    int (*healthy)(void *);
} amd_dma_allocator_t;
static inline int amd_dma_healthy(const amd_dma_allocator_t *a) {
#ifdef AMD_GPU_HOST_TEST
    return !a->healthy || a->healthy(a->owner);
#else
    return a->healthy && a->healthy(a->owner);
#endif
}
static inline void *amd_dma_alloc(const amd_dma_allocator_t *a,size_t n,uint64_t mask,uint64_t *bus) {
    if(a->alloc)return a->alloc(a->owner,n,mask,bus);
#ifdef AMD_GPU_HOST_TEST
    return dma_alloc_coherent(n,mask,bus);
#else
    return NULL;
#endif
}
static inline int amd_dma_free(const amd_dma_allocator_t *a,void *cpu,size_t n,uint64_t bus) {
    if(a->free)return a->free(a->owner,cpu,n,bus);
#ifdef AMD_GPU_HOST_TEST
    dma_free_coherent(cpu,n);return 0;
#else
    return -1;
#endif
}
#define AMD_GPU_PAGE 4096ULL
#define AMD_GFX9_DMA_MASK ((1ULL << 44) - 1)
#define AMD_GFX9_MC_MASK ((1ULL << 48) - 1)
#define AMD_GART_BYTES (64ULL << 20)
#define AMD_IH_BYTES (16U << 10)
#define AMD_RANGE_SLOTS 32

typedef struct {
    uint64_t start, size;
} amd_range_t;

/* Caller serializes operations. Offsets and sizes are bytes, end exclusive. */
typedef struct {
    amd_range_t region;
    amd_range_t used[AMD_RANGE_SLOTS];
} amd_range_pool_t;

typedef struct {
    uint64_t fb_base, fb_size, fb_offset;
    int valid;
} amd_gmc_layout_t;

#define AMD_VRAM_OBSERVATIONS 8U
enum amd_vram_kind { AMD_VRAM_SCANOUT=1, AMD_VRAM_FIRMWARE, AMD_VRAM_DRIVER_HINT,
    AMD_VRAM_STOLEN, AMD_VRAM_PSP_TOP };
typedef struct {
    amd_range_t range;
    enum amd_vram_kind kind;
} amd_vram_observation_t;
typedef struct {
    uint64_t capacity, firmware_reserved;
    int available;
    amd_range_pool_t pool;
    amd_vram_observation_t observed[AMD_VRAM_OBSERVATIONS];
    unsigned observation_count;
    int scanout_known, atom_usage_valid, platform_exclusions_valid;
    uint64_t firmware_top_bytes;
    uint64_t observed_bytes;
} amd_vram_t;
int amd_vram_observe(amd_vram_t *v,uint64_t offset,uint64_t bytes,enum amd_vram_kind kind);
int amd_vram_scanout(amd_vram_t *v,uint64_t bar,uint64_t bar_size,uint64_t fb,uint64_t bytes);
int amd_vram_contains_observation(const amd_vram_t *v,uint64_t offset,uint64_t bytes);
int amd_vram_alloc(amd_vram_t *v,uint64_t bytes,uint64_t align,uint64_t *offset);
int amd_vram_free(amd_vram_t *v,uint64_t offset,uint64_t bytes);

typedef struct {
    uint64_t root, start, end; /* encoded root, inclusive GPU VA range */
    int valid;
} amd_gart_plan_t;

int amd_gart_plan(uint64_t dma, uint64_t aperture, uint64_t fb_base,
                  uint64_t fb_size, amd_gart_plan_t *out);

typedef struct {
    amd_dma_allocator_t allocator;
    uint64_t *entries;
    uint64_t dma, aperture;
    uint32_t pages, bound;
    int frozen; /* hardware may reference the table; no offline edits/free */
} amd_gart_t;

typedef struct {
    amd_range_pool_t pool;
} amd_vm_t;

/* Boot-owned system-memory object: a single allocation, reserved GPU VA
 * offset and mapped pages. No userspace handle or runtime synchronization. */
typedef struct {
    void *cpu;
    uint64_t dma, offset, size;
    int writable;
} amd_bo_t;

typedef struct {
    void *cpu;
    uint64_t dma;
    amd_dma_allocator_t allocator;
    uint32_t bytes, read_offset;
    uint64_t wptr_dma, rptr_dma;
    volatile uint32_t *wptr_cpu, *rptr_cpu;
} amd_ih_t;

typedef struct {
    uint8_t client, source, ring, vmid, vmid_src, timestamp_src, node;
    uint16_t pasid;
    uint64_t timestamp;
    uint32_t data[4];
} amd_ih_vector_t;

typedef struct {
    void *cpu;
    uint64_t dma;
    uint32_t size;
    amd_dma_allocator_t allocator;
} amd_psp_staging_t;

int amd_range_init(amd_range_pool_t *pool, uint64_t start, uint64_t size);
int amd_range_alloc(amd_range_pool_t *pool, uint64_t size, uint64_t align, uint64_t *out);
int amd_range_free(amd_range_pool_t *pool, uint64_t start, uint64_t size);
int amd_vm_init(amd_vm_t *vm, uint64_t aperture);
int amd_vm_alloc(amd_vm_t *vm, uint64_t size, uint64_t align, uint64_t *offset);
int amd_vm_free(amd_vm_t *vm, uint64_t offset, uint64_t size);
int amd_gfx9_pte(uint64_t dma, int writable, uint64_t *out);
int amd_gart_init(amd_gart_t *gart, uint64_t aperture);
void amd_gart_fini(amd_gart_t *gart);
/* Offline only. Caller owns the DMA range until it is unbound. No GPU TLB access. */
int amd_gart_bind(amd_gart_t *gart, uint64_t offset, uint64_t dma, uint32_t pages, int writable);
int amd_gart_unbind(amd_gart_t *gart, uint64_t offset, uint32_t pages);
int amd_ih_init(amd_ih_t *ih);
void amd_ih_fini(amd_ih_t *ih);
int amd_ih_decode(const uint8_t *bytes, uint32_t len, amd_ih_vector_t *out);
/* Consume a snapshot of a producer offset. Caller serializes and publishes
 * the new read pointer to hardware only after a successful drain. */
int amd_ih_drain(amd_ih_t *ih, uint32_t producer, unsigned budget,
                 void (*consume)(const amd_ih_vector_t *, void *), void *arg);
int amd_gmc_decode(uint32_t base, uint32_t top, uint32_t offset, amd_gmc_layout_t *out);
void amd_vram_init(amd_vram_t *vram, uint64_t capacity);
#endif
