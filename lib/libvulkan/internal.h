#ifndef MVK_INTERNAL_H
#define MVK_INTERNAL_H
#include "backend/backend.h"
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#define MVK_PUBLIC __attribute__((visibility("default"))) VKAPI_ATTR
#define MVK_HEAP_SIZE (256ull*1024*1024)
#define MVK_MAX_BO (64ull*1024*1024)
#define MVK_MAX_COMMANDS 65536u
#define MVK_USAGE (VK_BUFFER_USAGE_TRANSFER_SRC_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT)
struct VkPhysicalDevice_T { const mvk_backend *backend; };
struct VkInstance_T { uint32_t count; struct VkPhysicalDevice_T *physical; };
struct VkQueue_T { VkDevice device; };
struct VkDevice_T {
    const mvk_backend *backend;
    void *ctx;
    struct VkQueue_T queue;
    pthread_mutex_t mutex;
    uint64_t allocated;
    int lost;
};
struct VkDeviceMemory_T { VkDevice device; void *bo; uint64_t size; int mapped; };
struct VkBuffer_T { VkDevice device; uint64_t size, offset; VkBufferUsageFlags usage; VkDeviceMemory memory; };
typedef struct mvk_cmd {
    VkBuffer src, dst;
    uint64_t so, off, size;
    uint32_t value;
} mvk_cmd;
enum mvk_state { MVK_INITIAL, MVK_RECORDING, MVK_EXECUTABLE, MVK_INVALID };
struct VkCommandPool_T { VkDevice device; VkCommandPoolCreateFlags flags; VkCommandBuffer head; };
struct VkCommandBuffer_T {
    VkCommandPool pool;
    VkCommandBuffer next;
    enum mvk_state state;
    VkCommandBufferUsageFlags flags;
    VkResult error;
    size_t count, capacity;
    mvk_cmd *cmds;
};
static inline int mvk_range(uint64_t size,uint64_t off,uint64_t n) {
    return off<=size && n<=size-off;
}
#endif
