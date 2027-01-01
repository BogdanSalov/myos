/* Exercise the real Vulkan dispatch and AMD backend against a mock kernel
 * ABI. This proves routing and host shadow semantics, not GPU execution. */
#include <vulkan/vulkan_core.h>
#include <stdint.h>
#include "../kernel/include/shared/gpu_transfer.h"
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
static unsigned char storage[MX_GPU_BO_COUNT][MX_GPU_MAX_BO];
static unsigned used[MX_GPU_BO_COUNT],copies,fills,uploads,downloads,writer,fail;
int __wrap_open(const char *p,int flags,...){
    if(strcmp(p,"/dev/gpu0")){errno=ENOENT;return -1;}
    if((flags&O_ACCMODE)==O_RDWR){if(writer){errno=EBUSY;return -1;}writer=1;return 11;}
    return 10;
}
int __wrap_close(int fd){
    if(fd==11){writer=0;memset(used,0,sizeof(used));}
    return 0;
}
int __wrap_ioctl(int fd,unsigned long op,...){
    va_list ap;va_start(ap,op);void *a=va_arg(ap,void *);va_end(ap);
    if(fail){errno=EIO;return -1;}
    if(op==MX_GPU_QUERY){*(mx_gpu_info_t*)a=(mx_gpu_info_t){.abi=1,.flags=1,.vendor=0x1002,.device=0x164c,
        .integrated=1,.max_bo=MX_GPU_MAX_BO,.max_allocations=MX_GPU_BO_COUNT,.heap_size=MX_GPU_MAX_BO*(uint64_t)MX_GPU_BO_COUNT};return 0;}
    assert(fd==11 && writer);
    mx_gpu_req_t *q=a;
    if(op==MX_GPU_ALLOC){
        for(unsigned i=0;i<MX_GPU_BO_COUNT;i++)if(!used[i]){used[i]=q->size;q->handle=i+1;memset(storage[i],0,MX_GPU_MAX_BO);return 0;}
        errno=ENOSPC;return -1;
    }
    assert(q->handle && q->handle<=MX_GPU_BO_COUNT);
    unsigned i=q->handle-1;assert(used[i]);
    if(op==MX_GPU_FREE){used[i]=0;return 0;}
    assert(q->offset<=used[i] && q->size<=used[i]-q->offset);
    unsigned char *d=storage[i]+q->offset;
    switch(op){
        case MX_GPU_UPLOAD:++uploads;memcpy(d,(void*)(uintptr_t)q->user,q->size);return 0;
        case MX_GPU_DOWNLOAD:++downloads;memcpy((void*)(uintptr_t)q->user,d,q->size);return 0;
        case MX_GPU_COPY:++copies;assert(q->source && q->source<=MX_GPU_BO_COUNT);memcpy(d,storage[q->source-1]+q->source_offset,q->size);return 0;
        case MX_GPU_FILL:++fills;for(uint64_t j=0;j<q->size;j+=4)memcpy(d+j,&q->value,4);return 0;
    }
    assert(0);return -1;
}
#define OK(x) assert((x)==VK_SUCCESS)
int main(void){
    unsetenv("MYOS_VULKAN_EXPERIMENTAL_CPU");
    VkInstanceCreateInfo ci={.sType=VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};VkInstance instance;OK(vkCreateInstance(&ci,NULL,&instance));
    uint32_t n=1;VkPhysicalDevice p;OK(vkEnumeratePhysicalDevices(instance,&n,&p));assert(n==1);
    VkPhysicalDeviceProperties props;vkGetPhysicalDeviceProperties(p,&props);assert(props.vendorID==0x1002 && props.deviceID==0x164c && props.deviceType==VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU);
    float prio=1;VkDeviceQueueCreateInfo qi={.sType=VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,.queueCount=1,.pQueuePriorities=&prio};
    VkDeviceCreateInfo di={.sType=VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,.queueCreateInfoCount=1,.pQueueCreateInfos=&qi};
    VkDevice d;OK(vkCreateDevice(p,&di,NULL,&d));VkQueue queue;vkGetDeviceQueue(d,0,0,&queue);
    VkMemoryAllocateInfo mi={.sType=VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,.allocationSize=128};
    VkDeviceMemory m;OK(vkAllocateMemory(d,&mi,NULL,&m));void *ptr;OK(vkMapMemory(d,m,0,128,0,&ptr));
    memset(ptr,0x33,64);memset((unsigned char*)ptr+64,0x11,64);
    VkBufferCreateInfo bi={.sType=VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,.size=64,.usage=3};
    VkBuffer a,b;OK(vkCreateBuffer(d,&bi,NULL,&a));OK(vkCreateBuffer(d,&bi,NULL,&b));OK(vkBindBufferMemory(d,a,m,0));OK(vkBindBufferMemory(d,b,m,64));
    VkCommandPoolCreateInfo pi={.sType=VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};VkCommandPool pool;OK(vkCreateCommandPool(d,&pi,NULL,&pool));
    VkCommandBufferAllocateInfo ai={.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,.commandPool=pool,.commandBufferCount=1};VkCommandBuffer c;OK(vkAllocateCommandBuffers(d,&ai,&c));
    VkCommandBufferBeginInfo begin={.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};OK(vkBeginCommandBuffer(c,&begin));
    VkBufferCopy region={.size=64};vkCmdCopyBuffer(c,a,b,1,&region);vkCmdFillBuffer(c,a,0,64,0x12345678);OK(vkEndCommandBuffer(c));
    VkSubmitInfo si={.sType=VK_STRUCTURE_TYPE_SUBMIT_INFO,.commandBufferCount=1,.pCommandBuffers=&c};OK(vkQueueSubmit(queue,1,&si,VK_NULL_HANDLE));
    assert(copies==1 && fills==1 && uploads>=2 && downloads>=3);
    for(unsigned i=0;i<16;i++){assert(((uint32_t*)ptr)[i]==0x12345678);assert(((uint32_t*)ptr)[16+i]==0x33333333);}
    vkUnmapMemory(d,m);vkDestroyCommandPool(d,pool,NULL);vkDestroyBuffer(d,a,NULL);vkDestroyBuffer(d,b,NULL);vkFreeMemory(d,m,NULL);
    fail=1;assert(vkDeviceWaitIdle(d)==VK_ERROR_DEVICE_LOST);vkDestroyDevice(d,NULL);vkDestroyInstance(instance,NULL);
    puts("Vulkan AMD transport mock OK");return 0;
}
