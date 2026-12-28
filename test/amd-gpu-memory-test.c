/* Host-side resource tests: never touch physical hardware. */
#include "../kernel/drivers/video/amd/amd_internal.h"
#include <drivers/dma_mem.h>

#define CHECK(x) do { if(!(x)) return __LINE__; } while(0)
static uint64_t storage[AMD_GART_BYTES / AMD_GPU_PAGE] __attribute__((aligned(4096)));
static int allocated;
static unsigned frees;
static void count_vector(const amd_ih_vector_t *v, void *arg) {
    (void)v;
    (*(unsigned*)arg)++;
}

/* One fake coherent allocation is sufficient for the GART and IH tests. */
void *dma_alloc_coherent(size_t size, dma_addr_t mask, dma_addr_t *dma) {
    if(allocated || !size || size > sizeof(storage) || mask < 0x100000 + size - 1)
        return NULL;
    allocated = 1;
    for(unsigned i = 0; i < sizeof(storage) / sizeof(storage[0]); i++)
        storage[i] = 0;
    *dma = 0x100000;
    return storage;
}
void dma_free_coherent(void *cpu, size_t size) {
    if(cpu == storage && allocated && size && size <= sizeof(storage)) {
        allocated = 0;
        frees++;
    }
}
static void put32(uint8_t *p, uint32_t v) {
    for(unsigned i = 0; i < 4; i++)
        p[i] = (uint8_t) (v >> (i * 8));
}

int main(void) {
    amd_range_pool_t pool;
    uint64_t a, b, c;
    CHECK(amd_range_init(&pool, 0x1000, 0x8000) == 0);
    CHECK(amd_range_alloc(&pool, 0x1000, 0x1000, &a) == 0 && a == 0x1000);
    CHECK(amd_range_alloc(&pool, 0x2000, 0x4000, &b) == 0 && b == 0x4000);
    CHECK(amd_range_alloc(&pool, 0x2000, 0x1000, &c) == 0 && c == 0x2000);
    CHECK(amd_range_free(&pool, b, 0x1000) < 0);
    CHECK(amd_range_free(&pool, b, 0x2000) == 0);
    CHECK(amd_range_free(&pool, b, 0x2000) < 0);
    CHECK(amd_range_alloc(&pool, 0x2000, 0x4000, &b) == 0 && b == 0x4000);
    CHECK(amd_range_alloc(&pool, 1, 3, &a) < 0);
    CHECK(amd_range_alloc(&pool, ~(uint64_t) 0, 1, &a) < 0);
    CHECK(amd_range_init(&pool, ~(uint64_t) 0, 1) < 0);
    CHECK(amd_range_init(&pool, 0, 128) == 0);
    for(unsigned i = 0; i < AMD_RANGE_SLOTS; i++)
        CHECK(amd_range_alloc(&pool, 1, 1, &a) == 0 && a == i);
    CHECK(amd_range_alloc(&pool, 1, 1, &a) < 0);

    amd_vm_t vm;
    CHECK(amd_vm_init(&vm, 0x10000) == 0);
    CHECK(amd_vm_alloc(&vm, 0x1000, 0x1000, &a) == 0 && a == 0x1000);
    CHECK(amd_vm_alloc(&vm, 1, 0x1000, &b) < 0);
    CHECK(amd_vm_alloc(&vm, 0x1000, 1, &b) < 0);
    CHECK(amd_vm_free(&vm, a, 0x1000) == 0);

    amd_gart_t gart = {0};
    uint64_t pte;
    CHECK(amd_gfx9_pte(0x200000, 1, &pte) == 0);
    CHECK(pte == (0x200000ULL | 0x67ULL | (3ULL << 57)));
    CHECK(amd_gfx9_pte(0x200000, 0, &pte) == 0 && !(pte & 0x40));
    CHECK(amd_gfx9_pte(0x200001, 1, &pte) < 0);
    CHECK(amd_gfx9_pte(1ULL << 44, 1, &pte) < 0);
    CHECK(amd_gart_init(&gart, AMD_GART_BYTES) == 0);
    CHECK(gart.pages == 16384 && gart.bound == 0);
    CHECK(amd_gart_init(&gart, AMD_GART_BYTES) < 0);
    CHECK(amd_gart_bind(&gart, 0x1000, 0x200000, 2, 1) == 0);
    CHECK(gart.bound == 2 && gart.entries[0] == 0);
    CHECK(gart.entries[2] == gart.entries[1] + AMD_GPU_PAGE);
    CHECK(amd_gart_bind(&gart, 0, 0x300000, 2, 1) < 0 && !gart.entries[0]);
    CHECK(amd_gart_bind(&gart, AMD_GART_BYTES - AMD_GPU_PAGE, 0x200000, 2, 1) < 0);
    CHECK(amd_gart_bind(&gart, 0, AMD_GFX9_DMA_MASK - 4095, 2, 1) < 0);
    CHECK(amd_gart_unbind(&gart, 0, 2) < 0 && gart.bound == 2);
    CHECK(amd_gart_unbind(&gart, 0x1000, 2) == 0 && gart.bound == 0);
    CHECK(amd_gart_unbind(&gart, 0x1000, 2) < 0);
    gart.bound = gart.pages + 1;
    CHECK(amd_gart_bind(&gart, 0, 0x200000, 1, 1) < 0);
    gart.bound = 0;
    amd_gart_fini(&gart);
    CHECK(!allocated && frees == 1 && !gart.entries);
    amd_gart_fini(&gart);
    CHECK(frees == 1);

    amd_ih_t ih = {0};
    CHECK(amd_ih_init(&ih) == 0 && ih.bytes == AMD_IH_BYTES);
    CHECK(amd_ih_init(&ih) < 0);
    uint8_t bytes[32] = {0};
    put32(bytes, 0x85030201U);
    put32(bytes + 4, 0x12345678U);
    put32(bytes + 8, 0x8000abcdU);
    put32(bytes + 12, 0x00345678U);
    put32(bytes + 28, 0xdeadbeefU);
    amd_ih_vector_t iv;
    CHECK(amd_ih_decode(bytes, 31, &iv) < 0);
    CHECK(amd_ih_decode(bytes, 32, &iv) == 0);
    CHECK(iv.client == 1 && iv.source == 2 && iv.ring == 3 && iv.vmid == 5);
    CHECK(iv.vmid_src == 1 && iv.timestamp_src == 1);
    CHECK(iv.timestamp == 0xabcd12345678ULL && iv.pasid == 0x5678 && iv.node == 0x34);
    CHECK(iv.data[3] == 0xdeadbeefU);
    unsigned consumed=0;
    ih.read_offset=ih.bytes-32;
    CHECK(amd_ih_drain(&ih,32,1,count_vector,&consumed)==1 && ih.read_offset==0);
    CHECK(amd_ih_drain(&ih,32,1,count_vector,&consumed)==1 && consumed==2);
    CHECK(amd_ih_drain(&ih,33,1,count_vector,&consumed)<0);
    CHECK(amd_ih_drain(&ih,ih.bytes,1,count_vector,&consumed)<0);
    amd_ih_fini(&ih);
    CHECK(!allocated && frees == 2 && !ih.cpu);

    amd_gmc_layout_t layout;
    CHECK(amd_gmc_decode(0x100, 0x11f, 0x200, &layout) == 0);
    CHECK(layout.valid && layout.fb_base == 0x100000000ULL &&
          layout.fb_size == 0x20000000ULL && layout.fb_offset == 0x200000000ULL);
    CHECK(amd_gmc_decode(4, 3, 0, &layout) < 0);
    CHECK(amd_gmc_decode(0xffffffffU, 0, 0, &layout) < 0);
    amd_vram_t vram;
    amd_vram_init(&vram, 0x20000000ULL);
    CHECK(!vram.available && vram.capacity == vram.firmware_reserved);
    return 0;
}
