/*
 * vkwin: draws a turning triangle into a window through Vulkan and VK_KHR_win32_surface / VK_KHR_swapchain (the
 * PowerVR ICD's window support), printing frames per second. Many instances keep the GPU busy (Task Manager).
 *   vkwin.exe [seconds (10)] [instances (1)]     win.vert.spv / win.frag.spv next to it
 *   ANDLOAD_ICD=<pvr_vk.dll>: use the ICD directly instead of the Vulkan loader (vulkan-1.dll)
 * SPDX-License-Identifier: MIT
 */
#define VK_USE_PLATFORM_WIN32_KHR
#define VK_NO_PROTOTYPES
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <vulkan/vulkan.h>

#define FNS(X) X(vkCreateInstance) X(vkEnumeratePhysicalDevices) X(vkCreateDevice) X(vkGetDeviceQueue) \
    X(vkCreateWin32SurfaceKHR) X(vkGetPhysicalDeviceSurfaceCapabilitiesKHR) X(vkGetPhysicalDeviceSurfaceFormatsKHR) \
    X(vkCreateSwapchainKHR) X(vkGetSwapchainImagesKHR) X(vkAcquireNextImageKHR) X(vkQueuePresentKHR) \
    X(vkCreateImageView) X(vkCreateRenderPass) X(vkCreateFramebuffer) X(vkCreateShaderModule) X(vkCreatePipelineLayout) \
    X(vkCreateGraphicsPipelines) X(vkCreateCommandPool) X(vkAllocateCommandBuffers) X(vkBeginCommandBuffer) \
    X(vkEndCommandBuffer) X(vkCmdBeginRenderPass) X(vkCmdEndRenderPass) X(vkCmdBindPipeline) X(vkCmdPushConstants) \
    X(vkCmdDraw) X(vkQueueSubmit) X(vkCreateSemaphore) X(vkCreateFence) X(vkWaitForFences) X(vkResetFences) \
    X(vkResetCommandBuffer) X(vkDeviceWaitIdle)
#define DECL(f) static PFN_##f f;
FNS(DECL)
#define CK(x) do { VkResult r_ = (x); if (r_ < 0) { printf("%s -> %d\n", #x, r_); return 1; } } while (0)

static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_CLOSE) { PostQuitMessage(0); return 0; }
    return DefWindowProcA(h, m, w, l);
}
static uint32_t *spv(const char *path, size_t *n)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); *n = (size_t)ftell(f); fseek(f, 0, SEEK_SET);
    uint32_t *p = malloc(*n);
    fread(p, 1, *n, f); fclose(f);
    return p;
}

int main(int argc, char **argv)
{
    double secs = argc > 1 ? atof(argv[1]) : 10.0;
    float instances = argc > 2 ? (float)atof(argv[2]) : 1.0f;
    setvbuf(stdout, NULL, _IONBF, 0);
    const char *icd = getenv("ANDLOAD_ICD");
    HMODULE lib = LoadLibraryA(icd ? icd : "vulkan-1.dll");
    if (!lib) { printf("LoadLibrary %s failed\n", icd ? icd : "vulkan-1.dll"); return 1; }
    PFN_vkGetInstanceProcAddr gipa = (PFN_vkGetInstanceProcAddr)GetProcAddress(lib, icd ? "vk_icdGetInstanceProcAddr" : "vkGetInstanceProcAddr");
    vkCreateInstance = (PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance");

    WNDCLASSA wc = { 0 };
    wc.lpfnWndProc = wndproc; wc.hInstance = GetModuleHandleA(NULL); wc.lpszClassName = "vkwin";
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    RegisterClassA(&wc);
    HWND hwnd = CreateWindowA("vkwin", "vkwin (PowerVR Vulkan)", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 40, 40, 640, 640, NULL, NULL, wc.hInstance, NULL);

    const char *iext[] = { VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_WIN32_SURFACE_EXTENSION_NAME };
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "vkwin", 1, NULL, 0, VK_API_VERSION_1_1 };
    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app, 0, NULL, 2, iext };
    VkInstance inst;
    CK(vkCreateInstance(&ici, NULL, &inst));
#define LOAD(f) if (!f) f = (PFN_##f)gipa(inst, #f);
    FNS(LOAD)
    uint32_t n = 1;
    VkPhysicalDevice pd;
    CK(vkEnumeratePhysicalDevices(inst, &n, &pd));
    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, 0, 1, &prio };
    const char *dext[] = { VK_KHR_SWAPCHAIN_EXTENSION_NAME };
    VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, NULL, 0, 1, &qci, 0, NULL, 1, dext, NULL };
    VkDevice dev;
    CK(vkCreateDevice(pd, &dci, NULL, &dev));
    VkQueue q;
    vkGetDeviceQueue(dev, 0, 0, &q);

    VkWin32SurfaceCreateInfoKHR sci = { VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR, NULL, 0, wc.hInstance, hwnd };
    VkSurfaceKHR surf;
    CK(vkCreateWin32SurfaceKHR(inst, &sci, NULL, &surf));
    VkSurfaceCapabilitiesKHR caps;
    CK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(pd, surf, &caps));
    VkSurfaceFormatKHR fmt;
    n = 1;
    vkGetPhysicalDeviceSurfaceFormatsKHR(pd, surf, &n, &fmt);
    VkExtent2D ext = caps.currentExtent;
    VkSwapchainCreateInfoKHR swci = { VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR, NULL, 0, surf, 2, fmt.format, fmt.colorSpace,
        ext, 1, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL,
        VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR, VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR, VK_PRESENT_MODE_FIFO_KHR, VK_TRUE, VK_NULL_HANDLE };
    VkSwapchainKHR sw;
    CK(vkCreateSwapchainKHR(dev, &swci, NULL, &sw));
    VkImage img[4];
    uint32_t nimg = 4;
    CK(vkGetSwapchainImagesKHR(dev, sw, &nimg, img));
    printf("window %ux%u, format %d, %u swapchain images\n", ext.width, ext.height, fmt.format, nimg);

    VkAttachmentDescription att = { 0, fmt.format, VK_SAMPLE_COUNT_1_BIT, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE,
        VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR };
    VkAttachmentReference ref = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkSubpassDescription sub = { 0, VK_PIPELINE_BIND_POINT_GRAPHICS, 0, NULL, 1, &ref };
    VkRenderPassCreateInfo rpci = { VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, NULL, 0, 1, &att, 1, &sub };
    VkRenderPass rp;
    CK(vkCreateRenderPass(dev, &rpci, NULL, &rp));
    VkFramebuffer fb[4];
    for (uint32_t i = 0; i < nimg; i++) {
        VkImageViewCreateInfo ivci = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, img[i], VK_IMAGE_VIEW_TYPE_2D, fmt.format,
            { 0 }, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
        VkImageView v;
        CK(vkCreateImageView(dev, &ivci, NULL, &v));
        VkFramebufferCreateInfo fbci = { VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, NULL, 0, rp, 1, &v, ext.width, ext.height, 1 };
        CK(vkCreateFramebuffer(dev, &fbci, NULL, &fb[i]));
    }
    size_t vs, fs;
    uint32_t *vsp = spv("win.vert.spv", &vs), *fsp = spv("win.frag.spv", &fs);
    if (!vsp || !fsp) { printf("no win.vert.spv / win.frag.spv\n"); return 1; }
    VkShaderModuleCreateInfo smci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, vs, vsp };
    VkShaderModule vm, fm;
    CK(vkCreateShaderModule(dev, &smci, NULL, &vm));
    smci.codeSize = fs; smci.pCode = fsp;
    CK(vkCreateShaderModule(dev, &smci, NULL, &fm));
    VkPushConstantRange pcr = { VK_SHADER_STAGE_VERTEX_BIT, 0, 8 };
    VkPipelineLayoutCreateInfo plci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 0, NULL, 1, &pcr };
    VkPipelineLayout pl;
    CK(vkCreatePipelineLayout(dev, &plci, NULL, &pl));
    VkPipelineShaderStageCreateInfo st[2] = {
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_VERTEX_BIT, vm, "main", NULL },
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fm, "main", NULL } };
    VkPipelineVertexInputStateCreateInfo vi = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
    VkViewport vp = { 0, 0, (float)ext.width, (float)ext.height, 0, 1 };
    VkRect2D sc = { { 0, 0 }, ext };
    VkPipelineViewportStateCreateInfo vps = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, NULL, 0, 1, &vp, 1, &sc };
    VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
    rs.cullMode = VK_CULL_MODE_NONE; rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, NULL, 0, VK_SAMPLE_COUNT_1_BIT };
    VkPipelineColorBlendAttachmentState cba = { 0 };
    cba.colorWriteMask = 0xf;
    VkPipelineColorBlendStateCreateInfo cb = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, NULL, 0, VK_FALSE, 0, 1, &cba };
    VkGraphicsPipelineCreateInfo gp = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, NULL, 0, 2, st, &vi, &ia, NULL, &vps, &rs, &ms, NULL, &cb, NULL, pl, rp, 0 };
    VkPipeline pipe;
    CK(vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gp, NULL, &pipe));

    VkCommandPoolCreateInfo cpci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, 0 };
    VkCommandPool pool;
    CK(vkCreateCommandPool(dev, &cpci, NULL, &pool));
    VkCommandBufferAllocateInfo cai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1 };
    VkCommandBuffer cmd;
    CK(vkAllocateCommandBuffers(dev, &cai, &cmd));
    VkSemaphoreCreateInfo semci = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
    VkSemaphore acq, done;
    CK(vkCreateSemaphore(dev, &semci, NULL, &acq));
    CK(vkCreateSemaphore(dev, &semci, NULL, &done));
    VkFenceCreateInfo fci = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, NULL, VK_FENCE_CREATE_SIGNALED_BIT };
    VkFence fence;
    CK(vkCreateFence(dev, &fci, NULL, &fence));

    LARGE_INTEGER freq, t0, t, last;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t0);
    last = t0;
    unsigned frames = 0, total = 0;
    for (;;) {
        MSG m;
        int quit = 0;
        while (PeekMessageA(&m, NULL, 0, 0, PM_REMOVE)) { if (m.message == WM_QUIT) quit = 1; TranslateMessage(&m); DispatchMessageA(&m); }
        QueryPerformanceCounter(&t);
        double el = (double)(t.QuadPart - t0.QuadPart) / freq.QuadPart;
        if (quit || el > secs) break;
        uint32_t idx;
        CK(vkAcquireNextImageKHR(dev, sw, UINT64_MAX, acq, VK_NULL_HANDLE, &idx));
        CK(vkWaitForFences(dev, 1, &fence, VK_TRUE, UINT64_MAX));
        CK(vkResetFences(dev, 1, &fence));
        vkResetCommandBuffer(cmd, 0);
        VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
        CK(vkBeginCommandBuffer(cmd, &bi));
        float g = 0.1f + 0.1f * (float)sin(el);
        VkClearValue clr = { { { 0.05f, g, 0.15f, 1.0f } } };
        VkRenderPassBeginInfo rpb = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, NULL, rp, fb[idx], { { 0, 0 }, ext }, 1, &clr };
        vkCmdBeginRenderPass(cmd, &rpb, VK_SUBPASS_CONTENTS_INLINE);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
        float pcv[2] = { (float)el, instances };
        vkCmdPushConstants(cmd, pl, VK_SHADER_STAGE_VERTEX_BIT, 0, 8, pcv);
        vkCmdDraw(cmd, 3, (uint32_t)instances, 0, 0);
        vkCmdEndRenderPass(cmd);
        CK(vkEndCommandBuffer(cmd));
        VkPipelineStageFlags ws = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 1, &acq, &ws, 1, &cmd, 1, &done };
        CK(vkQueueSubmit(q, 1, &si, fence));
        VkPresentInfoKHR pi = { VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, NULL, 1, &done, 1, &sw, &idx, NULL };
        VkResult pr = vkQueuePresentKHR(q, &pi);
        if (pr < 0) { printf("present -> %d\n", pr); break; }
        frames++; total++;
        if ((double)(t.QuadPart - last.QuadPart) / freq.QuadPart >= 1.0) {
            char title[96];
            snprintf(title, sizeof(title), "vkwin (PowerVR Vulkan) - %u fps", frames);
            SetWindowTextA(hwnd, title);
            printf("%.0f s: %u fps\n", el, frames);
            frames = 0; last = t;
        }
    }
    vkDeviceWaitIdle(dev);
    printf("vkwin: %u frames\n", total);
    return 0;
}
