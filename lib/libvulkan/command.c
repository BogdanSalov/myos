#include "internal.h"
static void reset(VkCommandBuffer c) { c->count=0; c->error=VK_SUCCESS; c->state=MVK_INITIAL; }
static void drop(VkCommandBuffer c) { free(c->cmds); free(c); }
MVK_PUBLIC VkResult VKAPI_CALL vkCreateCommandPool(VkDevice d,const VkCommandPoolCreateInfo *ci,const VkAllocationCallbacks *a,VkCommandPool *out) {
    if(!out) return VK_ERROR_INITIALIZATION_FAILED;
    *out=VK_NULL_HANDLE;
    if(!ci || a || ci->sType!=VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO || ci->pNext || ci->queueFamilyIndex ||
       (ci->flags&~(VK_COMMAND_POOL_CREATE_TRANSIENT_BIT|VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT))) return VK_ERROR_FEATURE_NOT_PRESENT;
    VkCommandPool p=calloc(1,sizeof(*p));
    if(!p) return VK_ERROR_OUT_OF_HOST_MEMORY;
    p->device=d; p->flags=ci->flags; *out=p; return VK_SUCCESS;
}
MVK_PUBLIC void VKAPI_CALL vkDestroyCommandPool(VkDevice d,VkCommandPool p,const VkAllocationCallbacks *a) {
    (void)a; if(!p || p->device!=d) return;
    while(p->head) { VkCommandBuffer c=p->head; p->head=c->next; drop(c); } free(p);
}
MVK_PUBLIC VkResult VKAPI_CALL vkResetCommandPool(VkDevice d,VkCommandPool p,VkCommandPoolResetFlags flags) {
    if(!p || p->device!=d || (flags&~VK_COMMAND_POOL_RESET_RELEASE_RESOURCES_BIT)) return VK_ERROR_INITIALIZATION_FAILED;
    for(VkCommandBuffer c=p->head;c;c=c->next) {
        reset(c); if(flags) { free(c->cmds); c->cmds=NULL; c->capacity=0; }
    } return VK_SUCCESS;
}
MVK_PUBLIC void VKAPI_CALL vkFreeCommandBuffers(VkDevice d,VkCommandPool p,uint32_t n,const VkCommandBuffer *v) {
    if(!p || p->device!=d) return;
    for(uint32_t i=0;i<n;++i) {
        VkCommandBuffer *link=&p->head;
        while(*link && *link!=v[i]) link=&(*link)->next;
        if(*link) { VkCommandBuffer c=*link; *link=c->next; drop(c); }
    }
}
MVK_PUBLIC VkResult VKAPI_CALL vkAllocateCommandBuffers(VkDevice d,const VkCommandBufferAllocateInfo *ci,VkCommandBuffer *v) {
    if(!ci || !v || ci->sType!=VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO || ci->pNext || !ci->commandPool ||
       ci->commandPool->device!=d || ci->level!=VK_COMMAND_BUFFER_LEVEL_PRIMARY) return VK_ERROR_FEATURE_NOT_PRESENT;
    for(uint32_t i=0;i<ci->commandBufferCount;++i) v[i]=VK_NULL_HANDLE;
    for(uint32_t i=0;i<ci->commandBufferCount;++i) {
        VkCommandBuffer c=calloc(1,sizeof(*c));
        if(!c) { vkFreeCommandBuffers(d,ci->commandPool,i,v); for(uint32_t j=0;j<i;++j) v[j]=VK_NULL_HANDLE; return VK_ERROR_OUT_OF_HOST_MEMORY; }
        c->pool=ci->commandPool; c->next=c->pool->head; c->pool->head=c; v[i]=c;
    } return VK_SUCCESS;
}
MVK_PUBLIC VkResult VKAPI_CALL vkBeginCommandBuffer(VkCommandBuffer c,const VkCommandBufferBeginInfo *ci) {
    if(!ci || ci->sType!=VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO || ci->pNext ||
       c->state==MVK_RECORDING || (c->state!=MVK_INITIAL && !(c->pool->flags&VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT)) ||
       (ci->flags&~(VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT|VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT))) return VK_ERROR_INITIALIZATION_FAILED;
    reset(c); c->flags=ci->flags; c->state=MVK_RECORDING; return VK_SUCCESS;
}
MVK_PUBLIC VkResult VKAPI_CALL vkEndCommandBuffer(VkCommandBuffer c) {
    if(c->state!=MVK_RECORDING) return VK_ERROR_INITIALIZATION_FAILED;
    c->state=c->error==VK_SUCCESS?MVK_EXECUTABLE:MVK_INVALID; return c->error;
}
MVK_PUBLIC VkResult VKAPI_CALL vkResetCommandBuffer(VkCommandBuffer c,VkCommandBufferResetFlags flags) {
    if(!(c->pool->flags&VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT) || (flags&~VK_COMMAND_BUFFER_RESET_RELEASE_RESOURCES_BIT)) return VK_ERROR_INITIALIZATION_FAILED;
    reset(c); if(flags) { free(c->cmds); c->cmds=NULL; c->capacity=0; } return VK_SUCCESS;
}
static void append(VkCommandBuffer c,mvk_cmd cmd) {
    if(c->state!=MVK_RECORDING || c->error!=VK_SUCCESS) return;
    if(c->count==MVK_MAX_COMMANDS) { c->error=VK_ERROR_OUT_OF_HOST_MEMORY; return; }
    if(c->count==c->capacity) {
        size_t cap=c->capacity?c->capacity*2:16;
        mvk_cmd *v=realloc(c->cmds,cap*sizeof(*v));
        if(!v) { c->error=VK_ERROR_OUT_OF_HOST_MEMORY; return; }
        c->cmds=v; c->capacity=cap;
    } c->cmds[c->count++]=cmd;
}
static int valid_buffer(VkCommandBuffer c,VkBuffer b,VkBufferUsageFlags usage,uint64_t off,uint64_t n) {
    return b && b->device==c->pool->device && b->memory && (b->usage&usage) && n && mvk_range(b->size,off,n);
}
MVK_PUBLIC void VKAPI_CALL vkCmdCopyBuffer(VkCommandBuffer c,VkBuffer src,VkBuffer dst,uint32_t n,const VkBufferCopy *v) {
    if(c->state!=MVK_RECORDING || c->error!=VK_SUCCESS) return;
    for(uint32_t i=0;i<n;++i) {
        if(((v[i].srcOffset|v[i].dstOffset|v[i].size)&3) ||
           !valid_buffer(c,src,VK_BUFFER_USAGE_TRANSFER_SRC_BIT,v[i].srcOffset,v[i].size) ||
           !valid_buffer(c,dst,VK_BUFFER_USAGE_TRANSFER_DST_BIT,v[i].dstOffset,v[i].size)) { c->error=VK_ERROR_INITIALIZATION_FAILED; return; }
        uint64_t so=src->offset+v[i].srcOffset,off=dst->offset+v[i].dstOffset;
        if(src->memory==dst->memory && so<off+v[i].size && off<so+v[i].size){c->error=VK_ERROR_INITIALIZATION_FAILED;return;}
        append(c,(mvk_cmd){.src=src,.dst=dst,.so=v[i].srcOffset,.off=v[i].dstOffset,.size=v[i].size});
        if(c->error!=VK_SUCCESS) return;
    }
}
MVK_PUBLIC void VKAPI_CALL vkCmdFillBuffer(VkCommandBuffer c,VkBuffer dst,VkDeviceSize off,VkDeviceSize n,uint32_t value) {
    if(c->state!=MVK_RECORDING || c->error!=VK_SUCCESS) return;
    if(dst && n==VK_WHOLE_SIZE && off<=dst->size) n=(dst->size-off)&~3ull;
    if(((off|n)&3) || !valid_buffer(c,dst,VK_BUFFER_USAGE_TRANSFER_DST_BIT,off,n)) { c->error=VK_ERROR_INITIALIZATION_FAILED; return; }
    append(c,(mvk_cmd){.dst=dst,.off=off,.size=n,.value=value});
}
MVK_PUBLIC VkResult VKAPI_CALL vkQueueSubmit(VkQueue q,uint32_t n,const VkSubmitInfo *v,VkFence fence) {
    VkDevice d=q->device;
    if(fence || (n && !v)) return VK_ERROR_FEATURE_NOT_PRESENT;
    pthread_mutex_lock(&d->mutex);
    VkResult r=d->lost?VK_ERROR_DEVICE_LOST:d->backend->status(d->ctx);
    if(r==VK_ERROR_DEVICE_LOST)d->lost=1;
    for(uint32_t i=0;r==VK_SUCCESS && i<n;++i) {
        if(v[i].sType!=VK_STRUCTURE_TYPE_SUBMIT_INFO || v[i].pNext || v[i].waitSemaphoreCount || v[i].signalSemaphoreCount) { r=VK_ERROR_FEATURE_NOT_PRESENT; break; }
        if(v[i].commandBufferCount && !v[i].pCommandBuffers) { r=VK_ERROR_INITIALIZATION_FAILED; break; }
        for(uint32_t j=0;j<v[i].commandBufferCount;++j) {
            VkCommandBuffer c=v[i].pCommandBuffers[j];
            if(!c || c->pool->device!=d || c->state!=MVK_EXECUTABLE) { r=VK_ERROR_INITIALIZATION_FAILED; break; }
            if(!(c->flags&VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT) || (c->flags&VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT)) {
                for(uint32_t prev=0;prev<=i;++prev) {
                    uint32_t end=prev==i?j:v[prev].commandBufferCount;
                    for(uint32_t k=0;k<end;++k)
                        if(v[prev].pCommandBuffers[k]==c) r=VK_ERROR_INITIALIZATION_FAILED;
                }
                if(r!=VK_SUCCESS) break;
            }
        }
    }
    for(uint32_t i=0;r==VK_SUCCESS && i<n;++i) for(uint32_t j=0;r==VK_SUCCESS && j<v[i].commandBufferCount;++j) {
        VkCommandBuffer c=v[i].pCommandBuffers[j];
        for(size_t k=0;r==VK_SUCCESS && k<c->count;++k) {
            const mvk_cmd *x=&c->cmds[k]; VkBuffer b=x->dst;
            if(x->src) { VkBuffer s=x->src; r=d->backend->copy(d->ctx,s->memory->bo,s->offset+x->so,b->memory->bo,b->offset+x->off,x->size); }
            else r=d->backend->fill(d->ctx,b->memory->bo,b->offset+x->off,x->size,x->value);
        }
        if(c->flags&VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT) c->state=MVK_INVALID;
        if(r!=VK_SUCCESS) { d->lost=1; r=VK_ERROR_DEVICE_LOST; }
    }
    pthread_mutex_unlock(&d->mutex); return r;
}
