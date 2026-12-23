/*
 * vktimeline: do timeline semaphores signal? Submits an empty command buffer that signals a timeline semaphore
 * (value 1, then 2) together with a fence, and reports what vkWaitForFences, vkGetSemaphoreCounterValueKHR and
 * vkWaitSemaphoresKHR see. zink tracks batch completion with timeline semaphores and only recycles objects once
 * they advance.
 * SPDX-License-Identifier: MIT
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "vkload.h"

#define CK(x) do { VkResult r_ = (x); if (r_ != VK_SUCCESS) { printf("%s: %d\n", #x, r_); return 1; } } while (0)

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    if (!vkload_init()) return 1;
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "vktimeline", 1, NULL, 0, VK_API_VERSION_1_1 };
    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app };
    VkInstance inst;
    CK(vkCreateInstance(&ici, NULL, &inst));
    vkload_instance(inst);
    PFN_vkGetSemaphoreCounterValueKHR getval = (PFN_vkGetSemaphoreCounterValueKHR)vkl_gipa(inst, "vkGetSemaphoreCounterValueKHR");
    PFN_vkWaitSemaphoresKHR waitsem = (PFN_vkWaitSemaphoresKHR)vkl_gipa(inst, "vkWaitSemaphoresKHR");
    PFN_vkCreateSemaphore createsem = (PFN_vkCreateSemaphore)vkl_gipa(inst, "vkCreateSemaphore");
    PFN_vkGetFenceStatus fencestat = (PFN_vkGetFenceStatus)vkl_gipa(inst, "vkGetFenceStatus");
    PFN_vkResetFences resetf = (PFN_vkResetFences)vkl_gipa(inst, "vkResetFences");
    uint32_t n = 1; VkPhysicalDevice pd;
    vkEnumeratePhysicalDevices(inst, &n, &pd);
    float prio = 1;
    VkDeviceQueueCreateInfo qci = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, 0, 1, &prio };
    VkPhysicalDeviceTimelineSemaphoreFeaturesKHR tf = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES_KHR, NULL, VK_TRUE };
    const char *ext[] = { "VK_KHR_timeline_semaphore" };
    VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &tf, 0, 1, &qci, 0, NULL, 1, ext };
    VkDevice dev;
    CK(vkCreateDevice(pd, &dci, NULL, &dev));
    if (!getval || !waitsem) {
        PFN_vkGetDeviceProcAddr gdpa = (PFN_vkGetDeviceProcAddr)vkl_gipa(inst, "vkGetDeviceProcAddr");
        getval = (PFN_vkGetSemaphoreCounterValueKHR)gdpa(dev, "vkGetSemaphoreCounterValueKHR");
        waitsem = (PFN_vkWaitSemaphoresKHR)gdpa(dev, "vkWaitSemaphoresKHR");
    }
    printf("functions: counter %p, wait %p\n", (void *)getval, (void *)waitsem);
    if (!getval || !waitsem) return 1;
    VkQueue q; vkGetDeviceQueue(dev, 0, 0, &q);
    VkSemaphoreTypeCreateInfoKHR st = { VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO_KHR, NULL, VK_SEMAPHORE_TYPE_TIMELINE_KHR, 0 };
    VkSemaphoreCreateInfo sci = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &st, 0 };
    VkSemaphore sem; CK(createsem(dev, &sci, NULL, &sem));
    VkCommandPoolCreateInfo pci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, 0, 0 };
    VkCommandPool pool; CK(vkCreateCommandPool(dev, &pci, NULL, &pool));
    VkCommandBufferAllocateInfo cai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1 };
    VkCommandBuffer cb; CK(vkAllocateCommandBuffers(dev, &cai, &cb));
    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, 0, NULL };
    CK(vkBeginCommandBuffer(cb, &bi)); CK(vkEndCommandBuffer(cb));
    VkFenceCreateInfo fci = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, NULL, 0 };
    VkFence fence; CK(vkCreateFence(dev, &fci, NULL, &fence));
    int bad = 0;
    for (uint64_t v = 1; v <= 3; v++) {
        int withcb = v != 2;
        VkTimelineSemaphoreSubmitInfoKHR ts = { VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO_KHR, NULL, 0, NULL, 1, &v };
        VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, &ts, 0, NULL, NULL, withcb ? 1u : 0u, withcb ? &cb : NULL, 1, &sem };
        CK(vkQueueSubmit(q, 1, &si, fence));
        VkResult fr = vkWaitForFences(dev, 1, &fence, VK_TRUE, 2000000000ull);
        uint64_t cur = 0; VkResult gr = getval(dev, sem, &cur);
        VkSemaphoreWaitInfoKHR wi = { VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO_KHR, NULL, 0, 1, &sem, &v };
        VkResult wr = waitsem(dev, &wi, 1000000000ull);
        uint64_t cur2 = 0; getval(dev, sem, &cur2);
        printf("signal %llu (%s): fence wait %d status %d, counter %llu (%d), semaphore wait %d, counter after %llu\n",
               (unsigned long long)v, withcb ? "1 command buffer" : "no command buffers", fr, fencestat(dev, fence),
               (unsigned long long)cur, gr, wr, (unsigned long long)cur2);
        if (wr != VK_SUCCESS || cur2 < v) bad = 1;
        resetf(dev, 1, &fence);
    }
    printf(bad ? "timeline semaphores: NOT signalled\n" : "timeline semaphores: OK\n");
    return bad;
}
