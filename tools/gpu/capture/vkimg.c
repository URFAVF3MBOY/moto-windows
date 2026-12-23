/*
 * vkimg: one transfer operation on a 64x64 optimal-tiling image, to find which image transfer hangs the transfer
 * data master (TDM). Edge's first job through ANGLE is such a 64x64 image transfer and it never completes.
 *   vkimg <clear|b2i|i2i|blit|i2b|edge> [rgba|bgra] [usage hex] [flags hex]
 * "edge" is what Edge's ANGLE does first: upload into one image, then copy it into another, in one command buffer
 * (BGRA, usage 0x97, VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT).
 * Runs on the universal queue (family 0) like ANGLE, waits 3 s for the fence, then reads the image back through a
 * second job (copy to a host-visible buffer) and prints the first pixels.
 * SPDX-License-Identifier: MIT
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "vkload.h"

#define CK(x) do { VkResult r_ = (x); if (r_ != VK_SUCCESS) { printf("%s -> %d\n", #x, r_); return 1; } } while (0)
#define W 64
#define H 64

static VkDevice dev;
static VkPhysicalDeviceMemoryProperties mp;
static VkImageUsageFlags g_usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                                   VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
static VkImageCreateFlags g_flags;
static PFN_vkCmdClearColorImage pClear;
static PFN_vkCmdPipelineBarrier pBarrier;
static PFN_vkCmdCopyBufferToImage pB2I;
static PFN_vkCmdCopyImage pI2I;
static PFN_vkCmdBlitImage pBlit;

static uint32_t mem_type(uint32_t bits, VkMemoryPropertyFlags want)
{
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
        if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want) return i;
    return ~0u;
}
static int make_buffer(VkBuffer *buf, uint32_t **cpu)
{
    VkBufferCreateInfo bci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, W * H * 4,
                               VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT };
    CK(vkCreateBuffer(dev, &bci, NULL, buf));
    VkMemoryRequirements mr;
    vkGetBufferMemoryRequirements(dev, *buf, &mr);
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, mr.size,
                                 mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) };
    VkDeviceMemory mem;
    CK(vkAllocateMemory(dev, &mai, NULL, &mem));
    CK(vkBindBufferMemory(dev, *buf, mem, 0));
    CK(vkMapMemory(dev, mem, 0, W * H * 4, 0, (void **)cpu));
    return 0;
}
static int make_image(VkFormat f, VkImage *img)
{
    VkImageCreateInfo ici = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, g_flags, VK_IMAGE_TYPE_2D, f, { W, H, 1 }, 1, 1,
                              VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_OPTIMAL, g_usage, VK_SHARING_MODE_EXCLUSIVE, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED };
    CK(vkCreateImage(dev, &ici, NULL, img));
    VkMemoryRequirements mr;
    vkGetImageMemoryRequirements(dev, *img, &mr);
    uint32_t t = mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, mr.size, t != ~0u ? t : mem_type(mr.memoryTypeBits, 0) };
    VkDeviceMemory mem;
    CK(vkAllocateMemory(dev, &mai, NULL, &mem));
    CK(vkBindImageMemory(dev, *img, mem, 0));
    return 0;
}
static void barrier(VkCommandBuffer cb, VkImage img, VkImageLayout from, VkImageLayout to)
{
    VkImageMemoryBarrier b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, VK_ACCESS_TRANSFER_WRITE_BIT,
                               VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, from, to,
                               VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, img, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    pBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
}
static int run(VkQueue q, VkCommandBuffer cb, const char *what)
{
    CK(vkEndCommandBuffer(cb));
    VkFenceCreateInfo fci = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkFence fence;
    CK(vkCreateFence(dev, &fci, NULL, &fence));
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &cb };
    CK(vkQueueSubmit(q, 1, &si, fence));
    VkResult r = vkWaitForFences(dev, 1, &fence, VK_TRUE, 3000000000ull);
    printf("%s: fence wait -> %d\n", what, r);
    return r != VK_SUCCESS;
}

int main(int argc, char **argv)
{
    const char *op = argc > 1 ? argv[1] : "clear";
    int edge = !strcmp(op, "edge");
    VkFormat f = (argc > 2 && !strcmp(argv[2], "bgra")) || (edge && argc <= 2) ? VK_FORMAT_B8G8R8A8_UNORM : VK_FORMAT_R8G8B8A8_UNORM;
    if (edge) { g_usage = 0x97; g_flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT; }
    if (argc > 3) g_usage = strtoul(argv[3], NULL, 16);
    if (argc > 4) g_flags = strtoul(argv[4], NULL, 16);
    if (!vkload_init()) return 1;
    VkInstance inst;
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "vkimg", 1, NULL, 0, VK_API_VERSION_1_1 };
    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app };
    CK(vkCreateInstance(&ici, NULL, &inst));
    vkload_instance(inst);
    pClear = (PFN_vkCmdClearColorImage)vkl_gipa(inst, "vkCmdClearColorImage");
    pBarrier = (PFN_vkCmdPipelineBarrier)vkl_gipa(inst, "vkCmdPipelineBarrier");
    pB2I = (PFN_vkCmdCopyBufferToImage)vkl_gipa(inst, "vkCmdCopyBufferToImage");
    pI2I = (PFN_vkCmdCopyImage)vkl_gipa(inst, "vkCmdCopyImage");
    pBlit = (PFN_vkCmdBlitImage)vkl_gipa(inst, "vkCmdBlitImage");
    uint32_t n = 1;
    VkPhysicalDevice pd;
    VkResult r = vkEnumeratePhysicalDevices(inst, &n, &pd);
    if (r != VK_SUCCESS && r != VK_INCOMPLETE) return 1;
    vkGetPhysicalDeviceMemoryProperties(pd, &mp);
    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, 0, 1, &prio };
    VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, NULL, 0, 1, &qci };
    CK(vkCreateDevice(pd, &dci, NULL, &dev));
    VkQueue q;
    vkGetDeviceQueue(dev, 0, 0, &q);

    VkBuffer buf;
    uint32_t *px;
    VkImage img, img2;
    if (make_buffer(&buf, &px) || make_image(f, &img) || make_image(f, &img2)) return 1;
    for (uint32_t i = 0; i < W * H; i++) px[i] = 0xff000000u | i;

    VkCommandPoolCreateInfo cpi = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, 0, 0 };
    VkCommandPool cp;
    CK(vkCreateCommandPool(dev, &cpi, NULL, &cp));
    VkCommandBufferAllocateInfo cbai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, cp, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 2 };
    VkCommandBuffer cb[2];
    CK(vkAllocateCommandBuffers(dev, &cbai, cb));
    VkCommandBufferBeginInfo cbbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    VkImageSubresourceLayers sl = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
    VkImageSubresourceRange sr = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    VkBufferImageCopy bic = { 0, 0, 0, sl, { 0, 0, 0 }, { W, H, 1 } };
    VkClearColorValue cc = { .float32 = { 1.0f, 0.5f, 0.0f, 1.0f } };

    CK(vkBeginCommandBuffer(cb[0], &cbbi));
    barrier(cb[0], img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    if (!strcmp(op, "clear")) pClear(cb[0], img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &cc, 1, &sr);
    else if (!strcmp(op, "b2i")) pB2I(cb[0], buf, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bic);
    else if (edge) {
        VkImageCopy ic = { sl, { 0, 0, 0 }, sl, { 0, 0, 0 }, { W, H, 1 } };
        barrier(cb[0], img2, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        pB2I(cb[0], buf, img2, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bic);
        barrier(cb[0], img2, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        if (getenv("VKIMG_SPLIT")) {
            if (run(q, cb[0], "upload")) return 2;
            VkCommandBuffer c2;
            cbai.commandBufferCount = 1;
            CK(vkAllocateCommandBuffers(dev, &cbai, &c2));
            CK(vkBeginCommandBuffer(c2, &cbbi));
            cb[0] = c2;
            barrier(cb[0], img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        }
        pI2I(cb[0], img2, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &ic);
    } else if (!strcmp(op, "i2i") || !strcmp(op, "blit")) {
        barrier(cb[0], img2, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        if (op[0] == 'i') {
            VkImageCopy ic = { sl, { 0, 0, 0 }, sl, { 0, 0, 0 }, { W, H, 1 } };
            pI2I(cb[0], img2, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &ic);
        } else {
            VkImageBlit ib = { sl, { { 0, 0, 0 }, { W, H, 1 } }, sl, { { 0, 0, 0 }, { W, H, 1 } } };
            pBlit(cb[0], img2, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &ib, VK_FILTER_NEAREST);
        }
    }
    barrier(cb[0], img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    if (run(q, cb[0], op)) return 2;

    memset(px, 0x55, W * H * 4);
    CK(vkBeginCommandBuffer(cb[1], &cbbi));
    vkCmdCopyImageToBuffer(cb[1], img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buf, 1, &bic);
    if (run(q, cb[1], "readback")) return 3;
    printf("pixels: %08x %08x %08x %08x ... %08x\n", px[0], px[1], px[2], px[3], px[W * H - 1]);
    return 0;
}
