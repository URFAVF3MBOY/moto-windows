/*
 * vkfill: the smallest Vulkan compute job, to capture with pvrhook.so on Android. One storage buffer (host visible),
 * fill.comp dispatched once (4 invocations), each writes 0xCAFE0000 + index. Prints what came back.
 *   LD_PRELOAD=./pvrhook.so ./vkfill            (fill.spv next to it)
 * VKFILL_ICD=<path to a Vulkan driver .so>: use that driver directly (vk_icdGetInstanceProcAddr, as custom driver
 * loaders do) instead of the system Vulkan loader.
 * SPDX-License-Identifier: MIT
 */
#include <stddef.h>
#ifdef _WIN32
#include <windows.h>
#define RTLD_NOW 0
#define RTLD_LOCAL 0
#define RTLD_DEFAULT NULL
static void *dlopen(const char *n, int f) { (void)f; return strstr(n, ".so") ? LoadLibraryA("vulkan-1.dll") : LoadLibraryA(n); }
static void *dlsym(void *h, const char *n) { return h ? (void *)GetProcAddress((HMODULE)h, n) : NULL; }
static const char *dlerror(void) { return "LoadLibrary failed"; }
#else
#include <dlfcn.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

#define VKFNS(X) X(vkCreateInstance) X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties) X(vkGetPhysicalDeviceQueueFamilyProperties) X(vkCreateDevice) X(vkGetDeviceQueue) X(vkCreateBuffer) X(vkGetBufferMemoryRequirements) X(vkGetPhysicalDeviceMemoryProperties) X(vkAllocateMemory) X(vkBindBufferMemory) X(vkMapMemory) X(vkCreateShaderModule) X(vkCreateDescriptorSetLayout) X(vkCreatePipelineLayout) X(vkCreateComputePipelines) X(vkCreateDescriptorPool) X(vkAllocateDescriptorSets) X(vkUpdateDescriptorSets) X(vkCreateCommandPool) X(vkAllocateCommandBuffers) X(vkBeginCommandBuffer) X(vkCmdBindPipeline) X(vkCmdBindDescriptorSets) X(vkCmdDispatch) X(vkEndCommandBuffer) X(vkCreateFence) X(vkQueueSubmit) X(vkWaitForFences) X(vkResetFences)
#define VKDECL(f) static PFN_##f p_##f;
VKFNS(VKDECL)
#define vkCreateInstance p_vkCreateInstance
#define vkEnumeratePhysicalDevices p_vkEnumeratePhysicalDevices
#define vkGetPhysicalDeviceProperties p_vkGetPhysicalDeviceProperties
#define vkGetPhysicalDeviceQueueFamilyProperties p_vkGetPhysicalDeviceQueueFamilyProperties
#define vkCreateDevice p_vkCreateDevice
#define vkGetDeviceQueue p_vkGetDeviceQueue
#define vkCreateBuffer p_vkCreateBuffer
#define vkGetBufferMemoryRequirements p_vkGetBufferMemoryRequirements
#define vkGetPhysicalDeviceMemoryProperties p_vkGetPhysicalDeviceMemoryProperties
#define vkAllocateMemory p_vkAllocateMemory
#define vkBindBufferMemory p_vkBindBufferMemory
#define vkMapMemory p_vkMapMemory
#define vkCreateShaderModule p_vkCreateShaderModule
#define vkCreateDescriptorSetLayout p_vkCreateDescriptorSetLayout
#define vkCreatePipelineLayout p_vkCreatePipelineLayout
#define vkCreateComputePipelines p_vkCreateComputePipelines
#define vkCreateDescriptorPool p_vkCreateDescriptorPool
#define vkAllocateDescriptorSets p_vkAllocateDescriptorSets
#define vkUpdateDescriptorSets p_vkUpdateDescriptorSets
#define vkCreateCommandPool p_vkCreateCommandPool
#define vkAllocateCommandBuffers p_vkAllocateCommandBuffers
#define vkBeginCommandBuffer p_vkBeginCommandBuffer
#define vkCmdBindPipeline p_vkCmdBindPipeline
#define vkCmdBindDescriptorSets p_vkCmdBindDescriptorSets
#define vkCmdDispatch p_vkCmdDispatch
#define vkEndCommandBuffer p_vkEndCommandBuffer
#define vkCreateFence p_vkCreateFence
#define vkQueueSubmit p_vkQueueSubmit
#define vkWaitForFences p_vkWaitForFences
#define vkResetFences p_vkResetFences

static PFN_vkGetInstanceProcAddr g_gipa;
void *(*vkfill_icd_sym)(const char *name);
static int load_vulkan(void)
{
    if (vkfill_icd_sym) {
        typedef VkResult (*PFN_negotiate)(uint32_t *);
        PFN_negotiate neg = (PFN_negotiate)vkfill_icd_sym("vk_icdNegotiateLoaderICDInterfaceVersion");
        uint32_t v = 5;
        if (neg) printf("driver interface version: %d (asked 5, got %u)\n", neg(&v), v);
        g_gipa = (PFN_vkGetInstanceProcAddr)vkfill_icd_sym("vk_icdGetInstanceProcAddr");
        if (!g_gipa) { printf("no vk_icdGetInstanceProcAddr\n"); return 0; }
        p_vkCreateInstance = (PFN_vkCreateInstance)g_gipa(NULL, "vkCreateInstance");
        return p_vkCreateInstance != NULL;
    }
    const char *icd = getenv("VKFILL_ICD");
    void *h = dlopen(icd ? icd : "libvulkan.so", RTLD_NOW | RTLD_LOCAL);
    if (!h) { printf("dlopen %s: %s\n", icd ? icd : "libvulkan.so", dlerror()); return 0; }
    if (icd) {
        typedef VkResult (*PFN_negotiate)(uint32_t *);
        PFN_negotiate neg = (PFN_negotiate)dlsym(h, "vk_icdNegotiateLoaderICDInterfaceVersion");
        uint32_t v = 5;
        if (neg) printf("driver interface version: %d (asked 5, got %u)\n", neg(&v), v);
        g_gipa = (PFN_vkGetInstanceProcAddr)dlsym(h, "vk_icdGetInstanceProcAddr");
    } else {
        g_gipa = (PFN_vkGetInstanceProcAddr)dlsym(h, "vkGetInstanceProcAddr");
    }
    if (!g_gipa) { printf("no GetInstanceProcAddr in %s\n", icd ? icd : "libvulkan.so"); return 0; }
    p_vkCreateInstance = (PFN_vkCreateInstance)g_gipa(NULL, "vkCreateInstance");
    return p_vkCreateInstance != NULL;
}
static void load_instance_fns(VkInstance inst)
{
#define VKLOAD(f) if (!p_##f) p_##f = (PFN_##f)g_gipa(inst, #f);
    VKFNS(VKLOAD)
}

#define CK(x) do { VkResult r_ = (x); if (r_ != VK_SUCCESS) { printf("%s -> %d\n", #x, r_); return 1; } } while (0)

static uint32_t *read_spv(const char *path, size_t *size)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    *size = (size_t)ftell(f);
    fseek(f, 0, SEEK_SET);
    uint32_t *p = malloc(*size);
    if (fread(p, 1, *size, f) != *size) { free(p); p = NULL; }
    fclose(f);
    return p;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    VkInstance inst;
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "vkfill", 1, NULL, 0, VK_API_VERSION_1_1 };
    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app };
    if (!load_vulkan()) return 1;
    CK(vkCreateInstance(&ici, NULL, &inst));
    load_instance_fns(inst);

    uint32_t n = 0;
    VkPhysicalDevice pd = VK_NULL_HANDLE;
    CK(vkEnumeratePhysicalDevices(inst, &n, NULL));
    printf("physical devices: %u\n", n);
    if (n == 0) return 3;
    n = 1;
    VkResult er = vkEnumeratePhysicalDevices(inst, &n, &pd);
    if (er != VK_SUCCESS && er != VK_INCOMPLETE) { printf("vkEnumeratePhysicalDevices -> %d\n", er); return 1; }
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(pd, &props);
    printf("device: %s (driver %x)\n", props.deviceName, props.driverVersion);

    uint32_t nq = 0, qf = ~0u;
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, NULL);
    VkQueueFamilyProperties qp[16];
    if (nq > 16) nq = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, qp);
    for (uint32_t i = 0; i < nq; i++) if ((qp[i].queueFlags & VK_QUEUE_COMPUTE_BIT) && qf == ~0u) qf = i;
    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, qf, 1, &prio };
    VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, NULL, 0, 1, &qci };
    VkDevice dev;
    CK(vkCreateDevice(pd, &dci, NULL, &dev));
    VkQueue q;
    vkGetDeviceQueue(dev, qf, 0, &q);

    VkBufferCreateInfo bci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, 4096, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT };
    VkBuffer buf;
    CK(vkCreateBuffer(dev, &bci, NULL, &buf));
    VkMemoryRequirements mr;
    vkGetBufferMemoryRequirements(dev, buf, &mr);
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(pd, &mp);
    uint32_t mt = ~0u;
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
        if ((mr.memoryTypeBits & (1u << i)) && (mp.memoryTypes[i].propertyFlags &
            (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) ==
            (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) { mt = i; break; }
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, mr.size, mt };
    VkDeviceMemory mem;
    CK(vkAllocateMemory(dev, &mai, NULL, &mem));
    CK(vkBindBufferMemory(dev, buf, mem, 0));
    uint32_t *out;
    CK(vkMapMemory(dev, mem, 0, 4096, 0, (void **)&out));
    const char *fe = getenv("VKFILL_FILL");
    int fill_idx = fe && !strcmp(fe, "idx");
#define FILL() do { if (fill_idx) for (int k_ = 0; k_ < 1024; k_++) out[k_] = 0xa0000000u + k_; else memset(out, 0x55, 4096); } while (0)
    FILL();

    size_t spvsize;
    uint32_t *spv = read_spv(argc > 1 ? argv[1] : "fill.spv", &spvsize);
    if (!spv) { printf("no fill.spv\n"); return 1; }
    VkShaderModuleCreateInfo smci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, spvsize, spv };
    VkShaderModule sm;
    CK(vkCreateShaderModule(dev, &smci, NULL, &sm));
    VkDescriptorSetLayoutBinding b = { 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT };
    VkDescriptorSetLayoutCreateInfo dslci = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, 1, &b };
    VkDescriptorSetLayout dsl;
    CK(vkCreateDescriptorSetLayout(dev, &dslci, NULL, &dsl));
    VkPipelineLayoutCreateInfo plci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1, &dsl };
    VkPipelineLayout pl;
    CK(vkCreatePipelineLayout(dev, &plci, NULL, &pl));
    VkComputePipelineCreateInfo cpci = { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
    cpci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    cpci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    cpci.stage.module = sm;
    cpci.stage.pName = "main";
    cpci.layout = pl;
    VkPipeline pipe;
    CK(vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &cpci, NULL, &pipe));

    VkDescriptorPoolSize ps = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1 };
    VkDescriptorPoolCreateInfo dpci = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, NULL, 0, 1, 1, &ps };
    VkDescriptorPool dp;
    CK(vkCreateDescriptorPool(dev, &dpci, NULL, &dp));
    VkDescriptorSetAllocateInfo dsai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, dp, 1, &dsl };
    VkDescriptorSet ds;
    CK(vkAllocateDescriptorSets(dev, &dsai, &ds));
    VkDescriptorBufferInfo dbi = { buf, 0, VK_WHOLE_SIZE };
    VkWriteDescriptorSet w = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, ds, 0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &dbi };
    vkUpdateDescriptorSets(dev, 1, &w, 0, NULL);

    VkCommandPoolCreateInfo cpi = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, 0, qf };
    VkCommandPool cp;
    CK(vkCreateCommandPool(dev, &cpi, NULL, &cp));
    VkCommandBufferAllocateInfo cbai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, cp, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1 };
    VkCommandBuffer cb;
    CK(vkAllocateCommandBuffers(dev, &cbai, &cb));
    VkCommandBufferBeginInfo cbbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, 0 };
    CK(vkBeginCommandBuffer(cb, &cbbi));
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &ds, 0, NULL);
    const char *ge = getenv("VKFILL_GROUPS");
    uint32_t groups = ge ? (uint32_t)strtoul(ge, NULL, 0) : 1;
    vkCmdDispatch(cb, groups, 1, 1);
    CK(vkEndCommandBuffer(cb));
    VkFenceCreateInfo fci = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkFence fence;
    CK(vkCreateFence(dev, &fci, NULL, &fence));
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &cb };
    printf("buffer before: %08x %08x %08x %08x\n", out[0], out[1], out[2], out[3]);
    CK(vkQueueSubmit(q, 1, &si, fence));
    CK(vkWaitForFences(dev, 1, &fence, VK_TRUE, 2000000000ull));
    const char *pe = getenv("VKFILL_PRINT");
    int np = pe ? atoi(pe) : 5;
    printf("buffer after: ");
    for (int k = 0; k < np && k < 1024; k++) printf(" %08x", out[k]);
    printf("\n");
    printf("buffer cpu %p\n", (void *)out);
    const char *be = getenv("VKFILL_BATCH");
    void (*set_patch)(const char *) = (void (*)(const char *))dlsym(RTLD_DEFAULT, "pvrhook_set_patch");
    int (*peek)(uint64_t, uint32_t *, int) = (int (*)(uint64_t, uint32_t *, int))dlsym(RTLD_DEFAULT, "pvrhook_peek32");
    FILE *bf = be && set_patch && peek ? fopen(be, "r") : NULL;
    if (be && !bf) printf("batch: no hook or no file %s\n", be);
    char line[4096];
    const char *bs = getenv("VKFILL_BATCH_START");
    int start = bs ? atoi(bs) : 0;
    for (int li = 0; bf && fgets(line, sizeof(line), bf); li++) {
        if (li < start) continue;
        line[strcspn(line, "\r\n")] = 0;
        set_patch(strcmp(line, "-") ? line : "");
        uint32_t f0 = 0, f1 = 0;
        int cl = peek(0x8000000900ull, &f0, 1) | peek(0x8000000908ull, &f1, 1);
        FILL();
        CK(vkResetFences(dev, 1, &fence));
        VkResult sr = vkQueueSubmit(q, 1, &si, fence);
        VkResult wr = sr == VK_SUCCESS ? vkWaitForFences(dev, 1, &fence, VK_TRUE, 2000000000ull) : sr;
        if (wr != VK_SUCCESS) { printf("R %d LOST %d\n", li, wr); return 3; }
        peek(0x8000000900ull, &f0, 0);
        peek(0x8000000908ull, &f1, 0);
        printf("R %d %08x %08x%s ", li, f0, f1, cl ? "?" : "");
        for (int k = 0; k < np && k < 1024; k++) printf(" %08x", out[k]);
        printf("\n");
    }
    if (bf) { fclose(bf); set_patch(""); }
    void (*dump_end)(void) = (void (*)(void))dlsym(RTLD_DEFAULT, "pvrhook_dump_end");
    if (dump_end) dump_end();
    return out[0] == 0xCAFE0000u && out[3] == 0xCAFE0003u ? 0 : 2;
}
