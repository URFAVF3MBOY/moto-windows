#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <vulkan/vulkan.h>

#define GIPA(i, n) ((PFN_##n)gipa(i, #n))

int main(void)
{
    HMODULE m = LoadLibraryA("vulkan-1.dll");
    if (!m) { printf("no vulkan-1.dll\n"); return 1; }
    PFN_vkGetInstanceProcAddr gipa = (PFN_vkGetInstanceProcAddr)GetProcAddress(m, "vkGetInstanceProcAddr");
    VkApplicationInfo ai = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "vkcaps", 1, NULL, 0, VK_API_VERSION_1_1 };
    VkInstanceCreateInfo ci = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &ai };
    VkInstance inst;
    VkResult r = GIPA(NULL, vkCreateInstance)(&ci, NULL, &inst);
    if (r) { printf("vkCreateInstance %d\n", r); return 1; }
    uint32_t n = 1; VkPhysicalDevice pd;
    GIPA(inst, vkEnumeratePhysicalDevices)(inst, &n, &pd);
    if (!n) { printf("no device\n"); return 1; }
    VkPhysicalDeviceProperties p; GIPA(inst, vkGetPhysicalDeviceProperties)(pd, &p);
    printf("%s api %u.%u.%u vendor 0x%x device 0x%x driver 0x%x\n", p.deviceName, VK_VERSION_MAJOR(p.apiVersion),
           VK_VERSION_MINOR(p.apiVersion), VK_VERSION_PATCH(p.apiVersion), p.vendorID, p.deviceID, p.driverVersion);
    VkPhysicalDeviceFeatures f; GIPA(inst, vkGetPhysicalDeviceFeatures)(pd, &f);
    const VkBool32 *fb = (const VkBool32 *)&f;
    static const char *fn[] = { "robustBufferAccess", "fullDrawIndexUint32", "imageCubeArray", "independentBlend",
        "geometryShader", "tessellationShader", "sampleRateShading", "dualSrcBlend", "logicOp", "multiDrawIndirect",
        "drawIndirectFirstInstance", "depthClamp", "depthBiasClamp", "fillModeNonSolid", "depthBounds", "wideLines",
        "largePoints", "alphaToOne", "multiViewport", "samplerAnisotropy", "textureCompressionETC2",
        "textureCompressionASTC_LDR", "textureCompressionBC", "occlusionQueryPrecise", "pipelineStatisticsQuery",
        "vertexPipelineStoresAndAtomics", "fragmentStoresAndAtomics", "shaderTessellationAndGeometryPointSize",
        "shaderImageGatherExtended", "shaderStorageImageExtendedFormats", "shaderStorageImageMultisample",
        "shaderStorageImageReadWithoutFormat", "shaderStorageImageWriteWithoutFormat",
        "shaderUniformBufferArrayDynamicIndexing", "shaderSampledImageArrayDynamicIndexing",
        "shaderStorageBufferArrayDynamicIndexing", "shaderStorageImageArrayDynamicIndexing", "shaderClipDistance",
        "shaderCullDistance", "shaderFloat64", "shaderInt64", "shaderInt16", "shaderResourceResidency",
        "shaderResourceMinLod", "sparseBinding" };
    printf("features off:");
    for (int i = 0; i < (int)(sizeof fn / sizeof fn[0]); i++) if (!fb[i]) printf(" %s", fn[i]);
    printf("\n");
    VkPhysicalDeviceLimits *l = &p.limits;
    printf("standardSampleLocations %u  maxPerStageDescriptorUniformBuffers %u  maxPerStageDescriptorStorageBuffers %u\n"
           "maxVertexOutputComponents %u  maxFragmentInputComponents %u  maxUniformBufferRange %u  maxVertexInputAttributes %u\n"
           "maxColorAttachments %u  maxImageDimension2D %u  maxSamplerAnisotropy %.0f  framebufferColorSampleCounts 0x%x\n"
           "maxComputeSharedMemorySize %u  maxComputeWorkGroupInvocations %u  maxDescriptorSetUniformBuffersDynamic %u\n",
           l->standardSampleLocations, l->maxPerStageDescriptorUniformBuffers, l->maxPerStageDescriptorStorageBuffers,
           l->maxVertexOutputComponents, l->maxFragmentInputComponents, l->maxUniformBufferRange,
           l->maxVertexInputAttributes, l->maxColorAttachments, l->maxImageDimension2D, l->maxSamplerAnisotropy,
           l->framebufferColorSampleCounts, l->maxComputeSharedMemorySize, l->maxComputeWorkGroupInvocations,
           l->maxDescriptorSetUniformBuffersDynamic);
    printf("per stage: samplers %u sampled images %u storage images %u resources %u  sets %u  set: samplers %u images %u storage buffers %u storage images %u\n",
           l->maxPerStageDescriptorSamplers, l->maxPerStageDescriptorSampledImages, l->maxPerStageDescriptorStorageImages,
           l->maxPerStageResources, l->maxBoundDescriptorSets, l->maxDescriptorSetSamplers, l->maxDescriptorSetSampledImages,
           l->maxDescriptorSetStorageBuffers, l->maxDescriptorSetStorageImages);
    printf("align: storage buffer %u uniform buffer %u texel buffer %u  texel buffer elements %u  storage buffer range %u\n",
           (unsigned)l->minStorageBufferOffsetAlignment, (unsigned)l->minUniformBufferOffsetAlignment,
           (unsigned)l->minTexelBufferOffsetAlignment, l->maxTexelBufferElements, l->maxStorageBufferRange);
    printf("compute: groups %u %u %u size %u %u %u  gather offset %d..%u  layers %u  3D %u  frag outputs %u combined %u\n",
           l->maxComputeWorkGroupCount[0], l->maxComputeWorkGroupCount[1], l->maxComputeWorkGroupCount[2],
           l->maxComputeWorkGroupSize[0], l->maxComputeWorkGroupSize[1], l->maxComputeWorkGroupSize[2],
           l->minTexelGatherOffset, l->maxTexelGatherOffset, l->maxImageArrayLayers, l->maxImageDimension3D,
           l->maxFragmentOutputAttachments, l->maxFragmentCombinedOutputResources);
    printf("tess: level %u patch %u in %u out %u patch out %u total %u eval in %u out %u; gs: inv %u in %u out %u verts %u total %u\n",
           l->maxTessellationGenerationLevel, l->maxTessellationPatchSize, l->maxTessellationControlPerVertexInputComponents,
           l->maxTessellationControlPerVertexOutputComponents, l->maxTessellationControlPerPatchOutputComponents,
           l->maxTessellationControlTotalOutputComponents, l->maxTessellationEvaluationInputComponents,
           l->maxTessellationEvaluationOutputComponents, l->maxGeometryShaderInvocations, l->maxGeometryInputComponents,
           l->maxGeometryOutputComponents, l->maxGeometryOutputVertices, l->maxGeometryTotalOutputComponents);
    {
        VkPhysicalDeviceLineRasterizationFeaturesEXT lr = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_LINE_RASTERIZATION_FEATURES_EXT };
        VkPhysicalDeviceFeatures2 f2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &lr };
        PFN_vkGetPhysicalDeviceFeatures2 gf2 = GIPA(inst, vkGetPhysicalDeviceFeatures2);
        if (gf2) gf2(pd, &f2);
        printf("lines: rectangular %u bresenham %u smooth %u stippled %u/%u/%u\n", lr.rectangularLines, lr.bresenhamLines,
               lr.smoothLines, lr.stippledRectangularLines, lr.stippledBresenhamLines, lr.stippledSmoothLines);
    }
    uint32_t ne = 0;
    GIPA(inst, vkEnumerateDeviceExtensionProperties)(pd, NULL, &ne, NULL);
    static VkExtensionProperties ex[512];
    if (ne > 512) ne = 512;
    GIPA(inst, vkEnumerateDeviceExtensionProperties)(pd, NULL, &ne, ex);
    printf("%u device extensions:", ne);
    for (uint32_t i = 0; i < ne; i++) printf(" %s", ex[i].extensionName);
    printf("\n");
    static const struct { VkFormat f; const char *n; } fm[] = {
        { VK_FORMAT_D24_UNORM_S8_UINT, "D24S8" }, { VK_FORMAT_D32_SFLOAT_S8_UINT, "D32S8" },
        { VK_FORMAT_D16_UNORM, "D16" }, { VK_FORMAT_D32_SFLOAT, "D32F" }, { VK_FORMAT_S8_UINT, "S8" },
        { VK_FORMAT_R8G8B8A8_UNORM, "RGBA8" }, { VK_FORMAT_B8G8R8A8_UNORM, "BGRA8" },
        { VK_FORMAT_R16G16B16A16_SFLOAT, "RGBA16F" }, { VK_FORMAT_R8G8B8_UNORM, "RGB8" },
        { VK_FORMAT_R32_UINT, "R32U" }, { VK_FORMAT_R32_SFLOAT, "R32F" }, { VK_FORMAT_R32G32B32A32_SFLOAT, "RGBA32F" }, { VK_FORMAT_R32G32B32_SFLOAT, "RGB32F" },
        { VK_FORMAT_B10G11R11_UFLOAT_PACK32, "R11G11B10" }, { VK_FORMAT_A2B10G10R10_UNORM_PACK32, "RGB10A2" }, { VK_FORMAT_R8_UNORM, "R8" },
        { VK_FORMAT_R16_SFLOAT, "R16F" }, { VK_FORMAT_R8G8_UNORM, "RG8" }, { VK_FORMAT_R16_UNORM, "R16" } };
    for (int i = 0; i < (int)(sizeof fm / sizeof fm[0]); i++) {
        VkFormatProperties fp; GIPA(inst, vkGetPhysicalDeviceFormatProperties)(pd, fm[i].f, &fp);
        printf("format %-8s optimal 0x%05x linear 0x%05x buffer 0x%05x\n", fm[i].n, fp.optimalTilingFeatures,
               fp.linearTilingFeatures, fp.bufferFeatures);
    }
    return 0;
}
