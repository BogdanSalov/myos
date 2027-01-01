#include "internal.h"
#define ENTRY(x) if(!strcmp(name,#x)) return (PFN_vkVoidFunction)x
static PFN_vkVoidFunction global_proc(const char *name) {
    ENTRY(vkGetInstanceProcAddr); ENTRY(vkCreateInstance);
    ENTRY(vkEnumerateInstanceExtensionProperties); ENTRY(vkEnumerateInstanceLayerProperties);
    return NULL;
}
static PFN_vkVoidFunction device_proc(const char *name) {
    ENTRY(vkGetDeviceProcAddr); ENTRY(vkDestroyDevice); ENTRY(vkGetDeviceQueue);
    ENTRY(vkDeviceWaitIdle); ENTRY(vkQueueWaitIdle); ENTRY(vkQueueSubmit);
    ENTRY(vkAllocateMemory); ENTRY(vkFreeMemory); ENTRY(vkMapMemory); ENTRY(vkUnmapMemory);
    ENTRY(vkCreateBuffer); ENTRY(vkDestroyBuffer); ENTRY(vkGetBufferMemoryRequirements); ENTRY(vkBindBufferMemory);
    ENTRY(vkCreateCommandPool); ENTRY(vkDestroyCommandPool); ENTRY(vkResetCommandPool);
    ENTRY(vkAllocateCommandBuffers); ENTRY(vkFreeCommandBuffers); ENTRY(vkBeginCommandBuffer);
    ENTRY(vkEndCommandBuffer); ENTRY(vkResetCommandBuffer); ENTRY(vkCmdCopyBuffer); ENTRY(vkCmdFillBuffer);
    return NULL;
}
MVK_PUBLIC PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance i,const char *name) {
    if(!name) return NULL;
    PFN_vkVoidFunction f=global_proc(name);
    if(f || !i) return f;
    ENTRY(vkDestroyInstance); ENTRY(vkEnumeratePhysicalDevices); ENTRY(vkGetPhysicalDeviceProperties);
    ENTRY(vkGetPhysicalDeviceFeatures); ENTRY(vkGetPhysicalDeviceQueueFamilyProperties);
    ENTRY(vkGetPhysicalDeviceMemoryProperties); ENTRY(vkEnumerateDeviceExtensionProperties);
    ENTRY(vkEnumerateDeviceLayerProperties); ENTRY(vkCreateDevice);
    return device_proc(name);
}
MVK_PUBLIC PFN_vkVoidFunction VKAPI_CALL vkGetDeviceProcAddr(VkDevice d,const char *name) {
    return d && name ? device_proc(name) : NULL;
}
