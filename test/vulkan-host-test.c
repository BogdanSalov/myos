#include <vulkan/vulkan_core.h>
#include <assert.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdio.h>
#define OK(x) assert((x)==VK_SUCCESS)
int main(void) {
    VkInstanceCreateInfo ici={.sType=VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    VkInstance i; uint32_t n=0;
    unsetenv("MYOS_VULKAN_EXPERIMENTAL_CPU");
    OK(vkCreateInstance(&ici,NULL,&i)); OK(vkEnumeratePhysicalDevices(i,&n,NULL)); assert(n==0); vkDestroyInstance(i,NULL);
    assert(setenv("MYOS_VULKAN_EXPERIMENTAL_CPU","1",1)==0);
    OK(vkCreateInstance(&ici,NULL,&i)); OK(vkEnumeratePhysicalDevices(i,&n,NULL)); assert(n==1);
    VkPhysicalDevice p; n=1; OK(vkEnumeratePhysicalDevices(i,&n,&p));
    assert(vkGetInstanceProcAddr(i,"vkCreateDevice")); assert(!vkGetInstanceProcAddr(NULL,"vkCreateDevice"));
    VkPhysicalDeviceProperties prop; vkGetPhysicalDeviceProperties(p,&prop); assert(prop.apiVersion==0 && prop.deviceType==VK_PHYSICAL_DEVICE_TYPE_CPU);
    float priority=1;
    VkDeviceQueueCreateInfo qi={.sType=VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,.queueCount=1,.pQueuePriorities=&priority};
    VkDeviceCreateInfo di={.sType=VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,.queueCreateInfoCount=1,.pQueueCreateInfos=&qi};
    VkDevice d; OK(vkCreateDevice(p,&di,NULL,&d)); VkQueue q; vkGetDeviceQueue(d,0,0,&q);
    assert(q && vkGetDeviceProcAddr(d,"vkCmdFillBuffer") && !vkGetDeviceProcAddr(d,"vkCmdDraw"));
    VkMemoryAllocateInfo mi={.sType=VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,.allocationSize=128};
    VkDeviceMemory m; OK(vkAllocateMemory(d,&mi,NULL,&m));
    VkBufferCreateInfo bi={.sType=VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,.size=64,.usage=VK_BUFFER_USAGE_TRANSFER_SRC_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    VkBuffer a,b; OK(vkCreateBuffer(d,&bi,NULL,&a)); OK(vkCreateBuffer(d,&bi,NULL,&b));
    OK(vkBindBufferMemory(d,a,m,0)); OK(vkBindBufferMemory(d,b,m,64));
    VkCommandPoolCreateInfo pi={.sType=VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,.flags=VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT};
    VkCommandPool pool; OK(vkCreateCommandPool(d,&pi,NULL,&pool));
    VkCommandBufferAllocateInfo ai={.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,.commandPool=pool,.commandBufferCount=1};
    VkCommandBuffer c; OK(vkAllocateCommandBuffers(d,&ai,&c));
    VkCommandBufferBeginInfo begin={.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    OK(vkBeginCommandBuffer(c,&begin)); vkCmdFillBuffer(c,a,0,64,0x12345678);
    VkBufferCopy region={.size=64}; vkCmdCopyBuffer(c,a,b,1,&region); OK(vkEndCommandBuffer(c));
    VkSubmitInfo si={.sType=VK_STRUCTURE_TYPE_SUBMIT_INFO,.commandBufferCount=1,.pCommandBuffers=&c};
    OK(vkQueueSubmit(q,1,&si,VK_NULL_HANDLE)); OK(vkQueueWaitIdle(q));
    void *ptr; OK(vkMapMemory(d,m,0,VK_WHOLE_SIZE,0,&ptr));
    for(unsigned k=0;k<32;++k) assert(((uint32_t *)ptr)[k]==0x12345678);
    vkUnmapMemory(d,m); assert(vkMapMemory(d,m,129,1,0,&ptr)==VK_ERROR_MEMORY_MAP_FAILED);
    OK(vkResetCommandBuffer(c,0)); OK(vkBeginCommandBuffer(c,&begin));
    vkCmdFillBuffer(c,b,60,8,0); assert(vkEndCommandBuffer(c)!=VK_SUCCESS);
    assert(vkQueueSubmit(q,1,&si,VK_NULL_HANDLE)!=VK_SUCCESS);
    vkDestroyCommandPool(d,pool,NULL); vkDestroyBuffer(d,a,NULL); vkDestroyBuffer(d,b,NULL); vkFreeMemory(d,m,NULL);
    vkDestroyDevice(d,NULL); vkDestroyInstance(i,NULL); puts("Vulkan transfer smoke OK"); return 0;
}
