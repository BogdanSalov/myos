#include "internal.h"
MVK_PUBLIC VkResult VKAPI_CALL vkCreateInstance(const VkInstanceCreateInfo *ci,const VkAllocationCallbacks *a,VkInstance *out) {
    if (!out) return VK_ERROR_INITIALIZATION_FAILED;
    *out=VK_NULL_HANDLE;
    if (!ci || a || ci->sType!=VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO || ci->pNext || ci->flags)
        return VK_ERROR_INITIALIZATION_FAILED;
    if (ci->enabledLayerCount) return VK_ERROR_LAYER_NOT_PRESENT;
    if (ci->enabledExtensionCount) return VK_ERROR_EXTENSION_NOT_PRESENT;
    if (ci->pApplicationInfo && ci->pApplicationInfo->apiVersion &&
        ci->pApplicationInfo->apiVersion > VK_API_VERSION_1_0) return VK_ERROR_INCOMPATIBLE_DRIVER;
    VkInstance i=calloc(1,sizeof(*i));
    if (!i) return VK_ERROR_OUT_OF_HOST_MEMORY;
    for (size_t n=0;n<mvk_backend_count();++n) {
        const mvk_backend *b=mvk_backend_at(n);
        if(!b) continue;
        for(uint32_t ordinal=0;ordinal<MVK_MAX_PHYSICAL && i->count<MVK_MAX_PHYSICAL;++ordinal) {
            mvk_caps caps={0};
            if(b->probe(ordinal,&caps)!=VK_SUCCESS) break;
            if(!caps.name || !caps.heap_size || !caps.max_bo || caps.max_bo>caps.heap_size ||
               !caps.max_allocations || caps.queue_flags!=VK_QUEUE_TRANSFER_BIT ||
               (caps.memory_flags&(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT))!=
               (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) continue;
            struct VkPhysicalDevice_T *v=realloc(i->physical,(i->count+1)*sizeof(*v));
            if(!v) { free(i->physical); free(i); return VK_ERROR_OUT_OF_HOST_MEMORY; }
            i->physical=v;
            v[i->count++]=(struct VkPhysicalDevice_T){.backend=b,.ordinal=ordinal,.caps=caps};
        }
    }
    *out=i; return VK_SUCCESS;
}
MVK_PUBLIC void VKAPI_CALL vkDestroyInstance(VkInstance i,const VkAllocationCallbacks *a) {
    (void)a; if(i) { free(i->physical); free(i); }
}
MVK_PUBLIC VkResult VKAPI_CALL vkEnumerateInstanceExtensionProperties(const char *layer,uint32_t *n,VkExtensionProperties *p) {
    (void)p; if(layer) return VK_ERROR_LAYER_NOT_PRESENT; if(!n) return VK_ERROR_INITIALIZATION_FAILED; *n=0; return VK_SUCCESS;
}
MVK_PUBLIC VkResult VKAPI_CALL vkEnumerateInstanceLayerProperties(uint32_t *n,VkLayerProperties *p) {
    (void)p; if(!n) return VK_ERROR_INITIALIZATION_FAILED; *n=0; return VK_SUCCESS;
}
MVK_PUBLIC VkResult VKAPI_CALL vkEnumeratePhysicalDevices(VkInstance i,uint32_t *n,VkPhysicalDevice *p) {
    if(!i || !n) return VK_ERROR_INITIALIZATION_FAILED;
    if(!p) { *n=i->count; return VK_SUCCESS; }
    uint32_t count=*n<i->count?*n:i->count;
    for(uint32_t k=0;k<count;++k) p[k]=&i->physical[k];
    *n=count; return count<i->count?VK_INCOMPLETE:VK_SUCCESS;
}
MVK_PUBLIC void VKAPI_CALL vkGetPhysicalDeviceProperties(VkPhysicalDevice p,VkPhysicalDeviceProperties *o) {
    memset(o,0,sizeof(*o));
    /* 0 deliberately indicates no complete Vulkan core version yet. */
    o->deviceType=p->caps.type;
    o->vendorID=p->caps.vendor_id; o->deviceID=p->caps.device_id;
    strncpy(o->deviceName,p->caps.name,sizeof(o->deviceName)-1);
    o->driverVersion=VK_MAKE_VERSION(0,1,0);
    o->limits.maxMemoryAllocationCount=p->caps.max_allocations;
    o->limits.nonCoherentAtomSize=1;
    o->limits.minMemoryMapAlignment=1;
}
MVK_PUBLIC void VKAPI_CALL vkGetPhysicalDeviceFeatures(VkPhysicalDevice p,VkPhysicalDeviceFeatures *o) {
    (void)p; memset(o,0,sizeof(*o));
}
MVK_PUBLIC void VKAPI_CALL vkGetPhysicalDeviceQueueFamilyProperties(VkPhysicalDevice p,uint32_t *n,VkQueueFamilyProperties *o) {
    if(!o) { *n=1; return; }
    if(*n) { memset(o,0,sizeof(*o)); o->queueFlags=p->caps.queue_flags; o->queueCount=1; *n=1; }
}
MVK_PUBLIC void VKAPI_CALL vkGetPhysicalDeviceMemoryProperties(VkPhysicalDevice p,VkPhysicalDeviceMemoryProperties *o) {
    memset(o,0,sizeof(*o)); o->memoryTypeCount=1; o->memoryHeapCount=1;
    o->memoryTypes[0].propertyFlags=p->caps.memory_flags;
    o->memoryHeaps[0].size=p->caps.heap_size;
    o->memoryHeaps[0].flags=p->caps.heap_flags;
}
MVK_PUBLIC VkResult VKAPI_CALL vkEnumerateDeviceExtensionProperties(VkPhysicalDevice p,const char *layer,uint32_t *n,VkExtensionProperties *o) {
    (void)p; return vkEnumerateInstanceExtensionProperties(layer,n,o);
}
MVK_PUBLIC VkResult VKAPI_CALL vkEnumerateDeviceLayerProperties(VkPhysicalDevice p,uint32_t *n,VkLayerProperties *o) {
    (void)p; return vkEnumerateInstanceLayerProperties(n,o);
}
