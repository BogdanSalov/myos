#include "amd_internal.h"
#include <fs/devfs.h>
#include <mm/uaccess.h>
#include <proc/mutex.h>
#include <shared/string.h>
#include <shared/errno.h>
#include <drivers/dma_mem.h>
#include <kmsg.h>

#define POOL_BYTES ((MX_GPU_BO_COUNT+1ULL)*MX_GPU_MAX_BO)
#define STAGING ((uint64_t)MX_GPU_BO_COUNT*MX_GPU_MAX_BO)
/* The GART is immutable once published. A fixed boot-owned pool is split
 * into logical objects; all DMA addresses remain in the kernel. */
static mutex_t transfer_lock=MUTEX_INIT;
static int ready(amd_gpu_t *g){
    return g->transfer_ready && !g->hw_unsafe && g->dma_domain==AMD_DMA_TRANSLATED &&
        g->gart_active && g->gart.frozen && g->tmr.active && g->sdma_fw_loaded &&
        amd_dma_healthy(&g->gart.allocator);
}
int amd_transfer_prepare(amd_gpu_t *g){
    if(!g || g->dma_domain!=AMD_DMA_TRANSLATED || g->hw_unsafe || !g->sdma_test.prepared)
        return -1;
    return amd_bo_alloc(g,&g->transfer_pool,POOL_BYTES,AMD_GPU_PAGE,1);
}
void amd_transfer_release(amd_gpu_t *g){
    if(g->transfer_pool.cpu && !g->gart.frozen && !g->hw_unsafe)
        (void)amd_bo_release(g,&g->transfer_pool);
}
static int open_gpu(vfile_t *f){
    amd_gpu_t *g=f->vn->priv;
    mutex_lock(&transfer_lock);
    int r=0;
    if(!ready(g))r=-ENODEV;
    else if(f->mode&VFS_WRITE){
        if(!(f->mode&VFS_READ))r=-EACCES;
        else if(g->transfer_owner)r=-EBUSY;
        else g->transfer_owner=f;
    }
    mutex_unlock(&transfer_lock);return r;
}
static void close_gpu(vfile_t *f){
    amd_gpu_t *g=f->vn->priv;
    mutex_lock(&transfer_lock);
    if(g->transfer_owner==f){
        /* On uncertainty leave the pool pinned and unavailable. Never
         * touch DMA memory while a failed transaction may still run. */
        if(ready(g)){
            memset(g->transfer_pool.cpu,0,POOL_BYTES);
            memset(g->transfer_sizes,0,sizeof(g->transfer_sizes));
            dma_wmb();
        }
        g->transfer_owner=NULL;
    }
    mutex_unlock(&transfer_lock);
}
static int range(amd_gpu_t *g,uint32_t h,uint64_t off,uint64_t n){
    if(!h || h>MX_GPU_BO_COUNT || !n)return 0;
    uint64_t size=g->transfer_sizes[h-1];
    return off<=size && n<=size-off;
}
static uint64_t base(uint32_t h){return (uint64_t)(h-1)*MX_GPU_MAX_BO;}
static int transfer(amd_gpu_t *g,uint64_t from,uint64_t to,uint64_t n){
    enum amd_hw_status s=amd_sdma_copy_bo(g,&g->transfer_pool,from,&g->transfer_pool,to,n);
    if(s!=AMD_HW_READY){amd_quarantine(g);return -EIO;}
    dma_rmb();return 0;
}
static int gpu_ioctl(vfile_t *f,uint64_t op,void *arg){
    amd_gpu_t *g=f->vn->priv;
    mx_gpu_req_t q;
    int r=0;
    mutex_lock(&transfer_lock);
    if(!ready(g)){r=-ENODEV;goto out;}
    if(op==MX_GPU_QUERY){
        mx_gpu_info_t info={.abi=MX_GPU_ABI,.flags=MX_GPU_TRANSFER,.vendor=g->dev->vendor,
            .device=g->dev->device,.integrated=g->asic->integrated,.max_bo=MX_GPU_MAX_BO,
            .max_allocations=MX_GPU_BO_COUNT,.heap_size=MX_GPU_BO_COUNT*(uint64_t)MX_GPU_MAX_BO};
        r=copy_to_user(arg,&info,sizeof(info));goto out;
    }
    if(g->transfer_owner!=f){r=-EACCES;goto out;}
    if(op<MX_GPU_ALLOC || op>MX_GPU_FILL){r=-ENOTTY;goto out;}
    if(copy_from_user(&q,arg,sizeof(q))){r=-EFAULT;goto out;}
    if(q.reserved){r=-EINVAL;goto out;}
    uint8_t *pool=g->transfer_pool.cpu;
    if(op==MX_GPU_ALLOC){
        if(!q.size || q.size>MX_GPU_MAX_BO){r=-EINVAL;goto out;}
        unsigned i=0;while(i<MX_GPU_BO_COUNT && g->transfer_sizes[i])i++;
        if(i==MX_GPU_BO_COUNT){r=-ENOSPC;goto out;}
        memset(pool+(uint64_t)i*MX_GPU_MAX_BO,0,MX_GPU_MAX_BO);
        q.handle=i+1;
        if(copy_to_user(arg,&q,sizeof(q))){r=-EFAULT;goto out;}
        g->transfer_sizes[i]=(uint32_t)q.size;goto out;
    }
    if(op==MX_GPU_FREE){
        if(!q.handle || q.handle>MX_GPU_BO_COUNT || !g->transfer_sizes[q.handle-1]){r=-EINVAL;goto out;}
        memset(pool+base(q.handle),0,MX_GPU_MAX_BO);
        g->transfer_sizes[q.handle-1]=0;goto out;
    }
    if(!range(g,q.handle,q.offset,q.size)){r=-EINVAL;goto out;}
    uint64_t to=base(q.handle)+q.offset;
    switch(op){
        case MX_GPU_UPLOAD:
            r=copy_from_user(pool+to,(const void *)(uintptr_t)q.user,q.size);dma_wmb();break;
        case MX_GPU_DOWNLOAD:
            dma_rmb();r=copy_to_user((void *)(uintptr_t)q.user,pool+to,q.size);break;
        case MX_GPU_COPY:{
            if(((q.offset|q.source_offset|q.size)&3) || !range(g,q.source,q.source_offset,q.size)){r=-EINVAL;break;}
            uint64_t from=base(q.source)+q.source_offset;
            if(from<to+q.size && to<from+q.size){r=-EINVAL;break;}
            r=transfer(g,from,to,q.size);break;
        }
        case MX_GPU_FILL:
            if((q.offset|q.size)&3){r=-EINVAL;break;}
            for(uint64_t i=0;i<q.size;i+=4)((uint32_t *)(pool+STAGING))[i/4]=q.value;
            dma_wmb();r=transfer(g,STAGING,to,q.size);break;
    }
out:
    mutex_unlock(&transfer_lock);return r;
}
static const file_ops_t gpu_ops={.open=open_gpu,.close=close_gpu,.ioctl=gpu_ioctl};
int amd_transfer_publish(amd_gpu_t *g,unsigned ordinal){
    if(!g || !g->transfer_pool.cpu || g->hw_unsafe || g->dma_domain!=AMD_DMA_TRANSLATED ||
       g->sdma_run_result!=AMD_HW_READY || !g->sdma_test.restored || !g->gart_active ||
       !g->gart.frozen || !g->tmr.active || !amd_dma_healthy(&g->gart.allocator))return -1;
    /* Verify the actual runtime BO path, not merely the boot test BO. */
    uint32_t *src=(uint32_t *)((uint8_t *)g->transfer_pool.cpu+STAGING);
    volatile uint32_t *dst=g->transfer_pool.cpu;
    for(unsigned i=0;i<MX_GPU_MAX_BO/4;i++){src[i]=0x5a730000U^i;dst[i]=0;}
    dma_wmb();
    if(transfer(g,STAGING,0,MX_GPU_MAX_BO)<0)return -1;
    for(unsigned i=0;i<MX_GPU_MAX_BO/4;i++)if(dst[i]!=(0x5a730000U^i)){
        amd_quarantine(g);return -1;
    }
    memset(g->transfer_pool.cpu,0,POOL_BYTES);dma_wmb();
    char name[24];snprintf(name,sizeof(name),"gpu%u",ordinal);
    g->transfer_ready=1;
    if(devfs_register(name,&gpu_ops,0,g)<0){g->transfer_ready=0;return -1;}
    printk(KERN_INFO "amdgpu: /dev/%s Vulkan SDMA transfer verified (IOVA)\n",name);
    return 0;
}
