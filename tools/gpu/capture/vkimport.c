/*
 * vkimport: GPU writes into memory another D3DKMT device owns (Windows, pvr_vk.dll). A device of its own here plays
 * the D3D runtime's: it creates an allocation, locks it and makes it resident; pvr_vk_import_kmt hands it to the
 * driver as a dma-buf fd, which a buffer imports (VkImportMemoryFdInfoKHR). A transfer copies a pattern into it, and
 * the allocation's own CPU mapping is checked. The UMD backs shared textures this way.
 * "vkimport host": the way zink does it instead: the allocation's CPU mapping is registered (pvr_vk_host_register) and
 * imported as a host pointer (VK_EXT_external_memory_host, which pvr_vk emulates with the dma-buf import).
 *   set ANDLOAD_ICD=C:\Windows\System32\pvr_vk.dll & vkimport.exe [host]
 * SPDX-License-Identifier: MIT
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "vkload.h"
#include <winternl.h>
#include <d3dkmthk.h>
#include "..\..\..\drivers\MwGpuKmd\MwUapi.h"
#pragma comment(lib, "gdi32.lib")

#define CK(x) do { VkResult r_ = (x); if (r_ != VK_SUCCESS) { printf("%s -> %d\n", #x, r_); return 1; } } while (0)
#define SIZE (256u * 1024u)
typedef int (*PFN_import)(uint32_t, uint32_t, volatile uint64_t *, void *, uint64_t);

static uint32_t *kmt_alloc(D3DKMT_HANDLE *hal, D3DKMT_HANDLE *hpq, volatile uint64_t **pqfence)
{
    D3DKMT_ADAPTERINFO info[16]; D3DKMT_ENUMADAPTERS2 e = { 16, info };
    D3DKMT_HANDLE ad = 0;
    if (D3DKMTEnumAdapters2(&e) < 0) return NULL;
    for (UINT i = 0; i < e.NumAdapters && !ad; i++) {
        D3DKMT_UMDFILENAMEINFO umd = { KMTUMDVERSION_DX11 };
        D3DKMT_QUERYADAPTERINFO q = { info[i].hAdapter, KMTQAITYPE_UMDRIVERNAME, &umd, sizeof(umd) };
        D3DKMTQueryAdapterInfo(&q);
        if (wcsstr(umd.UmdFileName, L"MwGpu")) ad = info[i].hAdapter;
    }
    D3DKMT_CREATEDEVICE d = { 0 }; d.hAdapter = ad;
    if (!ad || D3DKMTCreateDevice(&d) < 0) { printf("no device\n"); return NULL; }
    D3DKMT_CREATEPAGINGQUEUE pq = { 0 }; pq.hDevice = d.hDevice; pq.Priority = D3DDDI_PAGINGQUEUE_PRIORITY_NORMAL;
    if (D3DKMTCreatePagingQueue(&pq) < 0) { printf("no paging queue\n"); return NULL; }
    MW_TEST_ALLOCATION priv = { MW_TEST_ALLOCATION_MAGIC, SIZE };
    D3DDDI_ALLOCATIONINFO2 ai = { 0 }; ai.pPrivateDriverData = &priv; ai.PrivateDriverDataSize = sizeof(priv);
    D3DKMT_CREATEALLOCATION ca = { 0 }; ca.hDevice = d.hDevice; ca.NumAllocations = 1; ca.pAllocationInfo2 = &ai;
    if (D3DKMTCreateAllocation(&ca) < 0) { printf("CreateAllocation failed\n"); return NULL; }
    D3DKMT_LOCK2 lk = { 0 }; lk.hDevice = d.hDevice; lk.hAllocation = ai.hAllocation;
    if (D3DKMTLock2(&lk) < 0) { printf("Lock2 failed\n"); return NULL; }
    UINT prio = D3DDDI_ALLOCATIONPRIORITY_NORMAL;
    D3DDDI_MAKERESIDENT r = { 0 }; r.hPagingQueue = pq.hPagingQueue; r.NumAllocations = 1; r.AllocationList = &ai.hAllocation; r.PriorityList = &prio;
    if (D3DKMTMakeResident(&r) < 0) { printf("MakeResident failed\n"); return NULL; }
    volatile UINT64 *f = (volatile UINT64 *)pq.FenceValueCPUVirtualAddress;
    for (int ms = 0; ms < 2000 && r.PagingFenceValue && *f < r.PagingFenceValue; ms++) Sleep(1);
    *hal = ai.hAllocation; *hpq = pq.hPagingQueue; *pqfence = (volatile uint64_t *)f;
    printf("allocation %x (paging queue %x) at %p\n", ai.hAllocation, pq.hPagingQueue, lk.pData);
    return lk.pData;
}

int main(int argc, char **argv)
{
    int host = argc > 1 && !strcmp(argv[1], "host");
    if (!vkload_init()) return 1;
    const char *icd = getenv("ANDLOAD_ICD");
    HMODULE icdm = GetModuleHandleA(icd ? strrchr(icd, '\\') + 1 : "pvr_vk.dll");
    PFN_import import = (PFN_import)GetProcAddress(icdm, host ? "pvr_vk_host_register" : "pvr_vk_import_kmt");
    if (!import) { printf("pvr_vk.dll has no %s\n", host ? "pvr_vk_host_register" : "pvr_vk_import_kmt"); return 1; }
    VkInstance inst;
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "vkimport", 1, NULL, 0, VK_API_VERSION_1_1 };
    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app };
    CK(vkCreateInstance(&ici, NULL, &inst));
    vkload_instance(inst);
    uint32_t n = 1;
    VkPhysicalDevice pd;
    VkResult r = vkEnumeratePhysicalDevices(inst, &n, &pd);
    if (r != VK_SUCCESS && r != VK_INCOMPLETE) return 1;
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(pd, &mp);
    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, 0, 1, &prio };
    const char *ext[] = { "VK_KHR_external_memory_fd", "VK_EXT_external_memory_dma_buf" }, *hext[] = { "VK_EXT_external_memory_host" };
    VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, NULL, 0, 1, &qci, 0, NULL, host ? 1 : 2, host ? hext : ext };
    VkDevice dev;
    CK(vkCreateDevice(pd, &dci, NULL, &dev));
    VkQueue q;
    vkGetDeviceQueue(dev, 0, 0, &q);
    PFN_vkGetDeviceProcAddr gdpa = (PFN_vkGetDeviceProcAddr)vkl_gipa(inst, "vkGetDeviceProcAddr");
    vkCreateBuffer = (PFN_vkCreateBuffer)gdpa(dev, "vkCreateBuffer");
    vkAllocateMemory = (PFN_vkAllocateMemory)gdpa(dev, "vkAllocateMemory");

    VkBufferCreateInfo bci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, SIZE, VK_BUFFER_USAGE_TRANSFER_SRC_BIT };
    VkBuffer src, dst;
    CK(vkCreateBuffer(dev, &bci, NULL, &src));
    VkMemoryRequirements mr;
    vkGetBufferMemoryRequirements(dev, src, &mr);
    uint32_t mt = ~0u;
    for (uint32_t i = 0; i < mp.memoryTypeCount && mt == ~0u; i++)
        if ((mr.memoryTypeBits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) mt = i;
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, mr.size, mt };
    VkDeviceMemory smem;
    CK(vkAllocateMemory(dev, &mai, NULL, &smem));
    CK(vkBindBufferMemory(dev, src, smem, 0));
    uint32_t *s;
    CK(vkMapMemory(dev, smem, 0, SIZE, 0, (void **)&s));
    for (uint32_t i = 0; i < SIZE / 4; i++) s[i] = 0xC0DE0000u ^ i;

    D3DKMT_HANDLE hal, hpq;
    volatile uint64_t *pqf;
    uint32_t *d = kmt_alloc(&hal, &hpq, &pqf);
    if (!d) return 1;
    memset(d, 0x55, SIZE);
    int fd = import(hal, hpq, pqf, d, SIZE);
    printf("%s %d\n", host ? "registered" : "import fd", fd);
    if (fd < 0) return 1;
    VkExternalMemoryBufferCreateInfo ebci = { VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, NULL,
                                              host ? VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT :
                                                     VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT };
    bci.pNext = &ebci; bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    CK(vkCreateBuffer(dev, &bci, NULL, &dst));
    vkGetBufferMemoryRequirements(dev, dst, &mr);
    printf("imported buffer needs %llu bytes, memory types %x\n", (unsigned long long)mr.size, mr.memoryTypeBits);
    VkImportMemoryFdInfoKHR imp = { VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR, NULL, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, fd };
    VkImportMemoryHostPointerInfoEXT hp = { VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT, NULL,
                                            VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, d };
    if (host) {
        PFN_vkGetMemoryHostPointerPropertiesEXT hpp = (PFN_vkGetMemoryHostPointerPropertiesEXT)
            gdpa(dev, "vkGetMemoryHostPointerPropertiesEXT");
        VkMemoryHostPointerPropertiesEXT hpr = { VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT };
        CK(hpp ? hpp(dev, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, d, &hpr) : VK_ERROR_EXTENSION_NOT_PRESENT);
        printf("host pointer memory types %x\n", hpr.memoryTypeBits);
        mr.memoryTypeBits &= hpr.memoryTypeBits;
    }
    for (mt = 0; mt < 32 && !(mr.memoryTypeBits & (1u << mt)); mt++) {}
    VkMemoryAllocateInfo dmai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, host ? (void *)&hp : (void *)&imp, mr.size, mt };
    VkDeviceMemory dmem;
    CK(vkAllocateMemory(dev, &dmai, NULL, &dmem));
    CK(vkBindBufferMemory(dev, dst, dmem, 0));
    printf("imported\n");

    VkCommandPoolCreateInfo cpi = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, 0, 0 };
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
    printf("allocation after: %08x %08x ... %08x; %u of %u words wrong\n", d[0], d[1], d[SIZE / 4 - 1], bad, SIZE / 4);
    return bad ? 2 : 0;
}
