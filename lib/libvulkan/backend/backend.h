#ifndef MVK_BACKEND_H
#define MVK_BACKEND_H
#include <stddef.h>
#include <stdint.h>
#include <vulkan/vulkan_core.h>
/* Private, versioned source-level interface. Never a kernel ABI.
 * All sizes are bytes. Backend owns allocations and any device state.
 * Synchronous completion is required by this revision; later revisions
 * can add queue/fence operations without changing public Vulkan handles. */
#define MVK_BACKEND_ABI 1u
typedef struct mvk_backend {
    uint32_t abi;
    size_t struct_size;
    const char *name;
    VkPhysicalDeviceType type;
    VkResult (*probe)(void);
    VkResult (*open)(void **);
    void (*close)(void *);
    VkResult (*alloc)(void *, uint64_t, void **);
    void (*release)(void *, void *);
    VkResult (*map)(void *, void *, uint64_t, uint64_t, void **);
    void (*unmap)(void *, void *);
    VkResult (*copy)(void *, void *, uint64_t, void *, uint64_t, uint64_t);
    VkResult (*fill)(void *, void *, uint64_t, uint64_t, uint32_t);
} mvk_backend;
extern const mvk_backend mvk_cpu_backend;
size_t mvk_backend_count(void);
const mvk_backend *mvk_backend_at(size_t);
#endif
