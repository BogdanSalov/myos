#include "internal.h"
MVK_PUBLIC VkResult VKAPI_CALL vkAllocateMemory(VkDevice d,const VkMemoryAllocateInfo *ci,const VkAllocationCallbacks *a,VkDeviceMemory *out) {
    if(!out) return VK_ERROR_INITIALIZATION_FAILED;
    *out=VK_NULL_HANDLE;
    if(!ci || a || ci->sType!=VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO || ci->pNext || ci->memoryTypeIndex ||
       !ci->allocationSize || ci->allocationSize>d->caps.max_bo) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    VkDeviceMemory m=calloc(1,sizeof(*m));
    if(!m) return VK_ERROR_OUT_OF_HOST_MEMORY;
    pthread_mutex_lock(&d->mutex);
    VkResult r=d->lost?VK_ERROR_DEVICE_LOST:VK_ERROR_OUT_OF_DEVICE_MEMORY;
    if(!d->lost && d->allocation_count>=d->caps.max_allocations) r=VK_ERROR_TOO_MANY_OBJECTS;
    else if(!d->lost && ci->allocationSize<=d->caps.heap_size-d->allocated) {
        r=d->backend->alloc(d->ctx,ci->allocationSize,&m->bo);
        if(r==VK_SUCCESS) { d->allocated+=ci->allocationSize; ++d->allocation_count; }
    }
    if(r==VK_ERROR_DEVICE_LOST)d->lost=1;
    pthread_mutex_unlock(&d->mutex);
    if(r!=VK_SUCCESS) { free(m); return r; }
    m->device=d; m->size=ci->allocationSize; *out=m; return VK_SUCCESS;
}
MVK_PUBLIC void VKAPI_CALL vkFreeMemory(VkDevice d,VkDeviceMemory m,const VkAllocationCallbacks *a) {
    (void)a; if(!m || m->device!=d) return;
    pthread_mutex_lock(&d->mutex);
    if(m->mapped) d->backend->unmap(d->ctx,m->bo);
    d->backend->release(d->ctx,m->bo); d->allocated-=m->size; --d->allocation_count;
    pthread_mutex_unlock(&d->mutex); free(m);
}
MVK_PUBLIC VkResult VKAPI_CALL vkMapMemory(VkDevice d,VkDeviceMemory m,VkDeviceSize off,VkDeviceSize size,VkMemoryMapFlags flags,void **out) {
    if(!out) return VK_ERROR_MEMORY_MAP_FAILED;
    *out=NULL;
    if(!m || m->device!=d || flags || m->mapped || off>=m->size) return VK_ERROR_MEMORY_MAP_FAILED;
    if(size==VK_WHOLE_SIZE) size=m->size-off;
    if(!size || !mvk_range(m->size,off,size)) return VK_ERROR_MEMORY_MAP_FAILED;
    pthread_mutex_lock(&d->mutex);
    VkResult r=d->lost?VK_ERROR_DEVICE_LOST:d->backend->map(d->ctx,m->bo,off,size,out);
    if(r==VK_SUCCESS) m->mapped=1;
    if(r==VK_ERROR_DEVICE_LOST)d->lost=1;
    pthread_mutex_unlock(&d->mutex); return r;
}
MVK_PUBLIC void VKAPI_CALL vkUnmapMemory(VkDevice d,VkDeviceMemory m) {
    if(!m || m->device!=d || !m->mapped) return;
    pthread_mutex_lock(&d->mutex); d->backend->unmap(d->ctx,m->bo); m->mapped=0; pthread_mutex_unlock(&d->mutex);
}
MVK_PUBLIC VkResult VKAPI_CALL vkCreateBuffer(VkDevice d,const VkBufferCreateInfo *ci,const VkAllocationCallbacks *a,VkBuffer *out) {
    if(!out) return VK_ERROR_INITIALIZATION_FAILED;
    *out=VK_NULL_HANDLE;
    if(!ci || a || ci->sType!=VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO || ci->pNext || ci->flags ||
       !ci->size || ci->size>d->caps.max_bo || !ci->usage || (ci->usage&~MVK_USAGE) ||
       ci->sharingMode!=VK_SHARING_MODE_EXCLUSIVE) return VK_ERROR_FEATURE_NOT_PRESENT;
    VkBuffer b=calloc(1,sizeof(*b));
    if(!b) return VK_ERROR_OUT_OF_HOST_MEMORY;
    b->device=d; b->size=ci->size; b->usage=ci->usage; *out=b; return VK_SUCCESS;
}
MVK_PUBLIC void VKAPI_CALL vkDestroyBuffer(VkDevice d,VkBuffer b,const VkAllocationCallbacks *a) {
    (void)a; if(b && b->device==d) free(b);
}
MVK_PUBLIC void VKAPI_CALL vkGetBufferMemoryRequirements(VkDevice d,VkBuffer b,VkMemoryRequirements *o) {
    (void)d; o->size=(b->size+3)&~3ull; o->alignment=4; o->memoryTypeBits=1;
}
MVK_PUBLIC VkResult VKAPI_CALL vkBindBufferMemory(VkDevice d,VkBuffer b,VkDeviceMemory m,VkDeviceSize off) {
    if(!b || !m || b->device!=d || m->device!=d || b->memory || (off&3) ||
       !mvk_range(m->size,off,(b->size+3)&~3ull)) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    b->memory=m; b->offset=off; return VK_SUCCESS;
}
