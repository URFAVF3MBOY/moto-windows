/*
 * vkcopy: the smallest Vulkan transfer job, to capture with pvrhook.so on Android: vkCmdCopyBuffer of 64 KiB between
 * two host-visible buffers (source = word index ^ 0xC0DE0000, destination = 0x55), on a transfer-capable queue.
 * Imagination's driver runs copies on the transfer data master (TDM, bridge RGXTQ2 138.4) or as compute; the hook's
 * log shows which. Prints what came back.
 *   LD_PRELOAD=./pvrhook.so ./vkcopy
 * SPDX-License-Identifier: MIT
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "vkload.h"

#define CK(x) do { VkResult r_ = (x); if (r_ != VK_SUCCESS) { printf("%s -> %d\n", #x, r_); return 1; } } while (0)
#define SIZE (64u * 1024u)

static VkDevice dev;
static VkPhysicalDeviceMemoryProperties mp;

static int make_buffer(VkBufferUsageFlags usage, VkBuffer *buf, uint32_t **cpu)
{
    VkBufferCreateInfo bci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, SIZE, usage };
    CK(vkCreateBuffer(dev, &bci, NULL, buf));
    VkMemoryRequirements mr;
    vkGetBufferMemoryRequirements(dev, *buf, &mr);
    uint32_t mt = ~0u;
    const VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
        if ((mr.memoryTypeBits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want) { mt = i; break; }
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, mr.size, mt };
    VkDeviceMemory mem;
    CK(vkAllocateMemory(dev, &mai, NULL, &mem));
    CK(vkBindBufferMemory(dev, *buf, mem, 0));
    CK(vkMapMemory(dev, mem, 0, SIZE, 0, (void **)cpu));
    return 0;
}

int main(void)
{
    if (!vkload_init()) return 1;
    VkInstance inst;
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "vkcopy", 1, NULL, 0, VK_API_VERSION_1_1 };
    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app };
    CK(vkCreateInstance(&ici, NULL, &inst));
    vkload_instance(inst);
    uint32_t n = 1;
    VkPhysicalDevice pd;
    VkResult r = vkEnumeratePhysicalDevices(inst, &n, &pd);
    if (r != VK_SUCCESS && r != VK_INCOMPLETE) return 1;
    vkGetPhysicalDeviceMemoryProperties(pd, &mp);

    uint32_t nq = 0, qf = ~0u;
    VkQueueFamilyProperties qp[16];
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, NULL);
    if (nq > 16) nq = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, qp);
    for (uint32_t i = 0; i < nq; i++) {
        printf("queue family %u: flags %x count %u\n", i, qp[i].queueFlags, qp[i].queueCount);
        if ((qp[i].queueFlags & VK_QUEUE_TRANSFER_BIT) && !(qp[i].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT))) qf = i;
    }
    if (qf == ~0u) qf = 0;
    printf("using queue family %u\n", qf);
    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, qf, 1, &prio };
    VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, NULL, 0, 1, &qci };
    CK(vkCreateDevice(pd, &dci, NULL, &dev));
    VkQueue q;
    vkGetDeviceQueue(dev, qf, 0, &q);

    VkBuffer src, dst;
    uint32_t *s, *d;
    if (make_buffer(VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &src, &s) || make_buffer(VK_BUFFER_USAGE_TRANSFER_DST_BIT, &dst, &d)) return 1;
    for (uint32_t i = 0; i < SIZE / 4; i++) s[i] = 0xC0DE0000u ^ i;
    memset(d, 0x55, SIZE);

    VkCommandPoolCreateInfo cpi = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, 0, qf };
    VkCommandPool cp;
    CK(vkCreateCommandPool(dev, &cpi, NULL, &cp));
    VkCommandBufferAllocateInfo cbai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, cp, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1 };
    VkCommandBuffer cb;
    CK(vkAllocateCommandBuffers(dev, &cbai, &cb));
    VkCommandBufferBeginInfo cbbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    CK(vkBeginCommandBuffer(cb, &cbbi));
    VkBufferCopy region = { 0, 0, SIZE };
    vkCmdCopyBuffer(cb, src, dst, 1, &region);
    CK(vkEndCommandBuffer(cb));
    VkFenceCreateInfo fci = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkFence fence;
    CK(vkCreateFence(dev, &fci, NULL, &fence));
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &cb };
    CK(vkQueueSubmit(q, 1, &si, fence));
    CK(vkWaitForFences(dev, 1, &fence, VK_TRUE, 2000000000ull));
    uint32_t bad = 0;
    for (uint32_t i = 0; i < SIZE / 4; i++) bad += d[i] != (0xC0DE0000u ^ i);
    printf("buffer after:  %08x %08x %08x %08x ... %08x; %u of %u words wrong\n", d[0], d[1], d[2], d[3],
           d[SIZE / 4 - 1], bad, SIZE / 4);
    void (*dump_end)(void) = (void (*)(void))dlsym(RTLD_DEFAULT, "pvrhook_dump_end");
    if (dump_end) dump_end();
    return bad ? 2 : 0;
}
