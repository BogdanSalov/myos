#include "backend.h"
#include <stdlib.h>
#include <string.h>
static VkResult probe(void) {
    const char *enable = getenv("MYOS_VULKAN_EXPERIMENTAL_CPU");
    return enable && !strcmp(enable, "1") ? VK_SUCCESS : VK_ERROR_INCOMPATIBLE_DRIVER;
}
static VkResult open_cpu(void **ctx) { *ctx = NULL; return VK_SUCCESS; }
static void close_cpu(void *ctx) { (void)ctx; }
static VkResult alloc_cpu(void *ctx, uint64_t n, void **out) {
    (void)ctx;
    if (n > SIZE_MAX) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    *out = calloc(1, (size_t)n);
    return *out ? VK_SUCCESS : VK_ERROR_OUT_OF_DEVICE_MEMORY;
}
static void release_cpu(void *ctx, void *p) { (void)ctx; free(p); }
static VkResult map_cpu(void *ctx, void *p, uint64_t off, uint64_t n, void **out) {
    (void)ctx; (void)n; *out = (unsigned char *)p + off; return VK_SUCCESS;
}
static void unmap_cpu(void *ctx, void *p) { (void)ctx; (void)p; }
static VkResult copy_cpu(void *ctx, void *src, uint64_t so, void *dst, uint64_t d, uint64_t n) {
    (void)ctx; memmove((unsigned char *)dst+d,(unsigned char *)src+so,(size_t)n); return VK_SUCCESS;
}
static VkResult fill_cpu(void *ctx, void *dst, uint64_t off, uint64_t n, uint32_t v) {
    (void)ctx;
    unsigned char *p = (unsigned char *)dst+off;
    for (uint64_t i=0; i<n; i+=4) memcpy(p+i,&v,4);
    return VK_SUCCESS;
}
const mvk_backend mvk_cpu_backend = {
    .abi=MVK_BACKEND_ABI, .struct_size=sizeof(mvk_backend),
    .name="MyOS experimental CPU transfer", .type=VK_PHYSICAL_DEVICE_TYPE_CPU,
    .probe=probe, .open=open_cpu, .close=close_cpu, .alloc=alloc_cpu,
    .release=release_cpu, .map=map_cpu, .unmap=unmap_cpu, .copy=copy_cpu, .fill=fill_cpu
};
