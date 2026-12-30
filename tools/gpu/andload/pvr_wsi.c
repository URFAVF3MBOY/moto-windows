#include <windows.h>
#define COBJMACROS
#include <d3d11.h>
#include <dxgi1_3.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define VK_USE_PLATFORM_WIN32_KHR
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include "elfload.h"
#include "srvemu.h"
#include "turn_shaders.h"
#pragma comment(lib, "advapi32.lib")

typedef PFN_vkVoidFunction (*PFN_gipa_t)(VkInstance, const char *);
static PFN_gipa_t g_vgipa;
static PFN_vkGetDeviceProcAddr g_vgdpa;

#define DF(f) static PFN_##f d_##f;
#define DEV_FNS(X) X(vkGetDeviceQueue) X(vkCreateImage) X(vkDestroyImage) X(vkGetImageMemoryRequirements) \
    X(vkAllocateMemory) X(vkFreeMemory) X(vkBindImageMemory) X(vkCreateBuffer) X(vkDestroyBuffer) \
    X(vkGetBufferMemoryRequirements) X(vkBindBufferMemory) X(vkMapMemory) X(vkCreateCommandPool) \
    X(vkDestroyCommandPool) X(vkAllocateCommandBuffers) X(vkBeginCommandBuffer) X(vkEndCommandBuffer) \
    X(vkCmdPipelineBarrier) X(vkCmdCopyImageToBuffer) X(vkQueueSubmit) X(vkCreateFence) X(vkDestroyFence) \
    X(vkWaitForFences) X(vkResetFences) X(vkResetCommandBuffer) X(vkQueueWaitIdle) X(vkGetImageSubresourceLayout) \
    X(vkCreateImageView) X(vkDestroyImageView) X(vkCreateSampler) X(vkDestroySampler) X(vkCreateRenderPass) X(vkDestroyRenderPass) \
    X(vkCreateFramebuffer) X(vkDestroyFramebuffer) X(vkCreateShaderModule) X(vkDestroyShaderModule) X(vkCreateDescriptorSetLayout) \
    X(vkDestroyDescriptorSetLayout) X(vkCreatePipelineLayout) X(vkDestroyPipelineLayout) X(vkCreateGraphicsPipelines) X(vkDestroyPipeline) \
    X(vkCreateDescriptorPool) X(vkDestroyDescriptorPool) X(vkAllocateDescriptorSets) X(vkUpdateDescriptorSets) \
    X(vkCmdBeginRenderPass) X(vkCmdEndRenderPass) X(vkCmdBindPipeline) X(vkCmdBindDescriptorSets) X(vkCmdDraw)

#define QLOCKS 16
static SRWLOCK g_qlock[QLOCKS];
static SRWLOCK *q_of(VkQueue q) { uintptr_t h = (uintptr_t)q; return &g_qlock[(h >> 4 ^ h >> 9 ^ h >> 14) % QLOCKS]; }
static void q_enter(VkQueue q) { AcquireSRWLockExclusive(q_of(q)); }
static void q_leave(VkQueue q) { ReleaseSRWLockExclusive(q_of(q)); }
DEV_FNS(DF)
static PFN_vkGetPhysicalDeviceMemoryProperties i_vkGetPhysicalDeviceMemoryProperties;
static PFN_vkGetPhysicalDeviceQueueFamilyProperties i_vkGetPhysicalDeviceQueueFamilyProperties;
static PFN_vkCreateInstance v_vkCreateInstance;
static PFN_vkCreateDevice v_vkCreateDevice;
static PFN_vkEnumerateInstanceExtensionProperties v_vkEnumerateInstanceExtensionProperties;
static PFN_vkEnumerateDeviceExtensionProperties v_vkEnumerateDeviceExtensionProperties;

typedef struct { HWND hwnd; } wsi_surface;
#define MAXIMG 5
typedef struct {
    VkDevice dev;
    HWND hwnd;
    VkFormat format;
    uint32_t w, h, count, next;
    VkImage img[MAXIMG];
    VkDeviceMemory imgmem[MAXIMG];
    VkBuffer buf;
    VkDeviceMemory bufmem;
    void *bufcpu;
    VkQueue queue;
    VkCommandPool pool;
    VkCommandBuffer cb;
    VkFence fence;
    ID3D11Device *dx;
    ID3D11DeviceContext *dc;
    IDXGISwapChain1 *dsc;
    VkFence done[MAXIMG];
    HANDLE thread, work, moved;
    volatile LONG queued, shown, quit, bad;
    LONG acquired;
    UINT interval;
    struct wsi_turn *turn;
} wsi_swapchain;

static const char *g_inst_ext[] = { VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_WIN32_SURFACE_EXTENSION_NAME };
static int is_ours(const char *n, const char **list, int count)
{
    for (int i = 0; i < count; i++) if (!strcmp(n, list[i])) return 1;
    return 0;
}

static VkResult add_ext(VkExtensionProperties *out, uint32_t *count, const VkExtensionProperties *base, uint32_t nbase,
                        const char **ours, int nours)
{
    uint32_t total = nbase + (uint32_t)nours;
    if (!out) { *count = total; return VK_SUCCESS; }
    uint32_t n = 0;
    for (uint32_t i = 0; i < nbase && n < *count; i++) out[n++] = base[i];
    for (int i = 0; i < nours && n < *count; i++) { memset(&out[n], 0, sizeof(out[n])); strcpy(out[n].extensionName, ours[i]); out[n].specVersion = 1; n++; }
    VkResult r = n < total ? VK_INCOMPLETE : VK_SUCCESS;
    *count = n;
    return r;
}

static VKAPI_ATTR VkResult VKAPI_CALL w_EnumerateInstanceExtensionProperties(const char *layer, uint32_t *count, VkExtensionProperties *p)
{
    uint32_t n = 0;
    v_vkEnumerateInstanceExtensionProperties(layer, &n, NULL);
    VkExtensionProperties *b = calloc(n ? n : 1, sizeof(*b));
    v_vkEnumerateInstanceExtensionProperties(layer, &n, b);
    VkResult r = add_ext(p, count, b, n, g_inst_ext, 2);
    free(b);
    return r;
}

static int push_mode(void);
static VKAPI_ATTR VkResult VKAPI_CALL w_EnumerateDeviceExtensionProperties(VkPhysicalDevice pd, const char *layer, uint32_t *count, VkExtensionProperties *p)
{
    static const char *dev_ext[] = { VK_KHR_SWAPCHAIN_EXTENSION_NAME, VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME };
    uint32_t n = 0;
    v_vkEnumerateDeviceExtensionProperties(pd, layer, &n, NULL);
    VkExtensionProperties *b = calloc(n ? n : 1, sizeof(*b));
    v_vkEnumerateDeviceExtensionProperties(pd, layer, &n, b);
    if (push_mode() == 2)
        for (uint32_t i = 0; i < n; i++) if (!strcmp(b[i].extensionName, "VK_KHR_push_descriptor")) { b[i] = b[--n]; break; }
    VkResult r = add_ext(p, count, b, n, dev_ext, 2);
    static int logged;
    if (!logged && p) {
        logged = 1;
        fprintf(stderr, "pvr_vk: device extensions offered (%u):", n + 1);
        for (uint32_t i = 0; i < n; i++) fprintf(stderr, " %s", b[i].extensionName);
        fprintf(stderr, " VK_KHR_swapchain VK_EXT_external_memory_host\n");
    }
    free(b);
    return r;
}

static VKAPI_ATTR VkResult VKAPI_CALL w_CreateInstance(const VkInstanceCreateInfo *ci, const VkAllocationCallbacks *a, VkInstance *inst)
{
#ifdef _M_ARM64EC
    a = NULL;
#endif
    VkInstanceCreateInfo c = *ci;
    fprintf(stderr, "pvr_vk: vkCreateInstance app \"%s\" api %u.%u, extensions:",
            ci->pApplicationInfo && ci->pApplicationInfo->pApplicationName ? ci->pApplicationInfo->pApplicationName : "",
            ci->pApplicationInfo ? VK_API_VERSION_MAJOR(ci->pApplicationInfo->apiVersion) : 0,
            ci->pApplicationInfo ? VK_API_VERSION_MINOR(ci->pApplicationInfo->apiVersion) : 0);
    for (uint32_t i = 0; i < ci->enabledExtensionCount; i++) fprintf(stderr, " %s", ci->ppEnabledExtensionNames[i]);
    fprintf(stderr, "\n");
    const char *keep[64];
    uint32_t n = 0;
    for (uint32_t i = 0; i < ci->enabledExtensionCount && n < 64; i++)
        if (!is_ours(ci->ppEnabledExtensionNames[i], g_inst_ext, 2)) keep[n++] = ci->ppEnabledExtensionNames[i];
    c.enabledExtensionCount = n;
    c.ppEnabledExtensionNames = keep;
    VkResult r = v_vkCreateInstance(&c, a, inst);
    fprintf(stderr, "pvr_vk: vkCreateInstance -> %d\n", r);
    return r;
}

static struct { VkDevice dev; int users; } g_one;
static SRWLOCK g_onelock = SRWLOCK_INIT;
static PFN_vkDestroyDevice v_vkDestroyDevice;
static PFN_vkDestroyInstance v_vkDestroyInstance;
static VKAPI_ATTR void VKAPI_CALL w_DestroyDevice(VkDevice dev, const VkAllocationCallbacks *a)
{
#ifdef _M_ARM64EC
    a = NULL;
#endif
    if (!dev) return;
    AcquireSRWLockExclusive(&g_onelock);
    const int last = dev != g_one.dev || --g_one.users == 0;
    if (last && dev == g_one.dev) g_one.dev = VK_NULL_HANDLE;
    if (last) v_vkDestroyDevice(dev, a);
    ReleaseSRWLockExclusive(&g_onelock);
}
static VKAPI_ATTR void VKAPI_CALL w_DestroyInstance(VkInstance inst, const VkAllocationCallbacks *a)
{
#ifdef _M_ARM64EC
    a = NULL;
#endif
    AcquireSRWLockExclusive(&g_onelock);
    const int used = g_one.users;
    ReleaseSRWLockExclusive(&g_onelock);
    if (!used && inst) v_vkDestroyInstance(inst, a);
}

static VKAPI_ATTR VkResult VKAPI_CALL w_CreateDevice(VkPhysicalDevice pd, const VkDeviceCreateInfo *ci, const VkAllocationCallbacks *a, VkDevice *dev)
{
#ifdef _M_ARM64EC
    a = NULL;
#endif
    VkDeviceCreateInfo c = *ci;
    AcquireSRWLockExclusive(&g_onelock);
    if (g_one.dev) {
        *dev = g_one.dev;
        g_one.users++;
        fprintf(stderr, "pvr_vk: vkCreateDevice: the process's device again, user %d\n", g_one.users);
        ReleaseSRWLockExclusive(&g_onelock);
        return VK_SUCCESS;
    }
    fprintf(stderr, "pvr_vk: vkCreateDevice extensions:");
    for (uint32_t i = 0; i < ci->enabledExtensionCount; i++) fprintf(stderr, " %s", ci->ppEnabledExtensionNames[i]);
    fprintf(stderr, "\n");
    uint32_t n = 0, m = 0;
    v_vkEnumerateDeviceExtensionProperties(pd, NULL, &m, NULL);
    VkExtensionProperties *all = calloc(m ? m : 1, sizeof(*all));
    const char **keep = calloc(m ? m : 1, sizeof(*keep));
    if (!all || !keep) { free(all); free((void *)keep); ReleaseSRWLockExclusive(&g_onelock); return VK_ERROR_OUT_OF_HOST_MEMORY; }
    v_vkEnumerateDeviceExtensionProperties(pd, NULL, &m, all);
    for (uint32_t i = 0; i < m; i++)
        if (strcmp(all[i].extensionName, "VK_EXT_buffer_device_address")) keep[n++] = all[i].extensionName;
    c.enabledExtensionCount = n;
    c.ppEnabledExtensionNames = keep;
    VkResult r = v_vkCreateDevice(pd, &c, a, dev);
    fprintf(stderr, "pvr_vk: vkCreateDevice with all %u extensions -> %d\n", n, r);
    free(all);
    free((void *)keep);
    if (r == VK_SUCCESS) {
        if (!v_vkDestroyDevice) v_vkDestroyDevice = (PFN_vkDestroyDevice)g_vgdpa(*dev, "vkDestroyDevice");
        g_one.dev = *dev; g_one.users = 1;
    }
    ReleaseSRWLockExclusive(&g_onelock);
    if (r == VK_SUCCESS && !d_vkGetDeviceQueue) {
#define DL(f) d_##f = (PFN_##f)g_vgdpa(*dev, #f);
        DEV_FNS(DL)
    }
    return r;
}

static VKAPI_ATTR VkResult VKAPI_CALL w_CreateWin32SurfaceKHR(VkInstance inst, const VkWin32SurfaceCreateInfoKHR *ci, const VkAllocationCallbacks *a, VkSurfaceKHR *s)
{
    (void)inst; (void)a;
    wsi_surface *w = calloc(1, sizeof(*w));
    w->hwnd = ci->hwnd;
    *s = (VkSurfaceKHR)(uintptr_t)w;
    return VK_SUCCESS;
}
static VKAPI_ATTR void VKAPI_CALL w_DestroySurfaceKHR(VkInstance inst, VkSurfaceKHR s, const VkAllocationCallbacks *a)
{
    (void)inst; (void)a;
    free((void *)(uintptr_t)s);
}
static VKAPI_ATTR VkResult VKAPI_CALL w_GetPhysicalDeviceSurfaceSupportKHR(VkPhysicalDevice pd, uint32_t qf, VkSurfaceKHR s, VkBool32 *ok)
{
    (void)pd; (void)s;
    *ok = qf == 0;
    return VK_SUCCESS;
}
static VKAPI_ATTR VkBool32 VKAPI_CALL w_GetPhysicalDeviceWin32PresentationSupportKHR(VkPhysicalDevice pd, uint32_t qf) { (void)pd; return qf == 0; }
static void client_size(HWND h, uint32_t *w, uint32_t *ht)
{
    RECT r = { 0 };
    GetClientRect(h, &r);
    *w = r.right > r.left ? (uint32_t)(r.right - r.left) : 1;
    *ht = r.bottom > r.top ? (uint32_t)(r.bottom - r.top) : 1;
}
static VKAPI_ATTR VkResult VKAPI_CALL w_GetPhysicalDeviceSurfaceCapabilitiesKHR(VkPhysicalDevice pd, VkSurfaceKHR s, VkSurfaceCapabilitiesKHR *c)
{
    (void)pd;
    wsi_surface *w = (wsi_surface *)(uintptr_t)s;
    memset(c, 0, sizeof(*c));
    c->minImageCount = 2;
    c->maxImageCount = MAXIMG;
    client_size(w->hwnd, &c->currentExtent.width, &c->currentExtent.height);
    c->minImageExtent = (VkExtent2D){ 1, 1 };
    c->maxImageExtent = (VkExtent2D){ 4096, 4096 };
    c->maxImageArrayLayers = 1;
    c->supportedTransforms = c->currentTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    c->supportedCompositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    c->supportedUsageFlags = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                             VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                             VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT;
    return VK_SUCCESS;
}
static VKAPI_ATTR VkResult VKAPI_CALL w_GetPhysicalDeviceSurfaceFormatsKHR(VkPhysicalDevice pd, VkSurfaceKHR s, uint32_t *n, VkSurfaceFormatKHR *f)
{
    (void)pd; (void)s;
    static const VkSurfaceFormatKHR fm[] = { { VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR },
                                             { VK_FORMAT_B8G8R8A8_SRGB, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR },
                                             { VK_FORMAT_R8G8B8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR } };
    if (!f) { *n = 3; return VK_SUCCESS; }
    uint32_t k = *n < 3 ? *n : 3;
    memcpy(f, fm, k * sizeof(*f));
    *n = k;
    return k < 3 ? VK_INCOMPLETE : VK_SUCCESS;
}
static VKAPI_ATTR VkResult VKAPI_CALL w_GetPhysicalDeviceSurfacePresentModesKHR(VkPhysicalDevice pd, VkSurfaceKHR s, uint32_t *n, VkPresentModeKHR *m)
{
    (void)pd; (void)s;
    static const VkPresentModeKHR pm[] = { VK_PRESENT_MODE_FIFO_KHR, VK_PRESENT_MODE_IMMEDIATE_KHR };
    if (!m) { *n = 2; return VK_SUCCESS; }
    uint32_t k = *n < 2 ? *n : 2;
    memcpy(m, pm, k * sizeof(*m));
    *n = k;
    return k < 2 ? VK_INCOMPLETE : VK_SUCCESS;
}

static VkPhysicalDevice g_pd;
static int mem_type(uint32_t bits, VkMemoryPropertyFlags want)
{
    VkPhysicalDeviceMemoryProperties mp;
    i_vkGetPhysicalDeviceMemoryProperties(g_pd, &mp);
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
        if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want) return (int)i;
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++) if (bits & (1u << i)) return (int)i;
    return -1;
}

typedef struct { unsigned char *cpu; uint64_t size; uint32_t alloc, pq; volatile uint64_t *fence; } host_reg;
#define MAXHOSTREG 256
static host_reg g_hreg[MAXHOSTREG];
static SRWLOCK g_hlock = SRWLOCK_INIT;

static void pl(const char *f, ...);
typedef struct { DWORD tid; uint64_t size; int n; host_reg r[MAXIMG]; } dx_capture;
static dx_capture *g_cap;
static SRWLOCK g_dxlock = SRWLOCK_INIT;
#define MAXDXSC 16
static wsi_swapchain *g_dxsc[MAXDXSC];

static DWORD WINAPI dx_thread(void *p)
{
    wsi_swapchain *sc = p;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    for (;;) {
        while (sc->shown == sc->queued) {
            if (sc->quit) return 0;
            WaitForSingleObject(sc->work, INFINITE);
        }
        VkResult r = d_vkWaitForFences(sc->dev, 1, &sc->done[sc->shown % MAXIMG], VK_TRUE, 2000000000ull);
        pl("drawn");
        HRESULT hr = r == VK_SUCCESS && !sc->bad ? IDXGISwapChain1_Present(sc->dsc, sc->interval, 0) : S_OK;
        pl("shown");
        if (r != VK_SUCCESS || FAILED(hr)) {
            if (!InterlockedExchange(&sc->bad, 1)) fprintf(stderr, "pvr_vk: swapchain stopped: fence %d, present %08lx\n", r, (unsigned long)hr);
        } else if (hr == DXGI_STATUS_OCCLUDED) {
            Sleep(8);
        }
        InterlockedIncrement(&sc->shown);
        SetEvent(sc->moved);
    }
}

static void dx_close(wsi_swapchain *sc)
{
    if (sc->thread) {
        InterlockedExchange(&sc->quit, 1);
        SetEvent(sc->work);
        WaitForSingleObject(sc->thread, 5000);
        CloseHandle(sc->thread);
        sc->thread = NULL;
        q_enter(sc->queue);
        d_vkQueueWaitIdle(sc->queue);
        q_leave(sc->queue);
    }
    InterlockedExchange(&sc->bad, 1);
    if (sc->dsc) { IDXGISwapChain1_Release(sc->dsc); sc->dsc = NULL; }
    if (sc->dc) { ID3D11DeviceContext_ClearState(sc->dc); ID3D11DeviceContext_Flush(sc->dc); ID3D11DeviceContext_Release(sc->dc); sc->dc = NULL; }
    if (sc->dx) { ID3D11Device_Release(sc->dx); sc->dx = NULL; }
    for (int i = 0; i < MAXDXSC; i++) if (g_dxsc[i] == sc) g_dxsc[i] = NULL;
}

static int dx_image(wsi_swapchain *sc, uint32_t w, uint32_t h, VkImageUsageFlags usage, const host_reg *r, uint32_t pitch, VkImage *img, VkDeviceMemory *mem)
{
    VkExternalMemoryImageCreateInfo ei = { VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO, NULL, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT };
    VkImageCreateInfo ic = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, &ei };
    ic.imageType = VK_IMAGE_TYPE_2D;
    ic.format = sc->format;
    ic.extent = (VkExtent3D){ w, h, 1 };
    ic.mipLevels = 1; ic.arrayLayers = (w & 1) ? 2 : 1;
    ic.samples = VK_SAMPLE_COUNT_1_BIT;
    ic.tiling = VK_IMAGE_TILING_LINEAR;
    ic.usage = usage;
    ic.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkResult v = d_vkCreateImage(sc->dev, &ic, NULL, img);
    if (v) { *img = VK_NULL_HANDLE; fprintf(stderr, "pvr_vk: linear swapchain image, usage %x: %d\n", (unsigned)ic.usage, v); return 0; }
    VkImageSubresource sr = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0 };
    VkSubresourceLayout l = { 0 };
    d_vkGetImageSubresourceLayout(sc->dev, *img, &sr, &l);
    VkMemoryRequirements mr;
    d_vkGetImageMemoryRequirements(sc->dev, *img, &mr);
    if (l.rowPitch != pitch || l.offset || (!(w & 1) && mr.size > r->size)) {
        fprintf(stderr, "pvr_vk: swapchain image pitch %llu offset %llu size %llu, buffer %u and %llu\n", (unsigned long long)l.rowPitch,
                (unsigned long long)l.offset, (unsigned long long)mr.size, pitch, (unsigned long long)r->size);
        return 0;
    }
    uint64_t need = mr.size > r->size ? mr.size : r->size;
    int fd = srvemu_import_fd(r->alloc, r->pq, r->fence, r->cpu, r->size, need);
    if (fd < 0) return 0;
    VkImportMemoryFdInfoKHR fi = { VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR, NULL, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, fd };
    VkMemoryAllocateInfo ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &fi, need,
        (uint32_t)mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) };
    v = d_vkAllocateMemory(sc->dev, &ai, NULL, mem);
    if (v) { *mem = VK_NULL_HANDLE; srvemu_close(fd); }
    else v = d_vkBindImageMemory(sc->dev, *img, *mem, 0);
    if (v) fprintf(stderr, "pvr_vk: swapchain buffer import: %d\n", v);
    return v == VK_SUCCESS;
}

struct wsi_turn {
    uint32_t w, h;
    VkImage buf[MAXIMG]; VkDeviceMemory bufmem[MAXIMG]; VkImageView bufview[MAXIMG]; VkFramebuffer fb[MAXIMG];
    VkImageView view[MAXIMG]; VkDescriptorSet set[MAXIMG];
    VkSampler smp; VkRenderPass rp; VkDescriptorSetLayout sl; VkPipelineLayout layout; VkPipeline pipe; VkDescriptorPool sets;
    VkCommandPool pool; VkCommandBuffer cb[MAXIMG];
};

static int turn_fits(wsi_swapchain *sc)
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("MW_TURN");
        DWORD v = 0, n = sizeof(v);
        if (RegGetValueA(HKEY_LOCAL_MACHINE, "SYSTEM\\CurrentControlSet\\Services\\gpu", "DirectFlip", RRF_RT_REG_DWORD, NULL, &v, &n)) v = 0;
        on = e ? atoi(e) : v != 0;
    }
    if (!on || (sc->w & 1) || (sc->h & 1)) return 0;
    MONITORINFOEXA mi = { { sizeof(mi) } };
    DEVMODEA dm = { 0 };
    dm.dmSize = sizeof(dm);
    RECT r = { 0 };
    POINT p = { 0, 0 };
    if (!GetMonitorInfoA(MonitorFromWindow(sc->hwnd, MONITOR_DEFAULTTONEAREST), (MONITORINFO *)&mi) ||
        !EnumDisplaySettingsExA(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm, 0) || !GetClientRect(sc->hwnd, &r) || !ClientToScreen(sc->hwnd, &p)) return 0;
    const int fits = (dm.dmDisplayOrientation == DMDO_90 || dm.dmDisplayOrientation == DMDO_270) && dm.dmPelsWidth == sc->w && dm.dmPelsHeight == sc->h && p.x == mi.rcMonitor.left &&
                     p.y == mi.rcMonitor.top && r.right == mi.rcMonitor.right - mi.rcMonitor.left && r.bottom == mi.rcMonitor.bottom - mi.rcMonitor.top;
    fprintf(stderr, "pvr_vk: swapchain %ux%u, screen %lux%lu way round %lu, window at %ld,%ld %ldx%ld: %s\n", sc->w, sc->h, dm.dmPelsWidth, dm.dmPelsHeight,
            dm.dmDisplayOrientation, p.x, p.y, r.right, r.bottom, fits ? "turned here" : "as it is");
    fflush(stderr);
    return fits;
}

static void turn_close(wsi_swapchain *sc)
{
    struct wsi_turn *t = sc->turn;
    if (!t) return;
    VkDevice d = sc->dev;
    for (int i = 0; i < MAXIMG; i++) {
        if (t->fb[i]) d_vkDestroyFramebuffer(d, t->fb[i], NULL);
        if (t->bufview[i]) d_vkDestroyImageView(d, t->bufview[i], NULL);
        if (t->view[i]) d_vkDestroyImageView(d, t->view[i], NULL);
        if (t->buf[i]) d_vkDestroyImage(d, t->buf[i], NULL);
        if (t->bufmem[i]) d_vkFreeMemory(d, t->bufmem[i], NULL);
    }
    if (t->pipe) d_vkDestroyPipeline(d, t->pipe, NULL);
    if (t->layout) d_vkDestroyPipelineLayout(d, t->layout, NULL);
    if (t->sets) d_vkDestroyDescriptorPool(d, t->sets, NULL);
    if (t->sl) d_vkDestroyDescriptorSetLayout(d, t->sl, NULL);
    if (t->rp) d_vkDestroyRenderPass(d, t->rp, NULL);
    if (t->smp) d_vkDestroySampler(d, t->smp, NULL);
    if (t->pool) d_vkDestroyCommandPool(d, t->pool, NULL);
    free(t);
    sc->turn = NULL;
}

static VkImageView turn_view(wsi_swapchain *sc, VkImage img)
{
    VkImageView v = VK_NULL_HANDLE;
    VkImageViewCreateInfo vc = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, img, VK_IMAGE_VIEW_TYPE_2D, sc->format, { 0 }, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    return d_vkCreateImageView(sc->dev, &vc, NULL, &v) ? VK_NULL_HANDLE : v;
}

static int turn_open(wsi_swapchain *sc, const VkSwapchainCreateInfoKHR *ci)
{
    struct wsi_turn *t = sc->turn;
    VkDevice d = sc->dev;
    sc->count = ci->minImageCount < 3 ? 3 : ci->minImageCount > MAXIMG ? MAXIMG : ci->minImageCount;
    VkSamplerCreateInfo sc1 = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    sc1.addressModeU = sc1.addressModeV = sc1.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (d_vkCreateSampler(d, &sc1, NULL, &t->smp)) return 0;
    VkAttachmentDescription at = { 0, sc->format, VK_SAMPLE_COUNT_1_BIT, VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_STORE,
        VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL };
    VkAttachmentReference ar = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkSubpassDescription sp = { 0 };
    sp.colorAttachmentCount = 1; sp.pColorAttachments = &ar;
    VkRenderPassCreateInfo rc = { VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, NULL, 0, 1, &at, 1, &sp };
    if (d_vkCreateRenderPass(d, &rc, NULL, &t->rp)) return 0;
    VkDescriptorSetLayoutBinding lb = { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, &t->smp };
    VkDescriptorSetLayoutCreateInfo lc = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, 1, &lb };
    if (d_vkCreateDescriptorSetLayout(d, &lc, NULL, &t->sl)) return 0;
    VkPipelineLayoutCreateInfo pl1 = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1, &t->sl };
    if (d_vkCreatePipelineLayout(d, &pl1, NULL, &t->layout)) return 0;
    VkShaderModuleCreateInfo vm = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof(turn_vs), turn_vs };
    VkShaderModuleCreateInfo pm = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof(turn_ps), turn_ps };
    VkShaderModule m[2] = { VK_NULL_HANDLE, VK_NULL_HANDLE };
    VkResult r = d_vkCreateShaderModule(d, &vm, NULL, &m[0]);
    if (!r) r = d_vkCreateShaderModule(d, &pm, NULL, &m[1]);
    if (!r) {
        VkPipelineShaderStageCreateInfo st[2] = { { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_VERTEX_BIT, m[0], "main" },
                                                  { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_FRAGMENT_BIT, m[1], "main" } };
        VkPipelineVertexInputStateCreateInfo vi = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
        VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
        VkViewport vp = { 0, 0, (float)t->w, (float)t->h, 0, 1 };
        VkRect2D cut = { { 0, 0 }, { t->w, t->h } };
        VkPipelineViewportStateCreateInfo vs = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, NULL, 0, 1, &vp, 1, &cut };
        VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
        rs.lineWidth = 1;
        VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, NULL, 0, VK_SAMPLE_COUNT_1_BIT };
        VkPipelineColorBlendAttachmentState ba = { 0 };
        ba.colorWriteMask = 15;
        VkPipelineColorBlendStateCreateInfo bs = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, NULL, 0, 0, 0, 1, &ba };
        VkGraphicsPipelineCreateInfo gp = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, NULL, 0, 2, st, &vi, &ia, NULL, &vs, &rs, &ms, NULL, &bs, NULL, t->layout, t->rp };
        r = d_vkCreateGraphicsPipelines(d, VK_NULL_HANDLE, 1, &gp, NULL, &t->pipe);
    }
    for (int i = 0; i < 2; i++) if (m[i]) d_vkDestroyShaderModule(d, m[i], NULL);
    if (r) { t->pipe = VK_NULL_HANDLE; return 0; }
    VkDescriptorPoolSize ps = { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, MAXIMG };
    VkDescriptorPoolCreateInfo dp = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, NULL, 0, MAXIMG, 1, &ps };
    if (d_vkCreateDescriptorPool(d, &dp, NULL, &t->sets)) return 0;
    VkCommandPoolCreateInfo pc = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, 0 };
    if (d_vkCreateCommandPool(d, &pc, NULL, &t->pool)) return 0;
    for (uint32_t i = 0; i < MAXIMG; i++) {
        VkCommandBufferAllocateInfo ca = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, t->pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1 };
        if (d_vkAllocateCommandBuffers(d, &ca, &t->cb[i])) return 0;
        *(void **)t->cb[i] = *(void **)d;
        if (!(t->bufview[i] = turn_view(sc, t->buf[i]))) return 0;
        VkFramebufferCreateInfo fc = { VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, NULL, 0, t->rp, 1, &t->bufview[i], t->w, t->h, 1 };
        if (d_vkCreateFramebuffer(d, &fc, NULL, &t->fb[i])) return 0;
    }
    for (uint32_t i = 0; i < sc->count; i++) {
        VkImageCreateInfo ic = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
        ic.imageType = VK_IMAGE_TYPE_2D;
        ic.format = sc->format;
        ic.extent = (VkExtent3D){ sc->w, sc->h, 1 };
        ic.mipLevels = 1; ic.arrayLayers = 1;
        ic.samples = VK_SAMPLE_COUNT_1_BIT;
        ic.tiling = VK_IMAGE_TILING_OPTIMAL;
        ic.usage = ci->imageUsage | VK_IMAGE_USAGE_SAMPLED_BIT;
        if (d_vkCreateImage(d, &ic, NULL, &sc->img[i])) { sc->img[i] = VK_NULL_HANDLE; return 0; }
        VkMemoryRequirements mr;
        d_vkGetImageMemoryRequirements(d, sc->img[i], &mr);
        VkMemoryAllocateInfo ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, mr.size, (uint32_t)mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) };
        if (d_vkAllocateMemory(d, &ai, NULL, &sc->imgmem[i])) { sc->imgmem[i] = VK_NULL_HANDLE; return 0; }
        if (d_vkBindImageMemory(d, sc->img[i], sc->imgmem[i], 0) || !(t->view[i] = turn_view(sc, sc->img[i]))) return 0;
        VkDescriptorSetAllocateInfo sa = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, t->sets, 1, &t->sl };
        if (d_vkAllocateDescriptorSets(d, &sa, &t->set[i])) return 0;
        VkDescriptorImageInfo ii = { t->smp, t->view[i], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        VkWriteDescriptorSet ws = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, t->set[i], 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &ii };
        d_vkUpdateDescriptorSets(d, 1, &ws, 0, NULL);
    }
    return 1;
}

static VkCommandBuffer turn_draw(wsi_swapchain *sc, uint32_t i, uint32_t b)
{
    struct wsi_turn *t = sc->turn;
    VkCommandBuffer c = t->cb[b];
    d_vkResetCommandBuffer(c, 0);
    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    d_vkBeginCommandBuffer(c, &bi);
    VkImageMemoryBarrier mb = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, sc->img[i], { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    d_vkCmdPipelineBarrier(c, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, NULL, 0, NULL, 1, &mb);
    VkRenderPassBeginInfo rb = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, NULL, t->rp, t->fb[b], { { 0, 0 }, { t->w, t->h } } };
    d_vkCmdBeginRenderPass(c, &rb, VK_SUBPASS_CONTENTS_INLINE);
    d_vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_GRAPHICS, t->pipe);
    d_vkCmdBindDescriptorSets(c, VK_PIPELINE_BIND_POINT_GRAPHICS, t->layout, 0, 1, &t->set[i], 0, NULL);
    d_vkCmdDraw(c, 3, 1, 0, 0);
    d_vkCmdEndRenderPass(c);
    mb.srcAccessMask = 0; mb.dstAccessMask = 0;
    mb.oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL; mb.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    d_vkCmdPipelineBarrier(c, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &mb);
    d_vkEndCommandBuffer(c);
    return c;
}

static int dx_open(wsi_swapchain *sc, const VkSwapchainCreateInfoKHR *ci)
{
    AcquireSRWLockExclusive(&g_dxlock);
    for (int i = 0; i < MAXDXSC; i++) if (g_dxsc[i] && g_dxsc[i]->hwnd == sc->hwnd) dx_close(g_dxsc[i]);
    int slot = -1, ok = 0;
    for (int i = 0; i < MAXDXSC && slot < 0; i++) if (!g_dxsc[i]) slot = i;
    HMODULE md = LoadLibraryA("d3d11.dll"), mg = LoadLibraryA("dxgi.dll");
    PFN_D3D11_CREATE_DEVICE cd = md ? (PFN_D3D11_CREATE_DEVICE)GetProcAddress(md, "D3D11CreateDevice") : NULL;
    (void)mg;
    DXGI_SWAP_CHAIN_DESC1 d = { 0 };
    uint32_t w = sc->w, h = sc->h;
    if (turn_fits(sc) && (sc->turn = calloc(1, sizeof(*sc->turn))) != NULL) {
        sc->turn->w = w = sc->h; sc->turn->h = h = sc->w;
        SetEnvironmentVariableA("MW_PANEL", "1");
    }
    d.Width = w; d.Height = h;
    d.Format = sc->format == VK_FORMAT_R8G8B8A8_UNORM ? DXGI_FORMAT_R8G8B8A8_UNORM : DXGI_FORMAT_B8G8R8A8_UNORM;
    d.SampleDesc.Count = 1;
    d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    d.BufferCount = MAXIMG;
    d.Scaling = DXGI_SCALING_STRETCH;
    d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    d.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    HRESULT hr = E_FAIL;
    IDXGIDevice1 *gd = NULL;
    IDXGIAdapter *ad = NULL;
    IDXGIFactory2 *f = NULL;
    const uint32_t pitch = (w * 4 + 7) & ~7u;
    dx_capture cap = { GetCurrentThreadId(), (((uint64_t)pitch * h + 0xfff) & ~0xfffull) + 0x1000 };
    if (slot >= 0 && cd) hr = cd(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, D3D11_CREATE_DEVICE_BGRA_SUPPORT, NULL, 0, D3D11_SDK_VERSION, &sc->dx, NULL, &sc->dc);
    if (sc->turn) SetEnvironmentVariableA("MW_PANEL", NULL);
    if (SUCCEEDED(hr)) hr = ID3D11Device_QueryInterface(sc->dx, &IID_IDXGIDevice1, (void **)&gd);
    if (SUCCEEDED(hr)) { IDXGIDevice1_SetMaximumFrameLatency(gd, 2); hr = IDXGIDevice1_GetAdapter(gd, &ad); }
    if (SUCCEEDED(hr)) hr = IDXGIAdapter_GetParent(ad, &IID_IDXGIFactory2, (void **)&f);
    if (SUCCEEDED(hr)) {
        AcquireSRWLockExclusive(&g_hlock); g_cap = &cap; ReleaseSRWLockExclusive(&g_hlock);
        hr = IDXGIFactory2_CreateSwapChainForHwnd(f, (IUnknown *)sc->dx, sc->hwnd, &d, NULL, NULL, &sc->dsc);
        AcquireSRWLockExclusive(&g_hlock); g_cap = NULL; ReleaseSRWLockExclusive(&g_hlock);
        IDXGIFactory2_MakeWindowAssociation(f, sc->hwnd, DXGI_MWA_NO_WINDOW_CHANGES | DXGI_MWA_NO_ALT_ENTER);
    }
    if (SUCCEEDED(hr) && sc->turn) hr = IDXGISwapChain1_SetRotation(sc->dsc, DXGI_MODE_ROTATION_ROTATE90);
    if (f) IDXGIFactory2_Release(f);
    if (ad) IDXGIAdapter_Release(ad);
    if (gd) IDXGIDevice1_Release(gd);
    if (SUCCEEDED(hr) && cap.n == MAXIMG) {
        sc->count = MAXIMG;
        ok = 1;
        struct wsi_turn *t = sc->turn;
        for (int i = 0; i < MAXIMG && ok; i++)
            ok = t ? dx_image(sc, w, h, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, &cap.r[i], pitch, &t->buf[i], &t->bufmem[i])
                   : dx_image(sc, w, h, ci->imageUsage, &cap.r[i], pitch, &sc->img[i], &sc->imgmem[i]);
        if (ok && t) ok = turn_open(sc, ci);
        VkFenceCreateInfo fc = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
        for (int i = 0; i < MAXIMG && ok; i++) ok = d_vkCreateFence(sc->dev, &fc, NULL, &sc->done[i]) == VK_SUCCESS;
    }
    if (ok) {
        sc->interval = ci->presentMode == VK_PRESENT_MODE_IMMEDIATE_KHR ? 0 : 1;
        sc->work = CreateEventA(NULL, FALSE, FALSE, NULL);
        sc->moved = CreateEventA(NULL, FALSE, FALSE, NULL);
        sc->thread = CreateThread(NULL, 0, dx_thread, sc, 0, NULL);
        ok = sc->thread != NULL;
    }
    fprintf(stderr, "pvr_vk: DXGI swapchain %ux%u format %d usage %x mode %d: %08lx, %d buffers -> %s\n", sc->w, sc->h, sc->format,
            (unsigned)ci->imageUsage, ci->presentMode, (unsigned long)hr, cap.n, !ok ? "copies" : sc->turn ? "turned into them" : "drawn straight into them");
    fflush(stderr);
    if (ok) g_dxsc[slot] = sc;
    else {
        dx_close(sc);
        sc->bad = 0;
        turn_close(sc);
        for (int i = 0; i < MAXIMG; i++) {
            if (sc->img[i]) d_vkDestroyImage(sc->dev, sc->img[i], NULL);
            if (sc->imgmem[i]) d_vkFreeMemory(sc->dev, sc->imgmem[i], NULL);
            if (sc->done[i]) d_vkDestroyFence(sc->dev, sc->done[i], NULL);
            sc->img[i] = VK_NULL_HANDLE; sc->imgmem[i] = VK_NULL_HANDLE; sc->done[i] = VK_NULL_HANDLE;
        }
    }
    ReleaseSRWLockExclusive(&g_dxlock);
    return ok;
}

static VkResult dx_present(wsi_swapchain *sc, VkQueue q, const VkPresentInfoKHR *pi, uint32_t k)
{
    const uint32_t i = pi->pImageIndices[k];
    if (sc->bad) return VK_ERROR_OUT_OF_DATE_KHR;
    static LONG said;
    if (i != sc->queued % sc->count && InterlockedIncrement(&said) < 5)
        fprintf(stderr, "pvr_vk: picture %u presented, %ld was next\n", i, sc->queued % sc->count);
    VkPipelineStageFlags few[8], *stages = few;
    const uint32_t n = k == 0 ? pi->waitSemaphoreCount : 0;
    const uint32_t b = sc->queued % MAXIMG;
    if (n > 8 && !(stages = malloc(n * sizeof(*stages)))) return VK_ERROR_OUT_OF_HOST_MEMORY;
    for (uint32_t j = 0; j < n; j++) stages[j] = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
    si.waitSemaphoreCount = n;
    si.pWaitSemaphores = pi->pWaitSemaphores;
    si.pWaitDstStageMask = stages;
    VkCommandBuffer cb;
    if (sc->turn) { cb = turn_draw(sc, i, b); si.commandBufferCount = 1; si.pCommandBuffers = &cb; }
    VkFence done = sc->done[b];
    d_vkResetFences(sc->dev, 1, &done);
    pl("present");
    q_enter(q);
    VkResult r = d_vkQueueSubmit(q, 1, &si, done);
    q_leave(q);
    pl("present submitted");
    if (stages != few) free(stages);
    if (r != VK_SUCCESS) return r;
    InterlockedIncrement(&sc->queued);
    SetEvent(sc->work);
    return VK_SUCCESS;
}

static void dx_acquire(wsi_swapchain *sc)
{
    const LONG n = ++sc->acquired;
    ULONGLONG t = GetTickCount64();
    while (!sc->bad && sc->queued - sc->shown > 1 && n > 2 && GetTickCount64() - t < 1000) WaitForSingleObject(sc->moved, 50);
}

static void destroy_swapchain(wsi_swapchain *sc)
{
    if (!sc) return;
    if (sc->work) {
        AcquireSRWLockExclusive(&g_dxlock);
        dx_close(sc);
        ReleaseSRWLockExclusive(&g_dxlock);
        for (int i = 0; i < MAXIMG; i++) if (sc->done[i]) d_vkDestroyFence(sc->dev, sc->done[i], NULL);
        CloseHandle(sc->work);
        CloseHandle(sc->moved);
    }
    turn_close(sc);
    for (uint32_t i = 0; i < sc->count; i++) { d_vkDestroyImage(sc->dev, sc->img[i], NULL); d_vkFreeMemory(sc->dev, sc->imgmem[i], NULL); }
    if (sc->buf) { d_vkDestroyBuffer(sc->dev, sc->buf, NULL); d_vkFreeMemory(sc->dev, sc->bufmem, NULL); }
    if (sc->fence) d_vkDestroyFence(sc->dev, sc->fence, NULL);
    if (sc->pool) d_vkDestroyCommandPool(sc->dev, sc->pool, NULL);
    free(sc);
}

static VKAPI_ATTR VkResult VKAPI_CALL w_CreateSwapchainKHR(VkDevice dev, const VkSwapchainCreateInfoKHR *ci, const VkAllocationCallbacks *a, VkSwapchainKHR *out)
{
    (void)a;
    wsi_swapchain *sc = calloc(1, sizeof(*sc));
    sc->dev = dev;
    sc->hwnd = ((wsi_surface *)(uintptr_t)ci->surface)->hwnd;
    sc->format = ci->imageFormat;
    sc->w = ci->imageExtent.width; sc->h = ci->imageExtent.height;
    d_vkGetDeviceQueue(dev, 0, 0, &sc->queue);
    sc->interval = ci->presentMode == VK_PRESENT_MODE_IMMEDIATE_KHR ? 0 : 1;
    static int copy = -1;
    if (copy < 0) copy = getenv("MW_WSI_COPY") != NULL;
    if (!copy && dx_open(sc, ci)) { *out = (VkSwapchainKHR)(uintptr_t)sc; return VK_SUCCESS; }
    sc->count = ci->minImageCount < 2 ? 2 : ci->minImageCount > MAXIMG ? MAXIMG : ci->minImageCount;
    for (uint32_t i = 0; i < sc->count; i++) {
        VkImageCreateInfo ic = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
        ic.imageType = VK_IMAGE_TYPE_2D;
        ic.format = sc->format;
        ic.extent = (VkExtent3D){ sc->w, sc->h, 1 };
        ic.mipLevels = 1; ic.arrayLayers = 1;
        ic.samples = VK_SAMPLE_COUNT_1_BIT;
        ic.tiling = VK_IMAGE_TILING_OPTIMAL;
        ic.usage = ci->imageUsage | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        ic.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        if (d_vkCreateImage(dev, &ic, NULL, &sc->img[i])) { destroy_swapchain(sc); return VK_ERROR_OUT_OF_DEVICE_MEMORY; }
        VkMemoryRequirements mr;
        d_vkGetImageMemoryRequirements(dev, sc->img[i], &mr);
        VkMemoryAllocateInfo ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, mr.size, (uint32_t)mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) };
        if (d_vkAllocateMemory(dev, &ai, NULL, &sc->imgmem[i]) || d_vkBindImageMemory(dev, sc->img[i], sc->imgmem[i], 0)) { destroy_swapchain(sc); return VK_ERROR_OUT_OF_DEVICE_MEMORY; }
    }
    VkBufferCreateInfo bc = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, (VkDeviceSize)sc->w * sc->h * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT };
    d_vkCreateBuffer(dev, &bc, NULL, &sc->buf);
    VkMemoryRequirements mr;
    d_vkGetBufferMemoryRequirements(dev, sc->buf, &mr);
    VkMemoryAllocateInfo ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, mr.size,
        (uint32_t)mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) };
    if (d_vkAllocateMemory(dev, &ai, NULL, &sc->bufmem) || d_vkBindBufferMemory(dev, sc->buf, sc->bufmem, 0) ||
        d_vkMapMemory(dev, sc->bufmem, 0, VK_WHOLE_SIZE, 0, &sc->bufcpu)) { destroy_swapchain(sc); return VK_ERROR_OUT_OF_HOST_MEMORY; }
    VkCommandPoolCreateInfo pc = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, 0 };
    d_vkCreateCommandPool(dev, &pc, NULL, &sc->pool);
    VkCommandBufferAllocateInfo cai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, sc->pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1 };
    d_vkAllocateCommandBuffers(dev, &cai, &sc->cb);
    *(void **)sc->cb = *(void **)dev;
    VkFenceCreateInfo fci = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    d_vkCreateFence(dev, &fci, NULL, &sc->fence);
    if (ci->oldSwapchain) { }
    *out = (VkSwapchainKHR)(uintptr_t)sc;
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL w_DestroySwapchainKHR(VkDevice dev, VkSwapchainKHR s, const VkAllocationCallbacks *a)
{
    (void)dev; (void)a;
    destroy_swapchain((wsi_swapchain *)(uintptr_t)s);
}

static VKAPI_ATTR VkResult VKAPI_CALL w_GetSwapchainImagesKHR(VkDevice dev, VkSwapchainKHR s, uint32_t *n, VkImage *img)
{
    (void)dev;
    wsi_swapchain *sc = (wsi_swapchain *)(uintptr_t)s;
    if (!img) { *n = sc->count; return VK_SUCCESS; }
    uint32_t k = *n < sc->count ? *n : sc->count;
    memcpy(img, sc->img, k * sizeof(VkImage));
    *n = k;
    return k < sc->count ? VK_INCOMPLETE : VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL w_AcquireNextImageKHR(VkDevice dev, VkSwapchainKHR s, uint64_t timeout, VkSemaphore sem, VkFence fence, uint32_t *idx)
{
    (void)dev; (void)timeout;
    wsi_swapchain *sc = (wsi_swapchain *)(uintptr_t)s;
    uint32_t w, h;
    client_size(sc->hwnd, &w, &h);
    if (sc->work) {
        if (sc->bad) return VK_ERROR_OUT_OF_DATE_KHR;
        pl("acquire, %ld waiting", sc->queued - sc->shown);
        dx_acquire(sc);
        pl("acquired");
    }
    *idx = sc->next;
    sc->next = (sc->next + 1) % sc->count;
    if (sem || fence) {
        VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
        si.signalSemaphoreCount = sem ? 1 : 0;
        si.pSignalSemaphores = &sem;
        q_enter(sc->queue);
        d_vkQueueSubmit(sc->queue, sem ? 1 : 0, &si, fence);
        q_leave(sc->queue);
    }
    return (w != sc->w || h != sc->h) ? VK_SUBOPTIMAL_KHR : VK_SUCCESS;
}

static void blit(wsi_swapchain *sc)
{
    HDC dc = GetDC(sc->hwnd);
    BITMAPINFO bi = { 0 };
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = (LONG)sc->w;
    bi.bmiHeader.biHeight = -(LONG)sc->h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    if (sc->format == VK_FORMAT_R8G8B8A8_UNORM) {
        uint32_t *p = sc->bufcpu;
        for (uint32_t i = 0; i < sc->w * sc->h; i++) p[i] = (p[i] & 0xff00ff00u) | ((p[i] >> 16) & 0xff) | ((p[i] & 0xff) << 16);
    }
    uint32_t w, h;
    client_size(sc->hwnd, &w, &h);
    StretchDIBits(dc, 0, 0, (int)w, (int)h, 0, 0, (int)sc->w, (int)sc->h, sc->bufcpu, &bi, DIB_RGB_COLORS, SRCCOPY);
    ReleaseDC(sc->hwnd, dc);
}

static void next_refresh(void)
{
    static HRESULT (WINAPI *flush)(void);
    static int looked;
    if (!looked) { HMODULE m = LoadLibraryA("dwmapi.dll"); flush = m ? (HRESULT (WINAPI *)(void))GetProcAddress(m, "DwmFlush") : NULL; looked = 1; }
    if (flush) flush();
}

static VKAPI_ATTR VkResult VKAPI_CALL w_QueuePresentKHR(VkQueue q, const VkPresentInfoKHR *pi)
{
    VkResult res = VK_SUCCESS;
    for (uint32_t k = 0; k < pi->swapchainCount; k++) {
        wsi_swapchain *sc = (wsi_swapchain *)(uintptr_t)pi->pSwapchains[k];
        if (sc->work) {
            VkResult r1 = dx_present(sc, q, pi, k);
            uint32_t w1, h1;
            client_size(sc->hwnd, &w1, &h1);
            if (r1 == VK_SUCCESS && (w1 != sc->w || h1 != sc->h)) r1 = VK_SUBOPTIMAL_KHR;
            if (pi->pResults) pi->pResults[k] = r1;
            if (r1 != VK_SUCCESS) res = r1;
            continue;
        }
        VkImage img = sc->img[pi->pImageIndices[k]];
        d_vkResetCommandBuffer(sc->cb, 0);
        VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
        d_vkBeginCommandBuffer(sc->cb, &bi);
        VkImageMemoryBarrier b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
        b.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        b.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        b.oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = img;
        b.subresourceRange = (VkImageSubresourceRange){ VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        d_vkCmdPipelineBarrier(sc->cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
        VkBufferImageCopy r = { 0 };
        r.imageSubresource = (VkImageSubresourceLayers){ VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        r.imageExtent = (VkExtent3D){ sc->w, sc->h, 1 };
        d_vkCmdCopyImageToBuffer(sc->cb, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, sc->buf, 1, &r);
        b.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        b.dstAccessMask = 0;
        b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        b.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        d_vkCmdPipelineBarrier(sc->cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, NULL, 0, NULL, 1, &b);
        d_vkEndCommandBuffer(sc->cb);
        VkPipelineStageFlags *stages = NULL;
        if (k == 0 && pi->waitSemaphoreCount) {
            stages = malloc(pi->waitSemaphoreCount * sizeof(*stages));
            for (uint32_t i = 0; i < pi->waitSemaphoreCount; i++) stages[i] = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
        }
        VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
        si.waitSemaphoreCount = k == 0 ? pi->waitSemaphoreCount : 0;
        si.pWaitSemaphores = pi->pWaitSemaphores;
        si.pWaitDstStageMask = stages;
        si.commandBufferCount = 1;
        si.pCommandBuffers = &sc->cb;
        d_vkResetFences(sc->dev, 1, &sc->fence);
        q_enter(q);
        VkResult r2 = d_vkQueueSubmit(q, 1, &si, sc->fence);
        q_leave(q);
        free(stages);
        if (r2 == VK_SUCCESS) r2 = d_vkWaitForFences(sc->dev, 1, &sc->fence, VK_TRUE, 2000000000ull);
        if (r2 == VK_SUCCESS) blit(sc);
        if (r2 == VK_SUCCESS && sc->interval) next_refresh();
        if (pi->pResults) pi->pResults[k] = r2;
        if (r2 != VK_SUCCESS) res = r2;
        uint32_t w, h;
        client_size(sc->hwnd, &w, &h);
        if (res == VK_SUCCESS && (w != sc->w || h != sc->h)) res = VK_SUBOPTIMAL_KHR;
    }
    return res;
}

static VkInstance g_inst;
static INIT_ONCE g_id_once = INIT_ONCE_STATIC_INIT;
static UINT g_dx_vendor, g_dx_device;
static LUID g_dx_luid;
static int g_dx_ok;
static BOOL CALLBACK find_dxgi(PINIT_ONCE o, PVOID p, PVOID *c)
{
    (void)o; (void)p; (void)c;
    HMODULE m = LoadLibraryA("dxgi.dll");
    typedef HRESULT (WINAPI *PFN_cf1)(REFIID, void **);
    PFN_cf1 cf = m ? (PFN_cf1)GetProcAddress(m, "CreateDXGIFactory1") : NULL;
    static const GUID iid_f1 = { 0x770aae78, 0xf26f, 0x4dba, { 0xa8, 0x29, 0x25, 0x3c, 0x83, 0xd1, 0xb3, 0x87 } };
    IDXGIFactory1 *f = NULL;
    if (!cf || FAILED(cf(&iid_f1, (void **)&f))) return TRUE;
    IDXGIAdapter1 *a;
    for (UINT i = 0; !g_dx_ok && f->lpVtbl->EnumAdapters1(f, i, &a) == S_OK; i++) {
        DXGI_ADAPTER_DESC1 d;
        if (SUCCEEDED(a->lpVtbl->GetDesc1(a, &d)) && d.VendorId != 0x1414 && !(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) {
            g_dx_vendor = d.VendorId; g_dx_device = d.DeviceId; g_dx_luid = d.AdapterLuid; g_dx_ok = 1;
        }
        a->lpVtbl->Release(a);
    }
    f->lpVtbl->Release(f);
    fprintf(stderr, "pvr_vk: DXGI adapter %s vendor 0x%x device 0x%x luid %lx:%lx\n", g_dx_ok ? "found" : "not found",
            g_dx_vendor, g_dx_device, (unsigned long)g_dx_luid.HighPart, g_dx_luid.LowPart);
    return TRUE;
}
static void fix_props(VkPhysicalDeviceProperties *pr)
{
    static LONG said;
    if (!InterlockedExchange(&said, 1)) fprintf(stderr, "pvr_vk: driver IDs vendor 0x%x device 0x%x\n", pr->vendorID, pr->deviceID);
    InitOnceExecuteOnce(&g_id_once, find_dxgi, NULL, NULL);
    if (g_dx_ok) { pr->vendorID = g_dx_vendor; pr->deviceID = g_dx_device; }
}
static void fix_chain(void *next)
{
    for (VkBaseOutStructure *b = next; b; b = b->pNext) {
        if (b->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT)
            ((VkPhysicalDeviceExternalMemoryHostPropertiesEXT *)b)->minImportedHostPointerAlignment = 4096;
        if (b->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES && g_dx_ok) {
            VkPhysicalDeviceIDProperties *id = (VkPhysicalDeviceIDProperties *)b;
            memcpy(id->deviceLUID, &g_dx_luid, VK_LUID_SIZE);
            id->deviceLUIDValid = VK_TRUE;
            id->deviceNodeMask = 1;
        }
    }
}
static VKAPI_ATTR void VKAPI_CALL w_GetPhysicalDeviceProperties(VkPhysicalDevice pd, VkPhysicalDeviceProperties *pr)
{
    static PFN_vkGetPhysicalDeviceProperties f;
    if (!f) f = (PFN_vkGetPhysicalDeviceProperties)g_vgipa(g_inst, "vkGetPhysicalDeviceProperties");
    f(pd, pr);
    fix_props(pr);
}
static VKAPI_ATTR void VKAPI_CALL w_GetPhysicalDeviceProperties2(VkPhysicalDevice pd, VkPhysicalDeviceProperties2 *pr)
{
    static PFN_vkGetPhysicalDeviceProperties2 f;
    if (!f) f = (PFN_vkGetPhysicalDeviceProperties2)g_vgipa(g_inst, "vkGetPhysicalDeviceProperties2");
    if (!f) f = (PFN_vkGetPhysicalDeviceProperties2)g_vgipa(g_inst, "vkGetPhysicalDeviceProperties2KHR");
    f(pd, pr);
    fix_props(&pr->properties);
    fix_chain(pr->pNext);
}
static VKAPI_ATTR VkResult VKAPI_CALL w_GetPhysicalDeviceImageFormatProperties2(VkPhysicalDevice pd,
    const VkPhysicalDeviceImageFormatInfo2 *in, VkImageFormatProperties2 *out)
{
    static PFN_vkGetPhysicalDeviceImageFormatProperties2 f;
    if (!f) f = (PFN_vkGetPhysicalDeviceImageFormatProperties2)g_vgipa(g_inst, "vkGetPhysicalDeviceImageFormatProperties2");
    if (!f) f = (PFN_vkGetPhysicalDeviceImageFormatProperties2)g_vgipa(g_inst, "vkGetPhysicalDeviceImageFormatProperties2KHR");
    VkResult r = f(pd, in, out);
    static int n;
    if (in->tiling == VK_IMAGE_TILING_LINEAR && n < 40) {
        n++;
        fprintf(stderr, "pvr_vk: linear format %d usage %x flags %x: %d (max %ux%u)\n", (int)in->format,
                (unsigned)in->usage, (unsigned)in->flags, (int)r, r ? 0 : out->imageFormatProperties.maxExtent.width,
                r ? 0 : out->imageFormatProperties.maxExtent.height);
    }
    return r;
}

static int g_tlog = 60;
#define TL(...) do { if (g_tlog > 0) { g_tlog--; fprintf(stderr, "pvr_vk: " __VA_ARGS__); } } while (0)
static PFN_vkCreateImage t_CreateImage;
static PFN_vkCmdCopyBufferToImage t_B2I;
static PFN_vkCmdCopyImageToBuffer t_I2B;
static PFN_vkCmdCopyImage t_I2I;
static PFN_vkCmdBlitImage t_Blit;
static PFN_vkCmdClearColorImage t_Clear;
static PFN_vkCmdClearDepthStencilImage t_ClearDS;
static PFN_vkCmdCopyBuffer t_CopyBuf;
static PFN_vkCmdFillBuffer t_Fill;
static PFN_vkCmdUpdateBuffer t_Update;
static PFN_vkCmdResolveImage t_Resolve;
static PFN_vkQueueSubmit t_Submit;
static PFN_vkQueueWaitIdle t_QIdle;
static PFN_vkDeviceWaitIdle t_DIdle;
static PFN_vkQueueBindSparse t_Sparse;
static PFN_vkCreateGraphicsPipelines t_GfxPipes;
static PFN_vkCreateShaderModule t_ShMod;
static PFN_vkDestroyShaderModule t_ShModDel;
static struct { VkShaderModule m; uint32_t *code; size_t size; } g_mods[512];
static SRWLOCK g_modLock = SRWLOCK_INIT;
#define H(x) (unsigned long long)(uintptr_t)(x)
static VKAPI_ATTR VkResult VKAPI_CALL l_CreateImage(VkDevice d, const VkImageCreateInfo *ci, const VkAllocationCallbacks *a, VkImage *img)
{
    VkResult r = t_CreateImage(d, ci, a, img);
    TL("vkCreateImage %llx: type %d format %d %ux%ux%u mips %u layers %u samples %u tiling %d usage %x flags %x -> %d\n", H(*img),
       ci->imageType, ci->format, ci->extent.width, ci->extent.height, ci->extent.depth, ci->mipLevels, ci->arrayLayers,
       ci->samples, ci->tiling, ci->usage, ci->flags, r);
    return r;
}
#include "dwm_shaders.h"
static VKAPI_ATTR VkResult VKAPI_CALL l_ShMod(VkDevice d, const VkShaderModuleCreateInfo *ci, const VkAllocationCallbacks *a, VkShaderModule *m)
{
    static int on = -1; VkShaderModuleCreateInfo own = *ci;
    if (on < 0) { const char *e = getenv("MW_DWMPS"); on = !(e && *e == '0'); }
    if (on && ci->codeSize > 8000 && ci->codeSize < 12000) {
        uint32_t h = 2166136261u; for (size_t i = 0; i < ci->codeSize / 4; i++) h = (h ^ ci->pCode[i]) * 16777619u;
        for (size_t i = 0; i < sizeof(dwm_ps) / sizeof(*dwm_ps); i++) if (dwm_ps[i].hash == h) { own.pCode = dwm_ps[i].code; own.codeSize = dwm_ps[i].size; ci = &own; break; }
    }
    VkResult r = t_ShMod(d, ci, a, m);
    if (r == VK_SUCCESS) {
        AcquireSRWLockExclusive(&g_modLock);
        for (int i = 0; i < 512; i++) if (!g_mods[i].m) {
            g_mods[i].code = malloc(ci->codeSize);
            if (g_mods[i].code) { memcpy(g_mods[i].code, ci->pCode, ci->codeSize); g_mods[i].size = ci->codeSize; g_mods[i].m = *m; }
            break;
        }
        ReleaseSRWLockExclusive(&g_modLock);
    }
    return r;
}
static VKAPI_ATTR void VKAPI_CALL l_ShModDel(VkDevice d, VkShaderModule m, const VkAllocationCallbacks *a)
{
    AcquireSRWLockExclusive(&g_modLock);
    for (int i = 0; i < 512; i++) if (m && g_mods[i].m == m) { free(g_mods[i].code); g_mods[i].code = NULL; g_mods[i].m = 0; break; }
    ReleaseSRWLockExclusive(&g_modLock);
    t_ShModDel(d, m, a);
}
static void save_failed(const VkGraphicsPipelineCreateInfo *ci, int n)
{
    for (uint32_t s = 0; s < ci->stageCount; s++) {
        char path[MAX_PATH];
        FILE *f;
        snprintf(path, sizeof(path), "C:\\mwgpu\\logs\\fail-%lu-%d-stage%x.spv", GetCurrentProcessId(), n, ci->pStages[s].stage);
        AcquireSRWLockShared(&g_modLock);
        for (int i = 0; i < 512; i++) if (g_mods[i].m && g_mods[i].m == ci->pStages[s].module) {
            if ((f = fopen(path, "wb")) != NULL) { fwrite(g_mods[i].code, 1, g_mods[i].size, f); fclose(f); }
            fprintf(stderr, "pvr_vk:   stage %x entry %s: %zu bytes of SPIR-V -> %s\n", ci->pStages[s].stage, ci->pStages[s].pName,
                    g_mods[i].size, path);
            break;
        }
        ReleaseSRWLockShared(&g_modLock);
    }
}
static VKAPI_ATTR VkResult VKAPI_CALL l_GfxPipes(VkDevice d, VkPipelineCache pc, uint32_t n, const VkGraphicsPipelineCreateInfo *ci,
                                                 const VkAllocationCallbacks *a, VkPipeline *p)
{
    static volatile LONG logged;
    VkResult r = t_GfxPipes(d, pc, n, ci, a, p);
    LONG k;
    if (r != VK_SUCCESS && (k = InterlockedIncrement(&logged)) <= 20) {
        fprintf(stderr, "pvr_vk: vkCreateGraphicsPipelines (%u, stages %u, flags %x, cache %llx) -> %d\n", n, n ? ci->stageCount : 0,
                n ? ci->flags : 0, H(pc), r);
        if (n && k <= 4) save_failed(ci, (int)k);
    }
    return r;
}
static void tl_bic(const char *w, uint32_t n, const VkBufferImageCopy *r)
{
    for (uint32_t i = 0; i < n; i++)
        TL("  %s region %u: buffer off %llu row %u h %u, aspect %x mip %u layers %u+%u, at %d,%d,%d size %ux%ux%u\n", w, i,
           (unsigned long long)r[i].bufferOffset, r[i].bufferRowLength, r[i].bufferImageHeight, r[i].imageSubresource.aspectMask,
           r[i].imageSubresource.mipLevel, r[i].imageSubresource.baseArrayLayer, r[i].imageSubresource.layerCount,
           r[i].imageOffset.x, r[i].imageOffset.y, r[i].imageOffset.z, r[i].imageExtent.width, r[i].imageExtent.height, r[i].imageExtent.depth);
}
static VKAPI_ATTR void VKAPI_CALL l_B2I(VkCommandBuffer c, VkBuffer b, VkImage i, VkImageLayout l, uint32_t n, const VkBufferImageCopy *r)
{ TL("vkCmdCopyBufferToImage %llx -> %llx layout %d, %u regions\n", H(b), H(i), l, n); tl_bic("b2i", n, r); t_B2I(c, b, i, l, n, r); }
static VKAPI_ATTR void VKAPI_CALL l_I2B(VkCommandBuffer c, VkImage i, VkImageLayout l, VkBuffer b, uint32_t n, const VkBufferImageCopy *r)
{ TL("vkCmdCopyImageToBuffer %llx layout %d -> %llx, %u regions\n", H(i), l, H(b), n); tl_bic("i2b", n, r); t_I2B(c, i, l, b, n, r); }
static VKAPI_ATTR void VKAPI_CALL l_I2I(VkCommandBuffer c, VkImage s, VkImageLayout sl, VkImage d, VkImageLayout dl, uint32_t n, const VkImageCopy *r)
{
    TL("vkCmdCopyImage %llx -> %llx, %u regions, first %ux%ux%u mip %u->%u\n", H(s), H(d), n, n ? r->extent.width : 0,
       n ? r->extent.height : 0, n ? r->extent.depth : 0, n ? r->srcSubresource.mipLevel : 0, n ? r->dstSubresource.mipLevel : 0);
    t_I2I(c, s, sl, d, dl, n, r);
}
static VKAPI_ATTR void VKAPI_CALL l_Blit(VkCommandBuffer c, VkImage s, VkImageLayout sl, VkImage d, VkImageLayout dl, uint32_t n, const VkImageBlit *r, VkFilter f)
{ TL("vkCmdBlitImage %llx -> %llx, %u regions, filter %d\n", H(s), H(d), n, f); t_Blit(c, s, sl, d, dl, n, r, f); }
static VKAPI_ATTR void VKAPI_CALL l_Clear(VkCommandBuffer c, VkImage i, VkImageLayout l, const VkClearColorValue *v, uint32_t n, const VkImageSubresourceRange *r)
{
    TL("vkCmdClearColorImage %llx layout %d, %u ranges, first mips %u+%u layers %u+%u, value %08x %08x %08x %08x\n", H(i), l, n,
       n ? r->baseMipLevel : 0, n ? r->levelCount : 0, n ? r->baseArrayLayer : 0, n ? r->layerCount : 0, v->uint32[0], v->uint32[1], v->uint32[2], v->uint32[3]);
    t_Clear(c, i, l, v, n, r);
}
static VKAPI_ATTR void VKAPI_CALL l_ClearDS(VkCommandBuffer c, VkImage i, VkImageLayout l, const VkClearDepthStencilValue *v, uint32_t n, const VkImageSubresourceRange *r)
{ TL("vkCmdClearDepthStencilImage %llx, %u ranges, aspect %x\n", H(i), n, n ? r->aspectMask : 0); t_ClearDS(c, i, l, v, n, r); }
static VKAPI_ATTR void VKAPI_CALL l_CopyBuf(VkCommandBuffer c, VkBuffer s, VkBuffer d, uint32_t n, const VkBufferCopy *r)
{ TL("vkCmdCopyBuffer %llx -> %llx, %u regions, first %llu bytes\n", H(s), H(d), n, n ? (unsigned long long)r->size : 0); t_CopyBuf(c, s, d, n, r); }
static VKAPI_ATTR void VKAPI_CALL l_Fill(VkCommandBuffer c, VkBuffer b, VkDeviceSize o, VkDeviceSize sz, uint32_t v)
{ TL("vkCmdFillBuffer %llx off %llu size %llu value %08x\n", H(b), (unsigned long long)o, (unsigned long long)sz, v); t_Fill(c, b, o, sz, v); }
static VKAPI_ATTR void VKAPI_CALL l_Update(VkCommandBuffer c, VkBuffer b, VkDeviceSize o, VkDeviceSize sz, const void *p)
{ TL("vkCmdUpdateBuffer %llx off %llu size %llu\n", H(b), (unsigned long long)o, (unsigned long long)sz); t_Update(c, b, o, sz, p); }
static VKAPI_ATTR void VKAPI_CALL l_Resolve(VkCommandBuffer c, VkImage s, VkImageLayout sl, VkImage d, VkImageLayout dl, uint32_t n, const VkImageResolve *r)
{ TL("vkCmdResolveImage %llx -> %llx\n", H(s), H(d)); t_Resolve(c, s, sl, d, dl, n, r); }
static VKAPI_ATTR VkResult VKAPI_CALL l_Submit(VkQueue q, uint32_t n, const VkSubmitInfo *si, VkFence f)
{
    for (uint32_t i = 0; i < n; i++) TL("vkQueueSubmit %u: %u command buffers, waits %u, signals %u\n", i, si[i].commandBufferCount,
                                        si[i].waitSemaphoreCount, si[i].signalSemaphoreCount);
    q_enter(q); VkResult r = t_Submit(q, n, si, f); q_leave(q);
    return r;
}
static VKAPI_ATTR VkResult VKAPI_CALL l_QIdle(VkQueue q) { q_enter(q); VkResult r = t_QIdle(q); q_leave(q); return r; }
static VKAPI_ATTR VkResult VKAPI_CALL l_Sparse(VkQueue q, uint32_t n, const VkBindSparseInfo *bi, VkFence f)
{ q_enter(q); VkResult r = t_Sparse(q, n, bi, f); q_leave(q); return r; }
static VKAPI_ATTR VkResult VKAPI_CALL l_DIdle(VkDevice d)
{
    for (int i = 0; i < QLOCKS; i++) AcquireSRWLockExclusive(&g_qlock[i]);
    VkResult r = t_DIdle(d);
    for (int i = QLOCKS; i--;) ReleaseSRWLockExclusive(&g_qlock[i]);
    return r;
}
static PFN_vkCreateBuffer t_CreateBuffer; static PFN_vkDestroyBuffer t_DestroyBuffer;
static PFN_vkAllocateMemory t_AllocMem; static PFN_vkFreeMemory t_FreeMem;
static volatile LONG c_buf, c_unbuf, c_mem, c_unmem;
static void cnt_show(void) { fprintf(stderr, "pvr_vk: buffers %ld created %ld destroyed, memory %ld allocated %ld freed\n", c_buf, c_unbuf, c_mem, c_unmem); }
static VKAPI_ATTR VkResult VKAPI_CALL l_CreateBuffer(VkDevice d, const VkBufferCreateInfo *ci, const VkAllocationCallbacks *a, VkBuffer *b)
{ if ((InterlockedIncrement(&c_buf) & 255) == 0) cnt_show(); return t_CreateBuffer(d, ci, a, b); }
static VKAPI_ATTR void VKAPI_CALL l_DestroyBuffer(VkDevice d, VkBuffer b, const VkAllocationCallbacks *a)
{ if (b) InterlockedIncrement(&c_unbuf); t_DestroyBuffer(d, b, a); }
static VKAPI_ATTR VkResult VKAPI_CALL l_AllocMem(VkDevice d, const VkMemoryAllocateInfo *ai, const VkAllocationCallbacks *a, VkDeviceMemory *m)
{ InterlockedIncrement(&c_mem); return t_AllocMem(d, ai, a, m); }
static VKAPI_ATTR void VKAPI_CALL l_FreeMem(VkDevice d, VkDeviceMemory m, const VkAllocationCallbacks *a)
{ if (m) InterlockedIncrement(&c_unmem); t_FreeMem(d, m, a); }

#define PL_MAX 6000
static PFN_vkCmdBeginRenderPass p_Begin; static PFN_vkCmdEndRenderPass p_End; static PFN_vkCmdSetScissor p_Sc; static PFN_vkCmdSetScissorWithCount p_ScN;
static PFN_vkCmdDraw p_Draw; static PFN_vkCmdDrawIndexed p_DrawI; static PFN_vkCmdPipelineBarrier p_Bar; static PFN_vkCmdPipelineBarrier2 p_Bar2;
static PFN_vkCmdCopyImage p_CI; static PFN_vkCmdCopyBufferToImage p_BI; static PFN_vkCmdCopyBuffer p_CB; static PFN_vkCmdBlitImage p_Bl;
static struct { uint32_t w, h, draws, clears; int x0, y0, x1, y1; void *fb; } g_plc;
static VkRect2D g_plsc; static int g_pln, g_plon = -1; static char (*g_pl)[160];
static SRWLOCK g_pllock = SRWLOCK_INIT;
static void pl(const char *fmt, ...)
{
    va_list ap; LARGE_INTEGER t, f; int n;
    AcquireSRWLockExclusive(&g_pllock);
    if (!g_pl && !(g_pl = malloc(PL_MAX * sizeof(*g_pl)))) { ReleaseSRWLockExclusive(&g_pllock); return; }
    QueryPerformanceCounter(&t); QueryPerformanceFrequency(&f);
    n = snprintf(g_pl[g_pln], sizeof(*g_pl), "%.3f ", t.QuadPart * 1000.0 / f.QuadPart);
    va_start(ap, fmt); vsnprintf(g_pl[g_pln] + n, sizeof(*g_pl) - n - 28, fmt, ap); va_end(ap);
    ULONG64 cy = 0; QueryThreadCycleTime(GetCurrentThread(), &cy);
    n = (int)strlen(g_pl[g_pln]); snprintf(g_pl[g_pln] + n, sizeof(*g_pl) - n, " c%llu t%lu", (unsigned long long)cy / 1000, GetCurrentThreadId() % 100000);
    if (++g_pln < PL_MAX) { ReleaseSRWLockExclusive(&g_pllock); return; }
    char path[MAX_PATH]; snprintf(path, sizeof(path), "C:\\mwgpu\\passes-%lu.txt", GetCurrentProcessId());
    FILE *o = fopen(path, "a");
    if (o) { for (int i = 0; i < g_pln; i++) fprintf(o, "%s\n", g_pl[i]); fclose(o); }
    g_pln = 0;
    ReleaseSRWLockExclusive(&g_pllock);
}
static int g_pldraws; static VkPipeline g_plpipe; static PFN_vkCmdBindPipeline p_BindP; static struct { VkShaderModule m; uint32_t h; } g_plmod[2048];
static VKAPI_ATTR void VKAPI_CALL pl_BindP(VkCommandBuffer c, VkPipelineBindPoint b, VkPipeline p) { if (b == VK_PIPELINE_BIND_POINT_GRAPHICS) g_plpipe = p; p_BindP(c, b, p); }
static uint32_t pl_spv(const uint32_t *w, size_t n)
{
    uint32_t h = 2166136261u; char f[MAX_PATH]; for (size_t i = 0; i < n / 4; i++) h = (h ^ w[i]) * 16777619u;
    snprintf(f, sizeof(f), "C:\\mwgpu\\spv\\%08x.spv", h);
    FILE *o = GetFileAttributesA(f) == INVALID_FILE_ATTRIBUTES ? fopen(f, "wb") : NULL; if (o) { fwrite(w, 1, n, o); fclose(o); }
    return h;
}
static VKAPI_ATTR VkResult VKAPI_CALL pl_ShMod(VkDevice d, const VkShaderModuleCreateInfo *ci, const VkAllocationCallbacks *a, VkShaderModule *m)
{
    static LONG k; VkShaderModuleCreateInfo n = *ci; uint32_t *w = NULL;
    if (g_pldraws) {
        char f[MAX_PATH]; snprintf(f, sizeof(f), "C:\\mwgpu\\spvr\\%08x.spv", pl_spv(ci->pCode, ci->codeSize)); FILE *o = fopen(f, "rb");
        if (o) { w = malloc(1 << 18); n.codeSize = w ? fread(w, 1, 1 << 18, o) : 0; fclose(o); if (n.codeSize > 20) { n.pCode = w; pl("SWAPPED %s", f + 14); } else n = *ci; }
    }
    VkResult r = l_ShMod(d, &n, a, m); free(w);
    if (r == VK_SUCCESS && g_pldraws) { unsigned i = (unsigned)InterlockedIncrement(&k) % 2048; g_plmod[i].m = *m; g_plmod[i].h = pl_spv(ci->pCode, ci->codeSize); }
    return r;
}
static void pl_pipe(const VkGraphicsPipelineCreateInfo *ci, VkPipeline p)
{
    const VkPipelineColorBlendAttachmentState *b = ci->pColorBlendState && ci->pColorBlendState->attachmentCount ? ci->pColorBlendState->pAttachments : NULL;
    for (uint32_t i = 0; i < ci->stageCount; i++) {
        uint32_t h = 0; const VkShaderModuleCreateInfo *in = ci->pStages[i].pNext;
        if (ci->pStages[i].stage != VK_SHADER_STAGE_FRAGMENT_BIT) continue;
        for (int j = 0; j < 2048; j++) if (g_plmod[j].m == ci->pStages[i].module && g_plmod[j].m) h = g_plmod[j].h;
        if (!h && in && in->sType == VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO) h = pl_spv(in->pCode, in->codeSize);
        pl("PIPE %llx fs %08x blend %u %d %d", H(p) & 0xffffff, h, b ? b->blendEnable : 9, b ? b->srcColorBlendFactor : 0, b ? b->dstColorBlendFactor : 0);
    }
}
static void pl_draw(uint32_t n)
{
    if (g_pldraws) pl("DRAW %u pipe %llx v %u sc %d,%d %ux%u", g_plc.draws, H(g_plpipe) & 0xffffff, n, g_plsc.offset.x, g_plsc.offset.y, g_plsc.extent.width, g_plsc.extent.height);
    int x = g_plsc.offset.x, y = g_plsc.offset.y, X = x + (int)g_plsc.extent.width, Y = y + (int)g_plsc.extent.height;
    if (!g_plc.draws++) { g_plc.x0 = x; g_plc.y0 = y; g_plc.x1 = X; g_plc.y1 = Y; return; }
    g_plc.x0 = min(x, g_plc.x0); g_plc.y0 = min(y, g_plc.y0); g_plc.x1 = max(X, g_plc.x1); g_plc.y1 = max(Y, g_plc.y1);
}
static VKAPI_ATTR void VKAPI_CALL pl_Begin(VkCommandBuffer c, const VkRenderPassBeginInfo *b, VkSubpassContents k)
{
    memset(&g_plc, 0, sizeof(g_plc)); g_plc.w = b->renderArea.extent.width; g_plc.h = b->renderArea.extent.height; g_plc.clears = b->clearValueCount;
    const VkRenderPassAttachmentBeginInfo *ab = b->pNext; g_plc.fb = ab && ab->attachmentCount ? (void *)(uintptr_t)ab->pAttachments[0] : NULL;
    p_Begin(c, b, k);
}
static VKAPI_ATTR void VKAPI_CALL pl_End(VkCommandBuffer c)
{
    pl("PASS cb %llx view %llx %ux%u draws %u clears %u scissor %d,%d %dx%d", H(c) & 0xffffff, H(g_plc.fb) & 0xffffff, g_plc.w, g_plc.h, g_plc.draws, g_plc.clears, g_plc.x0, g_plc.y0,
       g_plc.x1 - g_plc.x0, g_plc.y1 - g_plc.y0);
    LARGE_INTEGER t0, t1, f; QueryPerformanceCounter(&t0);
    p_End(c);
    QueryPerformanceCounter(&t1); QueryPerformanceFrequency(&f);
    if ((t1.QuadPart - t0.QuadPart) * 1000 > f.QuadPart / 2) pl("SLOWEND %.2f ms", (t1.QuadPart - t0.QuadPart) * 1000.0 / f.QuadPart);
}
static PFN_vkCreateFramebuffer p_Fb; static PFN_vkDestroyFramebuffer p_FbDel;
static VKAPI_ATTR VkResult VKAPI_CALL pl_Fb(VkDevice d, const VkFramebufferCreateInfo *ci, const VkAllocationCallbacks *a, VkFramebuffer *fb)
{
    const VkFramebufferAttachmentsCreateInfo *ai = ci->pNext; const VkFramebufferAttachmentImageInfo *i = ai && ai->attachmentImageInfoCount ? ai->pAttachmentImageInfos : NULL;
    LARGE_INTEGER t0, t1, f; QueryPerformanceCounter(&t0); VkResult r = p_Fb(d, ci, a, fb); QueryPerformanceCounter(&t1); QueryPerformanceFrequency(&f);
    pl("FB %llx %ux%ux%u n%u u%x f%x F%d %.2fms", H(*fb) & 0xffffff, ci->width, ci->height, ci->layers, ci->attachmentCount, i ? i->usage : 0, i ? i->flags : 0,
       i && i->viewFormatCount ? i->pViewFormats[0] : 0, (t1.QuadPart - t0.QuadPart) * 1000.0 / f.QuadPart);
    return r;
}
static VKAPI_ATTR void VKAPI_CALL pl_FbDel(VkDevice d, VkFramebuffer fb, const VkAllocationCallbacks *a) { pl("FBDEL %llx", H(fb) & 0xffffff); p_FbDel(d, fb, a); }
static VKAPI_ATTR void VKAPI_CALL pl_Sc(VkCommandBuffer c, uint32_t first, uint32_t n, const VkRect2D *r) { if (n) g_plsc = r[0]; p_Sc(c, first, n, r); }
static VKAPI_ATTR void VKAPI_CALL pl_ScN(VkCommandBuffer c, uint32_t n, const VkRect2D *r) { if (n) g_plsc = r[0]; p_ScN(c, n, r); }
static VKAPI_ATTR void VKAPI_CALL pl_Draw(VkCommandBuffer c, uint32_t a, uint32_t b, uint32_t d, uint32_t e) { pl_draw(a); p_Draw(c, a, b, d, e); }
static VKAPI_ATTR void VKAPI_CALL pl_DrawI(VkCommandBuffer c, uint32_t a, uint32_t b, uint32_t d, int32_t e, uint32_t f) { pl_draw(a); p_DrawI(c, a, b, d, e, f); }
static VKAPI_ATTR void VKAPI_CALL pl_Bar(VkCommandBuffer c, VkPipelineStageFlags s, VkPipelineStageFlags d, VkDependencyFlags f, uint32_t nm, const VkMemoryBarrier *m,
                                         uint32_t nb, const VkBufferMemoryBarrier *b, uint32_t ni, const VkImageMemoryBarrier *i)
{ pl("barrier cb %llx stages %x>%x mem %u buf %u img %u: %llx %x>%x layout %d>%d", H(c) & 0xffffff, s, d, nm, nb, ni, ni ? H(i->image) & 0xffffff : 0, ni ? i->srcAccessMask : 0, ni ? i->dstAccessMask : 0,
     ni ? i->oldLayout : 0, ni ? i->newLayout : 0); p_Bar(c, s, d, f, nm, m, nb, b, ni, i); }
static VKAPI_ATTR void VKAPI_CALL pl_Bar2(VkCommandBuffer c, const VkDependencyInfo *d)
{ const VkImageMemoryBarrier2 *i = d->pImageMemoryBarriers; uint32_t ni = d->imageMemoryBarrierCount;
  pl("barrier2 cb %llx mem %u buf %u img %u: %llx %llx>%llx layout %d>%d", H(c) & 0xffffff, d->memoryBarrierCount, d->bufferMemoryBarrierCount, ni, ni ? H(i->image) & 0xffffff : 0, ni ? (unsigned long long)i->srcAccessMask : 0,
     ni ? (unsigned long long)i->dstAccessMask : 0, ni ? i->oldLayout : 0, ni ? i->newLayout : 0); p_Bar2(c, d); }
static VKAPI_ATTR void VKAPI_CALL pl_CI(VkCommandBuffer c, VkImage s, VkImageLayout sl, VkImage d, VkImageLayout dl, uint32_t n, const VkImageCopy *r)
{ pl("COPY cb %llx image %llx > %llx regions %u: %d,%d > %d,%d %ux%u", H(c) & 0xffffff, H(s) & 0xffffff, H(d) & 0xffffff, n, r->srcOffset.x, r->srcOffset.y, r->dstOffset.x, r->dstOffset.y, r->extent.width, r->extent.height);
  p_CI(c, s, sl, d, dl, n, r); }
static VKAPI_ATTR void VKAPI_CALL pl_BI(VkCommandBuffer c, VkBuffer b, VkImage i, VkImageLayout l, uint32_t n, const VkBufferImageCopy *r)
{ pl("upload cb %llx > %llx %d,%d %ux%u", H(c) & 0xffffff, H(i) & 0xffffff, r->imageOffset.x, r->imageOffset.y, r->imageExtent.width, r->imageExtent.height); p_BI(c, b, i, l, n, r); }
static VKAPI_ATTR void VKAPI_CALL pl_CB(VkCommandBuffer c, VkBuffer s, VkBuffer d, uint32_t n, const VkBufferCopy *r)
{ pl("bufcopy cb %llx > %llx %llu bytes", H(c) & 0xffffff, H(d) & 0xffffff, (unsigned long long)r->size); p_CB(c, s, d, n, r); }
static VKAPI_ATTR void VKAPI_CALL pl_Bl(VkCommandBuffer c, VkImage s, VkImageLayout sl, VkImage d, VkImageLayout dl, uint32_t n, const VkImageBlit *r, VkFilter f)
{ pl("blit cb %llx image %llx > %llx", H(c) & 0xffffff, H(s) & 0xffffff, H(d) & 0xffffff); p_Bl(c, s, sl, d, dl, n, r, f); }
static VKAPI_ATTR VkResult VKAPI_CALL pl_Img(VkDevice d, const VkImageCreateInfo *ci, const VkAllocationCallbacks *a, VkImage *img)
{ VkResult r = l_CreateImage(d, ci, a, img); pl("image %llx %ux%u format %d", H(*img) & 0xffffff, ci->extent.width, ci->extent.height, ci->format); return r; }

static PFN_vkQueueSubmit p_Sub;
static VKAPI_ATTR VkResult VKAPI_CALL pl_Sub(VkQueue q, uint32_t n, const VkSubmitInfo *si, VkFence f)
{
    uint32_t cb = 0; for (uint32_t i = 0; i < n; i++) cb += si[i].commandBufferCount;
    pl("submit %u cbs %u", n, cb); q_enter(q); VkResult r = p_Sub(q, n, si, f); q_leave(q); pl("submitted"); return r;
}
static PFN_vkCmdCopyQueryPoolResults q_Copy; static PFN_vkBeginCommandBuffer q_Begin;
static VKAPI_ATTR void VKAPI_CALL q_CopyRes(VkCommandBuffer c, VkQueryPool p, uint32_t first, uint32_t n, VkBuffer b, VkDeviceSize o, VkDeviceSize s, VkQueryResultFlags f)
{
    static int off = -1; if (off < 0) off = getenv("MW_TSLEAK") != NULL;
    srvemu_tag = off ? NULL : (void *)c;
    q_Copy(c, p, first, n, b, o, s, f);
    srvemu_tag = NULL;
}
static VKAPI_ATTR VkResult VKAPI_CALL q_BeginCb(VkCommandBuffer c, const VkCommandBufferBeginInfo *bi) { srvemu_drop_tag((void *)c); return q_Begin(c, bi); }
__declspec(dllexport) int pvr_vk_open_fds(void) { return srvemu_open_fds(); }

static PFN_vkCreateComputePipelines p_CPipe;
#define PL_TIMED(what, call) LARGE_INTEGER t0, t1, f; QueryPerformanceCounter(&t0); VkResult r = call; QueryPerformanceCounter(&t1); \
    QueryPerformanceFrequency(&f); pl(what " %.2f ms", (t1.QuadPart - t0.QuadPart) * 1000.0 / f.QuadPart); return r
static VKAPI_ATTR VkResult VKAPI_CALL pl_GPipe(VkDevice d, VkPipelineCache pc, uint32_t n, const VkGraphicsPipelineCreateInfo *ci, const VkAllocationCallbacks *a, VkPipeline *p)
{ if (g_pldraws) { VkResult r = l_GfxPipes(d, pc, n, ci, a, p); for (uint32_t i = 0; i < n && r == VK_SUCCESS; i++) pl_pipe(&ci[i], p[i]); return r; } PL_TIMED("PIPELINE", l_GfxPipes(d, pc, n, ci, a, p)); }
static VKAPI_ATTR VkResult VKAPI_CALL pl_CPipe(VkDevice d, VkPipelineCache pc, uint32_t n, const VkComputePipelineCreateInfo *ci, const VkAllocationCallbacks *a, VkPipeline *p)
{ PL_TIMED("CPIPELINE", p_CPipe(d, pc, n, ci, a, p)); }
static PFN_vkVoidFunction tlog_fn(VkDevice dev, const char *n)
{
    if (g_plon < 0) g_plon = GetFileAttributesA("C:\\mwgpu\\passlog.on") != INVALID_FILE_ATTRIBUTES;
    if (g_plon) {
        if (!srvemu_trace) { FILE *o = fopen("C:\\mwgpu\\passlog.on", "r"); char b[32] = ""; if (o) { fgets(b, sizeof(b), o); fclose(o); } g_pldraws = strncmp(b, "draws", 5) == 0; if (g_pldraws) CreateDirectoryA("C:\\mwgpu\\spv", NULL); }
        if (!srvemu_trace) { srvemu_trace = pl; HANDLE t = CreateThread(NULL, 0, srvemu_ticks, NULL, 0, NULL); if (t) CloseHandle(t); }
#define TP(name, var, fn) if (!strcmp(n, name)) { if (!var) var = (void *)g_vgdpa(dev, name); return var ? (PFN_vkVoidFunction)fn : NULL; }
        TP("vkCmdBeginRenderPass", *(void **)&p_Begin, pl_Begin)
        TP("vkCmdEndRenderPass", *(void **)&p_End, pl_End)
        TP("vkCreateFramebuffer", *(void **)&p_Fb, pl_Fb)
        TP("vkDestroyFramebuffer", *(void **)&p_FbDel, pl_FbDel)
        TP("vkCmdSetScissor", *(void **)&p_Sc, pl_Sc)
        TP("vkCmdSetScissorWithCount", *(void **)&p_ScN, pl_ScN)
        TP("vkCmdSetScissorWithCountEXT", *(void **)&p_ScN, pl_ScN)
        TP("vkCmdDraw", *(void **)&p_Draw, pl_Draw)
        TP("vkCmdDrawIndexed", *(void **)&p_DrawI, pl_DrawI)
        TP("vkCmdPipelineBarrier", *(void **)&p_Bar, pl_Bar)
        TP("vkCmdPipelineBarrier2", *(void **)&p_Bar2, pl_Bar2)
        TP("vkCmdPipelineBarrier2KHR", *(void **)&p_Bar2, pl_Bar2)
        TP("vkCmdCopyImage", *(void **)&p_CI, pl_CI)
        TP("vkCmdCopyBufferToImage", *(void **)&p_BI, pl_BI)
        TP("vkCmdCopyBuffer", *(void **)&p_CB, pl_CB)
        TP("vkCmdBlitImage", *(void **)&p_Bl, pl_Bl)
        TP("vkCreateImage", *(void **)&t_CreateImage, pl_Img)
        TP("vkQueueSubmit", *(void **)&p_Sub, pl_Sub)
        TP("vkCreateGraphicsPipelines", *(void **)&t_GfxPipes, pl_GPipe)
        TP("vkCreateShaderModule", *(void **)&t_ShMod, pl_ShMod)
        TP("vkCmdBindPipeline", *(void **)&p_BindP, pl_BindP)
        TP("vkCreateComputePipelines", *(void **)&p_CPipe, pl_CPipe)
    }
    if (getenv("PVR_VK_PROCS")) {
#define TC(name, var, fn) if (!strcmp(n, name)) { if (!var) var = (void *)g_vgdpa(dev, name); return var ? (PFN_vkVoidFunction)fn : NULL; }
        TC("vkCreateBuffer", *(void **)&t_CreateBuffer, l_CreateBuffer)
        TC("vkDestroyBuffer", *(void **)&t_DestroyBuffer, l_DestroyBuffer)
        TC("vkAllocateMemory", *(void **)&t_AllocMem, l_AllocMem)
        TC("vkFreeMemory", *(void **)&t_FreeMem, l_FreeMem)
    }
#define T(name, var, fn) if (!strcmp(n, name)) { if (!var) var = (void *)g_vgdpa(dev, name); return var ? (PFN_vkVoidFunction)fn : NULL; }
    T("vkCreateImage", *(void **)&t_CreateImage, l_CreateImage)
    T("vkCmdCopyBufferToImage", *(void **)&t_B2I, l_B2I)
    T("vkCmdCopyImageToBuffer", *(void **)&t_I2B, l_I2B)
    T("vkCmdCopyImage", *(void **)&t_I2I, l_I2I)
    T("vkCmdBlitImage", *(void **)&t_Blit, l_Blit)
    T("vkCmdClearColorImage", *(void **)&t_Clear, l_Clear)
    T("vkCmdClearDepthStencilImage", *(void **)&t_ClearDS, l_ClearDS)
    T("vkCmdCopyBuffer", *(void **)&t_CopyBuf, l_CopyBuf)
    T("vkCmdFillBuffer", *(void **)&t_Fill, l_Fill)
    T("vkCmdUpdateBuffer", *(void **)&t_Update, l_Update)
    T("vkCmdResolveImage", *(void **)&t_Resolve, l_Resolve)
    T("vkQueueSubmit", *(void **)&t_Submit, l_Submit)
    T("vkQueueWaitIdle", *(void **)&t_QIdle, l_QIdle)
    T("vkQueueBindSparse", *(void **)&t_Sparse, l_Sparse)
    T("vkDeviceWaitIdle", *(void **)&t_DIdle, l_DIdle)
    T("vkCreateGraphicsPipelines", *(void **)&t_GfxPipes, l_GfxPipes)
    T("vkCreateShaderModule", *(void **)&t_ShMod, l_ShMod)
    T("vkCmdCopyQueryPoolResults", *(void **)&q_Copy, q_CopyRes)
    T("vkBeginCommandBuffer", *(void **)&q_Begin, q_BeginCb)
    T("vkDestroyShaderModule", *(void **)&t_ShModDel, l_ShModDel)
    return NULL;
}

__declspec(dllexport) int pvr_vk_host_register(uint32_t allocation, uint32_t paging_queue, volatile uint64_t *paging_fence,
                                               void *cpu, uint64_t size)
{
    int ok = 0;
    AcquireSRWLockExclusive(&g_hlock);
    for (int i = 0; i < MAXHOSTREG && !ok; i++)
        if (!g_hreg[i].cpu || g_hreg[i].cpu == cpu) {
            host_reg r = { cpu, size, allocation, paging_queue, paging_fence };
            g_hreg[i] = r;
            if (g_cap && g_cap->tid == GetCurrentThreadId() && size == g_cap->size && g_cap->n < MAXIMG) g_cap->r[g_cap->n] = r;
            if (g_cap && g_cap->tid == GetCurrentThreadId() && size == g_cap->size) g_cap->n++;
            ok = 1;
        }
    ReleaseSRWLockExclusive(&g_hlock);
    return ok ? 0 : -1;
}
__declspec(dllexport) void pvr_vk_host_unregister(void *cpu)
{
    AcquireSRWLockExclusive(&g_hlock);
    for (int i = 0; i < MAXHOSTREG; i++) if (g_hreg[i].cpu == cpu) memset(&g_hreg[i], 0, sizeof(g_hreg[i]));
    ReleaseSRWLockExclusive(&g_hlock);
}
__declspec(dllexport) int pvr_vk_open_fence(void *nt) { return srvemu_open_shared_fence(nt); }
__declspec(dllexport) int pvr_vk_signal_fence(int id, uint64_t value)
{
    return srvemu_signal_shared_fence(id, value);
}
static int hreg_find(const void *p, host_reg *out)
{
    int ok = 0;
    AcquireSRWLockShared(&g_hlock);
    for (int i = 0; i < MAXHOSTREG && !ok; i++)
        if (g_hreg[i].cpu && (const unsigned char *)p >= g_hreg[i].cpu && (const unsigned char *)p < g_hreg[i].cpu + g_hreg[i].size) {
            *out = g_hreg[i];
            ok = 1;
        }
    ReleaseSRWLockShared(&g_hlock);
    return ok;
}
static uint32_t host_types(void)
{
    VkPhysicalDeviceMemoryProperties mp;
    i_vkGetPhysicalDeviceMemoryProperties(g_pd, &mp);
    uint32_t bits = 0;
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
        if (mp.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) bits |= 1u << i;
    return bits;
}
static VKAPI_ATTR VkResult VKAPI_CALL h_GetMemoryHostPointerProperties(VkDevice d, VkExternalMemoryHandleTypeFlagBits t,
                                                                       const void *p, VkMemoryHostPointerPropertiesEXT *pr)
{
    (void)d;
    host_reg r;
    if (t != VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT || !hreg_find(p, &r)) {
        fprintf(stderr, "pvr_vk: host pointer %p (type %x) is not registered\n", p, (unsigned)t);
        return VK_ERROR_INVALID_EXTERNAL_HANDLE;
    }
    pr->memoryTypeBits = ~0u;
    return VK_SUCCESS;
}
static VkExternalMemoryHandleTypeFlags *host_types_in(const void *next, VkStructureType st)
{
    for (const VkBaseInStructure *b = next; b; b = b->pNext)
        if (b->sType == st) {
            VkExternalMemoryHandleTypeFlags *f = st == VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO ?
                &((VkExternalMemoryImageCreateInfo *)b)->handleTypes : &((VkExternalMemoryBufferCreateInfo *)b)->handleTypes;
            return (*f & VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT) ? f : NULL;
        }
    return NULL;
}
static void si_note(const VkImageCreateInfo *ci, VkImage img);
static PFN_vkCreateImage h_next_CreateImage;
static PFN_vkCreateBuffer h_next_CreateBuffer;
static PFN_vkAllocateMemory h_next_AllocateMemory;
static VKAPI_ATTR VkResult VKAPI_CALL h_CreateImage(VkDevice d, const VkImageCreateInfo *ci, const VkAllocationCallbacks *a, VkImage *img)
{
    VkExternalMemoryHandleTypeFlags *f = host_types_in(ci->pNext, VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO), was = f ? *f : 0;
    if (f) *f = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
    VkImageCreateInfo two = *ci;
    if (f && ci->tiling == VK_IMAGE_TILING_LINEAR && (ci->extent.width & 1) && ci->arrayLayers == 1) two.arrayLayers = 2;
    VkResult r = h_next_CreateImage(d, &two, a, img);
    if (r == VK_SUCCESS) si_note(&two, *img);
    if (f) *f = was;
    if (f && r != VK_SUCCESS)
        fprintf(stderr, "pvr_vk: host image %ux%u format %d tiling %d usage %x flags %x: %d\n", ci->extent.width,
                ci->extent.height, (int)ci->format, (int)ci->tiling, (unsigned)ci->usage, (unsigned)ci->flags, (int)r);
    return r;
}
static VKAPI_ATTR VkResult VKAPI_CALL h_CreateBuffer(VkDevice d, const VkBufferCreateInfo *ci, const VkAllocationCallbacks *a, VkBuffer *b)
{
    VkExternalMemoryHandleTypeFlags *f = host_types_in(ci->pNext, VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO), was = f ? *f : 0;
    if (f) *f = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
    VkResult r = h_next_CreateBuffer(d, ci, a, b);
    if (f) *f = was;
    return r;
}
static VKAPI_ATTR VkResult VKAPI_CALL h_AllocateMemory(VkDevice d, const VkMemoryAllocateInfo *ai, const VkAllocationCallbacks *a, VkDeviceMemory *m)
{
    VkBaseOutStructure *prev = NULL, *b;
    for (b = (VkBaseOutStructure *)ai->pNext; b && b->sType != VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT; b = b->pNext) prev = b;
    if (!b) return h_next_AllocateMemory(d, ai, a, m);
    const VkImportMemoryHostPointerInfoEXT *hp = (const VkImportMemoryHostPointerInfoEXT *)b;
    host_reg r;
    if (!hreg_find(hp->pHostPointer, &r) || (unsigned char *)hp->pHostPointer != r.cpu) {
        fprintf(stderr, "pvr_vk: host import of %p (%llu bytes): not a registered allocation\n", hp->pHostPointer,
                (unsigned long long)ai->allocationSize);
        return VK_ERROR_INVALID_EXTERNAL_HANDLE;
    }
    int fd = srvemu_import_fd(r.alloc, r.pq, r.fence, r.cpu, r.size, ai->allocationSize);
    if (fd < 0) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    VkMemoryAllocateInfo c = *ai;
    if (c.allocationSize < r.size) c.allocationSize = r.size;
    VkImportMemoryFdInfoKHR fi = { VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR, NULL, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, fd };
    if (prev) prev->pNext = b->pNext; else c.pNext = b->pNext;
    fi.pNext = c.pNext;
    c.pNext = &fi;
    VkResult res = h_next_AllocateMemory(d, &c, a, m);
    if (prev) prev->pNext = b;
    if (res != VK_SUCCESS) srvemu_close(fd);
    static int n;
    if (n++ < 20) fprintf(stderr, "pvr_vk: host import of allocation %x at %p (%llu of %llu bytes) as fd %d -> %d\n", r.alloc,
                          r.cpu, (unsigned long long)ai->allocationSize, (unsigned long long)r.size, fd, res);
    return res;
}
typedef struct si_rec { struct si_rec *next; VkImage img, twin; VkImageCreateInfo ci; VkExternalMemoryImageCreateInfo ext; VkDeviceMemory mem; VkDeviceSize off; int bound, tried; } si_rec;
static si_rec *g_si[256];
static SRWLOCK g_silock = SRWLOCK_INIT;
static PFN_vkBindImageMemory si_Bind; static PFN_vkBindImageMemory2 si_Bind2; static PFN_vkCreateImageView si_View; static PFN_vkDestroyImage si_Del;
static PFN_vkGetImageMemoryRequirements si_Req;
#define SIH(i) (((uintptr_t)(i) >> 4 ^ (uintptr_t)(i) >> 12) & 255)
static int si_kind(VkFormat f)
{
    switch (f) {
    case VK_FORMAT_R8G8B8A8_UNORM: case VK_FORMAT_A8B8G8R8_UNORM_PACK32: return 1;
    case VK_FORMAT_R8G8B8A8_SRGB: case VK_FORMAT_A8B8G8R8_SRGB_PACK32: return -1;
    case VK_FORMAT_B8G8R8A8_UNORM: return 2;
    case VK_FORMAT_B8G8R8A8_SRGB: return -2;
    default: return 0;
    }
}
static si_rec *si_find(VkImage i) { si_rec *r = g_si[SIH(i)]; while (r && r->img != i) r = r->next; return r; }
static void si_note(const VkImageCreateInfo *ci, VkImage img)
{
    if (!(ci->flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT) || !(ci->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) || !si_kind(ci->format) ||
        ci->sharingMode != VK_SHARING_MODE_EXCLUSIVE) return;
    si_rec *r = calloc(1, sizeof(*r));
    if (!r) return;
    r->img = img; r->ci = *ci; r->ci.pNext = NULL;
    for (const VkBaseInStructure *b = ci->pNext; b; b = b->pNext) {
        if (b->sType == VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO) { r->ext = *(const VkExternalMemoryImageCreateInfo *)b; r->ext.pNext = NULL; }
        else if (b->sType != VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO) { free(r); return; }
    }
    AcquireSRWLockExclusive(&g_silock); r->next = g_si[SIH(img)]; g_si[SIH(img)] = r; ReleaseSRWLockExclusive(&g_silock);
}
static void si_bound(VkImage i, VkDeviceMemory m, VkDeviceSize o)
{
    AcquireSRWLockExclusive(&g_silock);
    si_rec *r = si_find(i);
    if (r) { r->mem = m; r->off = o; r->bound = 1; }
    ReleaseSRWLockExclusive(&g_silock);
}
static VKAPI_ATTR VkResult VKAPI_CALL s_Bind(VkDevice d, VkImage i, VkDeviceMemory m, VkDeviceSize o)
{
    VkResult r = si_Bind(d, i, m, o);
    if (r == VK_SUCCESS) si_bound(i, m, o);
    return r;
}
static VKAPI_ATTR VkResult VKAPI_CALL s_Bind2(VkDevice d, uint32_t n, const VkBindImageMemoryInfo *b)
{
    VkResult r = si_Bind2(d, n, b);
    for (uint32_t i = 0; r == VK_SUCCESS && i < n; i++) if (!b[i].pNext) si_bound(b[i].image, b[i].memory, b[i].memoryOffset);
    return r;
}
static VKAPI_ATTR void VKAPI_CALL s_Del(VkDevice d, VkImage i, const VkAllocationCallbacks *a)
{
    si_rec *r = NULL;
    if (i) {
        AcquireSRWLockExclusive(&g_silock);
        for (si_rec **p = &g_si[SIH(i)]; *p; p = &(*p)->next) if ((*p)->img == i) { r = *p; *p = r->next; break; }
        ReleaseSRWLockExclusive(&g_silock);
    }
    if (r && r->twin) si_Del(d, r->twin, NULL);
    free(r);
    si_Del(d, i, a);
}
static VKAPI_ATTR VkResult VKAPI_CALL s_View(VkDevice d, const VkImageViewCreateInfo *ci, const VkAllocationCallbacks *a, VkImageView *v)
{
    VkImageViewCreateInfo c = *ci;
    VkImageUsageFlags use = ~0u;
    for (const VkBaseInStructure *b = ci->pNext; b; b = b->pNext)
        if (b->sType == VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO) use = ((const VkImageViewUsageCreateInfo *)b)->usage;
    if (si_kind(ci->format) && (use & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)) {
        AcquireSRWLockExclusive(&g_silock);
        si_rec *r = si_find(ci->image);
        if (r && r->bound && si_kind(r->ci.format) == -si_kind(ci->format)) {
            if (!r->tried) {
                VkImageCreateInfo n = r->ci;
                VkImage t = VK_NULL_HANDLE;
                VkMemoryRequirements q0, q1;
                r->tried = 1;
                n.format = ci->format; n.flags |= VK_IMAGE_CREATE_ALIAS_BIT; n.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
                n.usage &= ~VK_IMAGE_USAGE_STORAGE_BIT;
                if (r->ext.handleTypes) n.pNext = &r->ext;
                if (h_next_CreateImage(d, &n, NULL, &t) == VK_SUCCESS) {
                    si_Req(d, r->img, &q0); si_Req(d, t, &q1);
                    if (q1.size == q0.size && q1.alignment == q0.alignment && si_Bind(d, t, r->mem, r->off) == VK_SUCCESS) r->twin = t;
                    else si_Del(d, t, NULL);
                }
                static LONG said;
                if (InterlockedIncrement(&said) <= 4) fprintf(stderr, "pvr_vk: %ux%u format %d drawn to as %d: %s\n", n.extent.width, n.extent.height, r->ci.format, ci->format, r->twin ? "second image" : "no second image");
            }
            if (r->twin) c.image = r->twin;
        }
        ReleaseSRWLockExclusive(&g_silock);
    }
    return si_View(d, &c, a, v);
}

static int push_mode(void)
{
    static int m = -1;
    if (m < 0) { const char *e = getenv("PVR_VK_PUSH"); m = e ? atoi(e) : 2; }
    return m;
}
static PFN_vkResetCommandPool h_RCP;
static VKAPI_ATTR VkResult VKAPI_CALL h_ResetCommandPool(VkDevice d, VkCommandPool p, VkCommandPoolResetFlags f)
{
    return h_RCP(d, p, f | VK_COMMAND_POOL_RESET_RELEASE_RESOURCES_BIT);
}

typedef struct { uint64_t h; int kind; VkImageCreateInfo ci; uint64_t size; unsigned type; } live_rec;
static live_rec g_live[8192];
static SRWLOCK g_livelock = SRWLOCK_INIT;
static unsigned g_liven[4], g_livegone[4], g_livemiss;
static PFN_vkCreateImage lv_CI; static PFN_vkDestroyImage lv_DI; static PFN_vkAllocateMemory lv_AM; static PFN_vkFreeMemory lv_FM;
static void live_report(void)
{
    static struct { live_rec r; int n; } t[64]; int nt = 0;
    fprintf(stderr, "pvr_vk: live: images %u - %u, big memory %u - %u, unknown destroyed %u\n", g_liven[1], g_livegone[1], g_liven[2], g_livegone[2], g_livemiss);
    for (int i = 0; i < 8192; i++) {
        live_rec *r = &g_live[i]; int k;
        if (!r->kind) continue;
        for (k = 0; k < nt; k++)
            if (t[k].r.kind == r->kind && t[k].r.size == r->size && t[k].r.type == r->type && t[k].r.ci.format == r->ci.format && t[k].r.ci.usage == r->ci.usage &&
                t[k].r.ci.flags == r->ci.flags && !memcmp(&t[k].r.ci.extent, &r->ci.extent, sizeof(VkExtent3D)) && t[k].r.ci.samples == r->ci.samples && t[k].r.ci.mipLevels == r->ci.mipLevels) break;
        if (k == nt) { if (nt == 64) continue; t[nt].r = *r; t[nt++].n = 0; }
        t[k].n++;
    }
    for (int k = 0; k < nt; k++) {
        const VkImageCreateInfo *c = &t[k].r.ci;
        if (t[k].n < 4) continue;
        if (t[k].r.kind == 2) fprintf(stderr, "pvr_vk:   %d x memory %llu type %u\n", t[k].n, (unsigned long long)t[k].r.size, t[k].r.type);
        else fprintf(stderr, "pvr_vk:   %d x image %ux%u format %d mips %u samples %d usage %x flags %x tiling %d\n", t[k].n, c->extent.width, c->extent.height, c->format, c->mipLevels, c->samples, c->usage, c->flags, c->tiling);
    }
}
static void live_add(int kind, uint64_t h, const VkImageCreateInfo *ci, uint64_t size, unsigned type)
{
    AcquireSRWLockExclusive(&g_livelock);
    for (int i = 0; i < 8192; i++) if (!g_live[i].kind) {
        memset(&g_live[i], 0, sizeof(g_live[i])); g_live[i].kind = kind; g_live[i].h = h; g_live[i].size = size; g_live[i].type = type; if (ci) g_live[i].ci = *ci; break; }
    if (++g_liven[kind] % 64 == 0 && kind == 1) live_report();
    ReleaseSRWLockExclusive(&g_livelock);
}
static void live_del(int kind, uint64_t h)
{
    if (!h) return;
    AcquireSRWLockExclusive(&g_livelock);
    int i = 0; while (i < 8192 && !(g_live[i].kind == kind && g_live[i].h == h)) i++;
    if (i < 8192) { g_live[i].kind = 0; g_livegone[kind]++; } else if (kind == 1) g_livemiss++;
    ReleaseSRWLockExclusive(&g_livelock);
}
static VKAPI_ATTR VkResult VKAPI_CALL live_CreateImage(VkDevice d, const VkImageCreateInfo *ci, const VkAllocationCallbacks *a, VkImage *o) { VkResult r = lv_CI(d, ci, a, o); if (!r) live_add(1, (uint64_t)*o, ci, 0, 0); return r; }
static VKAPI_ATTR void VKAPI_CALL live_DestroyImage(VkDevice d, VkImage i, const VkAllocationCallbacks *a) { live_del(1, (uint64_t)i); lv_DI(d, i, a); }
static VKAPI_ATTR VkResult VKAPI_CALL live_AllocateMemory(VkDevice d, const VkMemoryAllocateInfo *ai, const VkAllocationCallbacks *a, VkDeviceMemory *o) { VkResult r = lv_AM(d, ai, a, o); if (!r && ai->allocationSize >= 1 << 20) live_add(2, (uint64_t)*o, NULL, ai->allocationSize, ai->memoryTypeIndex); return r; }
static VKAPI_ATTR void VKAPI_CALL live_FreeMemory(VkDevice d, VkDeviceMemory m, const VkAllocationCallbacks *a) { live_del(2, (uint64_t)m); lv_FM(d, m, a); }

static PFN_vkVoidFunction host_fn2(VkDevice dev, const char *n)
{
#define SI(name, var, fn) if (!strcmp(n, name)) { if (!var) *(void **)&var = (void *)g_vgdpa(dev, name); \
        if (!si_Bind) si_Bind = (PFN_vkBindImageMemory)g_vgdpa(dev, "vkBindImageMemory"); \
        if (!si_Del) si_Del = (PFN_vkDestroyImage)g_vgdpa(dev, "vkDestroyImage"); \
        if (!si_Req) si_Req = (PFN_vkGetImageMemoryRequirements)g_vgdpa(dev, "vkGetImageMemoryRequirements"); \
        return var ? (PFN_vkVoidFunction)fn : NULL; }
    SI("vkBindImageMemory", si_Bind, s_Bind)
    SI("vkBindImageMemory2", si_Bind2, s_Bind2)
    SI("vkBindImageMemory2KHR", si_Bind2, s_Bind2)
    SI("vkCreateImageView", si_View, s_View)
    SI("vkDestroyImage", si_Del, s_Del)
    if (!strcmp(n, "vkGetMemoryHostPointerPropertiesEXT")) return (PFN_vkVoidFunction)h_GetMemoryHostPointerProperties;
    if (!strcmp(n, "vkCreateImage")) {
        if (!h_next_CreateImage) h_next_CreateImage = (PFN_vkCreateImage)tlog_fn(dev, n);
        return h_next_CreateImage ? (PFN_vkVoidFunction)h_CreateImage : NULL;
    }
    if (!strcmp(n, "vkCreateBuffer")) {
        if (!h_next_CreateBuffer) h_next_CreateBuffer = (PFN_vkCreateBuffer)(tlog_fn(dev, n) ? tlog_fn(dev, n) : g_vgdpa(dev, n));
        return h_next_CreateBuffer ? (PFN_vkVoidFunction)h_CreateBuffer : NULL;
    }
    if (!strcmp(n, "vkAllocateMemory")) {
        if (!h_next_AllocateMemory) h_next_AllocateMemory = (PFN_vkAllocateMemory)(tlog_fn(dev, n) ? tlog_fn(dev, n) : g_vgdpa(dev, n));
        return h_next_AllocateMemory ? (PFN_vkVoidFunction)h_AllocateMemory : NULL;
    }
    return NULL;
}

static PFN_vkVoidFunction host_fn(VkDevice dev, const char *n)
{
    static int on = -1;
    if (on < 0) on = getenv("PVR_VK_LIVE") != NULL;
    PFN_vkVoidFunction f = host_fn2(dev, n);
    if (push_mode() == 1 && !strcmp(n, "vkResetCommandPool")) { h_RCP = (PFN_vkResetCommandPool)(f ? f : g_vgdpa(dev, n)); return (PFN_vkVoidFunction)h_ResetCommandPool; }
#define LV(name, var, fn) if (on && !strcmp(n, name)) { *(void **)&var = (void *)(f ? f : g_vgdpa(dev, n)); return (PFN_vkVoidFunction)fn; }
    LV("vkCreateImage", lv_CI, live_CreateImage) LV("vkDestroyImage", lv_DI, live_DestroyImage)
    LV("vkAllocateMemory", lv_AM, live_AllocateMemory) LV("vkFreeMemory", lv_FM, live_FreeMemory)
    return f;
}

static VkResult wait_semaphores(PFN_vkWaitSemaphores f, VkDevice dev, const VkSemaphoreWaitInfo *wi, uint64_t ns)
{
    static __declspec(thread) HANDLE tm;
    LARGE_INTEGER q, t0, t;
    unsigned seen = srvemu_writes();
    VkResult r = f(dev, wi, 0);
    if (r != VK_TIMEOUT || !ns) return r;
    if (!tm && !(tm = CreateWaitableTimerExW(NULL, NULL, 2 , TIMER_ALL_ACCESS))) return f(dev, wi, ns);
    QueryPerformanceFrequency(&q);
    QueryPerformanceCounter(&t0);
    for (;;) {
        QueryPerformanceCounter(&t);
        uint64_t us = (uint64_t)(t.QuadPart - t0.QuadPart) * 1000000 / q.QuadPart;
        if (us >= ns / 1000) break;
        if (!srvemu_wait_writes(seen, 4)) {
            LARGE_INTEGER due;
            due.QuadPart = us < 50000 ? -5000 : -20000;
            if (!SetWaitableTimer(tm, &due, 0, NULL, NULL, FALSE) || WaitForSingleObject(tm, 100) != WAIT_OBJECT_0) Sleep(1);
        }
        seen = srvemu_writes();
        if ((r = f(dev, wi, 0)) != VK_TIMEOUT) break;
    }
    return r;
}
static VKAPI_ATTR VkResult VKAPI_CALL w_WaitSemaphores(VkDevice dev, const VkSemaphoreWaitInfo *wi, uint64_t ns)
{
    static PFN_vkWaitSemaphores f;
    if (!f) f = (PFN_vkWaitSemaphores)g_vgdpa(dev, "vkWaitSemaphores");
    if (!f) f = (PFN_vkWaitSemaphores)g_vgdpa(dev, "vkWaitSemaphoresKHR");
    return f ? wait_semaphores(f, dev, wi, ns) : VK_ERROR_DEVICE_LOST;
}

static PFN_vkVoidFunction wsi_fn(const char *n)
{
#define W(name, fn) if (!strcmp(n, name)) return (PFN_vkVoidFunction)fn;
    W("vkCreateInstance", w_CreateInstance)
    W("vkGetPhysicalDeviceProperties", w_GetPhysicalDeviceProperties)
    W("vkGetPhysicalDeviceProperties2", w_GetPhysicalDeviceProperties2)
    W("vkGetPhysicalDeviceProperties2KHR", w_GetPhysicalDeviceProperties2)
    W("vkGetPhysicalDeviceImageFormatProperties2", w_GetPhysicalDeviceImageFormatProperties2)
    W("vkGetPhysicalDeviceImageFormatProperties2KHR", w_GetPhysicalDeviceImageFormatProperties2)
    W("vkCreateDevice", w_CreateDevice)
    W("vkDestroyDevice", w_DestroyDevice)
    W("vkDestroyInstance", w_DestroyInstance)
    W("vkEnumerateInstanceExtensionProperties", w_EnumerateInstanceExtensionProperties)
    W("vkEnumerateDeviceExtensionProperties", w_EnumerateDeviceExtensionProperties)
    W("vkCreateWin32SurfaceKHR", w_CreateWin32SurfaceKHR)
    W("vkDestroySurfaceKHR", w_DestroySurfaceKHR)
    W("vkGetPhysicalDeviceSurfaceSupportKHR", w_GetPhysicalDeviceSurfaceSupportKHR)
    W("vkGetPhysicalDeviceWin32PresentationSupportKHR", w_GetPhysicalDeviceWin32PresentationSupportKHR)
    W("vkGetPhysicalDeviceSurfaceCapabilitiesKHR", w_GetPhysicalDeviceSurfaceCapabilitiesKHR)
    W("vkGetPhysicalDeviceSurfaceFormatsKHR", w_GetPhysicalDeviceSurfaceFormatsKHR)
    W("vkGetPhysicalDeviceSurfacePresentModesKHR", w_GetPhysicalDeviceSurfacePresentModesKHR)
    W("vkCreateSwapchainKHR", w_CreateSwapchainKHR)
    W("vkDestroySwapchainKHR", w_DestroySwapchainKHR)
    W("vkGetSwapchainImagesKHR", w_GetSwapchainImagesKHR)
    W("vkAcquireNextImageKHR", w_AcquireNextImageKHR)
    W("vkQueuePresentKHR", w_QueuePresentKHR)
    W("vkWaitSemaphores", w_WaitSemaphores)
    W("vkWaitSemaphoresKHR", w_WaitSemaphores)
    return NULL;
}

void *x64_callable(const char *name, void *f);
static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL w_GetDeviceProcAddr(VkDevice dev, const char *n)
{
    PFN_vkVoidFunction f = wsi_fn(n);
    if (f) return f;
    if (!strcmp(n, "vkGetDeviceProcAddr")) return (PFN_vkVoidFunction)w_GetDeviceProcAddr;
    if (dev && (f = host_fn(dev, n)) != NULL) return (PFN_vkVoidFunction)x64_callable(n, (void *)f);
    if (dev && (f = tlog_fn(dev, n)) != NULL) return f;
    f = g_vgdpa(dev, n);
    if (f && getenv("PVR_VK_PROCS")) {
        uintptr_t off; const char *m = elf_where((uintptr_t)f, &off);
        if (m) fprintf(stderr, "pvr_vk: proc %s = %s+0x%llx\n", n, m, (unsigned long long)off);
    }
    return (PFN_vkVoidFunction)x64_callable(n, (void *)f);
}

void *wsi_get_instance_proc(void *driver_gipa, void *instance, const char *name)
{
    if (!g_vgipa) {
        g_vgipa = (PFN_gipa_t)driver_gipa;
        v_vkCreateInstance = (PFN_vkCreateInstance)g_vgipa(NULL, "vkCreateInstance");
        v_vkEnumerateInstanceExtensionProperties = (PFN_vkEnumerateInstanceExtensionProperties)g_vgipa(NULL, "vkEnumerateInstanceExtensionProperties");
    }
    if (instance && !g_vgdpa) {
        VkInstance inst = (VkInstance)instance;
        g_inst = inst;
        g_vgdpa = (PFN_vkGetDeviceProcAddr)g_vgipa(inst, "vkGetDeviceProcAddr");
        v_vkCreateDevice = (PFN_vkCreateDevice)g_vgipa(inst, "vkCreateDevice");
        v_vkDestroyInstance = (PFN_vkDestroyInstance)g_vgipa(inst, "vkDestroyInstance");
        v_vkEnumerateDeviceExtensionProperties = (PFN_vkEnumerateDeviceExtensionProperties)g_vgipa(inst, "vkEnumerateDeviceExtensionProperties");
        i_vkGetPhysicalDeviceMemoryProperties = (PFN_vkGetPhysicalDeviceMemoryProperties)g_vgipa(inst, "vkGetPhysicalDeviceMemoryProperties");
        i_vkGetPhysicalDeviceQueueFamilyProperties = (PFN_vkGetPhysicalDeviceQueueFamilyProperties)g_vgipa(inst, "vkGetPhysicalDeviceQueueFamilyProperties");
        PFN_vkEnumeratePhysicalDevices ep = (PFN_vkEnumeratePhysicalDevices)g_vgipa(inst, "vkEnumeratePhysicalDevices");
        uint32_t n = 1;
        if (ep) ep(inst, &n, &g_pd);
    }
    PFN_vkVoidFunction f = wsi_fn(name);
    if (f) return (void *)f;
    if (!strcmp(name, "vkGetDeviceProcAddr")) return (void *)w_GetDeviceProcAddr;
    return (void *)g_vgipa((VkInstance)instance, name);
}
