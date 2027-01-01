#include "backend.h"
#include "../../../kernel/include/shared/gpu_transfer.h"
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <stdio.h>
#include <stdlib.h>
#include <errno.h>

typedef struct {int fd,failed;} amd_device;
typedef struct {uint32_t handle;uint64_t size,off,len;unsigned char *shadow;} amd_memory;
static int query(int fd,mx_gpu_info_t *q){
    return ioctl(fd,MX_GPU_QUERY,q)==0 && q->abi==MX_GPU_ABI &&
        (q->flags&MX_GPU_TRANSFER) && q->vendor==0x1002 && q->max_bo &&
        q->max_bo<=MX_GPU_MAX_BO && q->max_allocations && q->max_allocations<=MX_GPU_BO_COUNT &&
        q->heap_size>=(uint64_t)q->max_bo && q->heap_size<=(uint64_t)q->max_bo*q->max_allocations;
}
/* Device numbering is immutable until reboot. Never open a different
 * physical device if an earlier GPU was lost after enumeration. */
static int find(uint32_t ordinal,int mode,mx_gpu_info_t *info){
    char path[32];snprintf(path,sizeof(path),"/dev/gpu%u",ordinal);
    int fd=open(path,mode|O_CLOEXEC);
    if(fd<0)return -1;
    if(!query(fd,info)){close(fd);return -1;}
    return fd;
}
static VkResult probe(uint32_t ordinal,mvk_caps *c){
    mx_gpu_info_t q={0};int fd=find(ordinal,O_RDONLY,&q);
    if(fd<0)return VK_NOT_READY;
    close(fd);
    *c=(mvk_caps){.name="AMD Radeon (MyOS SDMA transfer)",.type=q.integrated?VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU:VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU,
        .vendor_id=q.vendor,.device_id=q.device,.queue_flags=VK_QUEUE_TRANSFER_BIT,
        .memory_flags=VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
        .heap_size=q.heap_size,.max_bo=q.max_bo,.max_allocations=q.max_allocations};
    return VK_SUCCESS;
}
static VkResult open_gpu(uint32_t ordinal,void **out){
    mx_gpu_info_t q={0};int fd=find(ordinal,O_RDWR,&q);
    if(fd<0)return VK_ERROR_INITIALIZATION_FAILED;
    amd_device *d=calloc(1,sizeof(*d));
    if(!d){close(fd);return VK_ERROR_OUT_OF_HOST_MEMORY;}
    d->fd=fd;*out=d;return VK_SUCCESS;
}
static void close_gpu(void *ctx){amd_device *d=ctx;close(d->fd);free(d);}
static VkResult status_gpu(void *ctx){
    amd_device *d=ctx;mx_gpu_info_t info={0};
    if(d->failed || !query(d->fd,&info)){d->failed=1;return VK_ERROR_DEVICE_LOST;}
    return VK_SUCCESS;
}
static VkResult call(amd_device *d,unsigned op,mx_gpu_req_t *q){
    if(d->failed)return VK_ERROR_DEVICE_LOST;
    if(ioctl(d->fd,op,q)==0)return VK_SUCCESS;
    if(op==MX_GPU_ALLOC && (errno==ENOMEM || errno==ENOSPC))return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    d->failed=1;return VK_ERROR_DEVICE_LOST;
}
static VkResult alloc_gpu(void *ctx,uint64_t n,void **out){
    amd_memory *m=calloc(1,sizeof(*m));
    if(!m)return VK_ERROR_OUT_OF_HOST_MEMORY;
    mx_gpu_req_t q={.size=n};
    VkResult r=call(ctx,MX_GPU_ALLOC,&q);
    if(r!=VK_SUCCESS){free(m);return r;}
    m->handle=q.handle;m->size=n;*out=m;return VK_SUCCESS;
}
static void release_gpu(void *ctx,void *bo){
    amd_memory *m=bo;mx_gpu_req_t q={.handle=m->handle};
    (void)call(ctx,MX_GPU_FREE,&q);free(m->shadow);free(m);
}
static VkResult sync_map(amd_device *d,amd_memory *m,unsigned op){
    if(!m->shadow)return VK_SUCCESS;
    mx_gpu_req_t q={.handle=m->handle,.offset=m->off,.size=m->len,.user=(uintptr_t)m->shadow};
    return call(d,op,&q);
}
static VkResult map_gpu(void *ctx,void *bo,uint64_t off,uint64_t n,void **out){
    amd_memory *m=bo;
    m->shadow=malloc((size_t)n);
    if(!m->shadow)return VK_ERROR_OUT_OF_HOST_MEMORY;
    m->off=off;m->len=n;
    VkResult r=sync_map(ctx,m,MX_GPU_DOWNLOAD);
    if(r!=VK_SUCCESS){free(m->shadow);m->shadow=NULL;return r;}
    *out=m->shadow;return VK_SUCCESS;
}
static void unmap_gpu(void *ctx,void *bo){
    amd_memory *m=bo;(void)sync_map(ctx,m,MX_GPU_UPLOAD);
    free(m->shadow);m->shadow=NULL;m->off=m->len=0;
}
/* Coherent host shadow synchronized at the synchronous queue boundary.
 * GPU destination updates are visible to persistent host mappings after
 * each completed operation. No CPU emulation of copy or fill. */
static VkResult copy_gpu(void *ctx,void *src,uint64_t so,void *dst,uint64_t off,uint64_t n){
    amd_device *d=ctx;amd_memory *s=src,*t=dst;
    VkResult r=sync_map(d,s,MX_GPU_UPLOAD);
    if(r==VK_SUCCESS && s!=t)r=sync_map(d,t,MX_GPU_UPLOAD);
    mx_gpu_req_t q={.handle=t->handle,.source=s->handle,.offset=off,.source_offset=so,.size=n};
    if(r==VK_SUCCESS)r=call(d,MX_GPU_COPY,&q);
    if(r==VK_SUCCESS)r=sync_map(d,t,MX_GPU_DOWNLOAD);
    return r;
}
static VkResult fill_gpu(void *ctx,void *dst,uint64_t off,uint64_t n,uint32_t value){
    amd_memory *m=dst;amd_device *d=ctx;
    VkResult r=sync_map(d,m,MX_GPU_UPLOAD);
    mx_gpu_req_t q={.handle=m->handle,.offset=off,.size=n,.value=value};
    if(r==VK_SUCCESS)r=call(d,MX_GPU_FILL,&q);
    if(r==VK_SUCCESS)r=sync_map(d,m,MX_GPU_DOWNLOAD);
    return r;
}
const mvk_backend mvk_amd_backend={
    .abi=MVK_BACKEND_ABI,.struct_size=sizeof(mvk_backend),.probe=probe,.open=open_gpu,.close=close_gpu,
    .alloc=alloc_gpu,.release=release_gpu,.map=map_gpu,.unmap=unmap_gpu,.copy=copy_gpu,.fill=fill_gpu,.status=status_gpu
};
