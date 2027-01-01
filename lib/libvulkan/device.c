#include "internal.h"
MVK_PUBLIC VkResult VKAPI_CALL vkCreateDevice(VkPhysicalDevice p,const VkDeviceCreateInfo *ci,const VkAllocationCallbacks *a,VkDevice *out) {
    if(!out) return VK_ERROR_INITIALIZATION_FAILED;
    *out=VK_NULL_HANDLE;
    if(!p || !ci || a || ci->sType!=VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO || ci->pNext || ci->flags)
        return VK_ERROR_INITIALIZATION_FAILED;
    if(ci->enabledLayerCount) return VK_ERROR_LAYER_NOT_PRESENT;
    if(ci->enabledExtensionCount) return VK_ERROR_EXTENSION_NOT_PRESENT;
    if(ci->pEnabledFeatures) {
        VkPhysicalDeviceFeatures zero={0};
        if(memcmp(ci->pEnabledFeatures,&zero,sizeof(zero))) return VK_ERROR_FEATURE_NOT_PRESENT;
    }
    if(ci->queueCreateInfoCount!=1 || !ci->pQueueCreateInfos) return VK_ERROR_INITIALIZATION_FAILED;
    const VkDeviceQueueCreateInfo *q=ci->pQueueCreateInfos;
    if(q->sType!=VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO || q->pNext || q->flags || q->queueFamilyIndex ||
       q->queueCount!=1 || !q->pQueuePriorities || !(q->pQueuePriorities[0]>=0 && q->pQueuePriorities[0]<=1))
        return VK_ERROR_INITIALIZATION_FAILED;
    VkDevice d=calloc(1,sizeof(*d));
    if(!d) return VK_ERROR_OUT_OF_HOST_MEMORY;
    if(pthread_mutex_init(&d->mutex,NULL)) { free(d); return VK_ERROR_OUT_OF_HOST_MEMORY; }
    d->backend=p->backend; d->caps=p->caps; d->queue.device=d;
    VkResult r=d->backend->open(p->ordinal,&d->ctx);
    if(r!=VK_SUCCESS) { pthread_mutex_destroy(&d->mutex); free(d); return r; }
    *out=d; return VK_SUCCESS;
}
MVK_PUBLIC void VKAPI_CALL vkDestroyDevice(VkDevice d,const VkAllocationCallbacks *a) {
    (void)a; if(d) { d->backend->close(d->ctx); pthread_mutex_destroy(&d->mutex); free(d); }
}
MVK_PUBLIC void VKAPI_CALL vkGetDeviceQueue(VkDevice d,uint32_t family,uint32_t index,VkQueue *out) {
    *out=d && !family && !index ? &d->queue : VK_NULL_HANDLE;
}
MVK_PUBLIC VkResult VKAPI_CALL vkDeviceWaitIdle(VkDevice d) {
    pthread_mutex_lock(&d->mutex);
    VkResult r=d->lost?VK_ERROR_DEVICE_LOST:d->backend->status(d->ctx);
    if(r==VK_ERROR_DEVICE_LOST)d->lost=1;
    pthread_mutex_unlock(&d->mutex); return r;
}
MVK_PUBLIC VkResult VKAPI_CALL vkQueueWaitIdle(VkQueue q) { return vkDeviceWaitIdle(q->device); }
