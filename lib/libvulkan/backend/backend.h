#ifndef MVK_BACKEND_H
#define MVK_BACKEND_H
#include <stddef.h>
#include <stdint.h>
#include <vulkan/vulkan_core.h>
/* Private, versioned source-level interface. Never a kernel ABI.
 * All sizes are bytes. Backend owns allocations and any device state.
 * Synchronous completion is required by this revision; later revisions
 * can add queue/fence operations without changing public Vulkan handles. */
#define MVK_BACKEND_ABI 2u
/* The initial contract supports one memory type and queue family per device.
 * A backend may expose multiple physical devices. Probe returns VK_NOT_READY
 * at the end of its enumeration; ordinals are stable for the instance lifetime. */
typedef struct mvk_caps {
    const char *name;
    VkPhysicalDeviceType type;
    uint32_t vendor_id, device_id;
    VkQueueFlags queue_flags;
    VkMemoryPropertyFlags memory_flags;
    VkMemoryHeapFlags heap_flags;
    uint64_t heap_size, max_bo;
    uint32_t max_allocations;
} mvk_caps;
typedef struct mvk_backend {
    uint32_t abi;
    size_t struct_size;
    VkResult (*probe)(uint32_t ordinal, mvk_caps *);
    VkResult (*open)(uint32_t ordinal, void **);
    void (*close)(void *);
    VkResult (*alloc)(void *, uint64_t, void **);
    void (*release)(void *, void *);
    VkResult (*map)(void *, void *, uint64_t, uint64_t, void **);
    void (*unmap)(void *, void *);
    VkResult (*copy)(void *, void *, uint64_t, void *, uint64_t, uint64_t);
    VkResult (*fill)(void *, void *, uint64_t, uint64_t, uint32_t);
    VkResult (*status)(void *);
} mvk_backend;
extern const mvk_backend mvk_cpu_backend;
extern const mvk_backend mvk_amd_backend;
size_t mvk_backend_count(void);
const mvk_backend *mvk_backend_at(size_t);
#endif
