#pragma once
#define VK_NO_PROTOTYPES
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>
#ifdef _WIN32
#include <windows.h>
#define RTLD_NOW 0
#define RTLD_DEFAULT NULL
static void *vkl_dlopen(const char *n, int f) { (void)n; (void)f; return NULL; }
static void *dlsym(void *h, const char *n) { return h ? (void *)GetProcAddress((HMODULE)h, n) : NULL; }
#define dlopen vkl_dlopen
#else
#include <dlfcn.h>
#endif

#define VKL_FNS(X) X(vkCreateInstance) X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceQueueFamilyProperties) \
    X(vkGetPhysicalDeviceMemoryProperties) X(vkCreateDevice) X(vkGetDeviceQueue) X(vkCreateBuffer) \
    X(vkGetBufferMemoryRequirements) X(vkAllocateMemory) X(vkBindBufferMemory) X(vkMapMemory) X(vkCreateCommandPool) \
    X(vkAllocateCommandBuffers) X(vkBeginCommandBuffer) X(vkEndCommandBuffer) X(vkCmdCopyBuffer) X(vkCreateFence) \
    X(vkQueueSubmit) X(vkWaitForFences) X(vkCreateImage) X(vkGetImageMemoryRequirements) X(vkBindImageMemory) \
    X(vkCreateImageView) X(vkCreateRenderPass) X(vkCreateFramebuffer) X(vkCreateShaderModule) \
    X(vkCreatePipelineLayout) X(vkCreateGraphicsPipelines) X(vkCmdBeginRenderPass) X(vkCmdBindPipeline) \
    X(vkCmdDraw) X(vkCmdEndRenderPass) X(vkCmdCopyImageToBuffer)
#define VKL_DECL(f) static PFN_##f f;
VKL_FNS(VKL_DECL)
static PFN_vkGetInstanceProcAddr vkl_gipa;

static int vkload_init(void)
{
    const char *e = getenv("ANDLOAD_GIPA");
    if (e) vkl_gipa = (PFN_vkGetInstanceProcAddr)(uintptr_t)strtoull(e, NULL, 16);
#ifdef _WIN32
    else {
        const char *icd = getenv("ANDLOAD_ICD");
        HMODULE h = LoadLibraryA(icd ? icd : "vulkan-1.dll");
        if (!h) { printf("vkload: LoadLibrary %s: error %lu\n", icd ? icd : "vulkan-1.dll", GetLastError()); return 0; }
        if (icd) {
            int (*neg)(uint32_t *) = (int (*)(uint32_t *))GetProcAddress(h, "vk_icdNegotiateLoaderICDInterfaceVersion");
            uint32_t v = 5;
            if (neg) neg(&v);
            vkl_gipa = (PFN_vkGetInstanceProcAddr)GetProcAddress(h, "vk_icdGetInstanceProcAddr");
        } else vkl_gipa = (PFN_vkGetInstanceProcAddr)GetProcAddress(h, "vkGetInstanceProcAddr");
    }
#else
    else {
        void *h = dlopen("libvulkan.so", RTLD_NOW);
        if (h) vkl_gipa = (PFN_vkGetInstanceProcAddr)dlsym(h, "vkGetInstanceProcAddr");
    }
#endif
    if (!vkl_gipa) { printf("vkload: no vkGetInstanceProcAddr\n"); return 0; }
    vkCreateInstance = (PFN_vkCreateInstance)vkl_gipa(NULL, "vkCreateInstance");
    return vkCreateInstance != NULL;
}
static void vkload_instance(VkInstance inst)
{
#define VKL_LOAD(f) if (!f) f = (PFN_##f)vkl_gipa(inst, #f);
    VKL_FNS(VKL_LOAD)
}
