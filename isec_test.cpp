#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
#include <string>

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>

static PFN_vkGetInstanceProcAddr gipa = NULL;
static PFN_vkGetDeviceProcAddr gdpa = NULL;
static VkInstance g_inst = VK_NULL_HANDLE;
static VkPhysicalDevice g_phys = VK_NULL_HANDLE;
static VkDevice g_dev = VK_NULL_HANDLE;
static PFN_vkGetPhysicalDeviceMemoryProperties2 g_getMemProps2 = NULL;
static int g_budgetExt = 0;

static void die(const char* msg, VkResult r) {
    fprintf(stderr, "FATAL: %s rc=%d\n", msg, (int)r);
    fflush(stderr);
    exit(1);
}

static void query_budget(const char* tag) {
    VkPhysicalDeviceMemoryProperties2 mp2;
    memset(&mp2, 0, sizeof(mp2));
    mp2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2;
    VkPhysicalDeviceMemoryBudgetPropertiesEXT b;
    memset(&b, 0, sizeof(b));
    b.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT;
    if (g_budgetExt) mp2.pNext = &b;
    g_getMemProps2(g_phys, &mp2);
    if (g_budgetExt) {
        printf("[BUDGET %s] heap0 usage=%llu budget=%llu heap1 usage=%llu budget=%llu\n", tag,
            (unsigned long long)b.heapUsage[0], (unsigned long long)b.heapBudget[0],
            (unsigned long long)b.heapUsage[1], (unsigned long long)b.heapBudget[1]);
    } else {
        printf("[BUDGET %s] budget ext unavailable\n", tag);
    }
    fflush(stdout);
}

static bool has_ext(const std::vector<VkExtensionProperties>& exts, const char* name) {
    for (const auto& e : exts) if (strcmp(e.extensionName, name) == 0) return true;
    return false;
}

struct BufferObj {
    VkBuffer buffer;
    VkDeviceMemory mem;
    VkDeviceAddress addr;
    VkDeviceSize size;
    void* mapped;
};

static uint32_t find_mem_type(const VkPhysicalDeviceMemoryProperties& mp, uint32_t bits, VkMemoryPropertyFlags want) {
    for (uint32_t i = 0; i < mp.memoryTypeCount; ++i) {
        if ((bits & (1u << i)) && ((mp.memoryTypes[i].propertyFlags & want) == want)) return i;
    }
    return UINT32_MAX;
}

static BufferObj create_buffer(VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags want, bool mapIt) {
    PFN_vkCreateBuffer pCreate = (PFN_vkCreateBuffer)gdpa(g_dev, "vkCreateBuffer");
    PFN_vkGetBufferMemoryRequirements pReq = (PFN_vkGetBufferMemoryRequirements)gdpa(g_dev, "vkGetBufferMemoryRequirements");
    PFN_vkAllocateMemory pAlloc = (PFN_vkAllocateMemory)gdpa(g_dev, "vkAllocateMemory");
    PFN_vkBindBufferMemory pBind = (PFN_vkBindBufferMemory)gdpa(g_dev, "vkBindBufferMemory");
    PFN_vkMapMemory pMap = (PFN_vkMapMemory)gdpa(g_dev, "vkMapMemory");
    PFN_vkGetBufferDeviceAddress pAddr = (PFN_vkGetBufferDeviceAddress)gdpa(g_dev, "vkGetBufferDeviceAddress");
    BufferObj out;
    memset(&out, 0, sizeof(out));
    VkBufferCreateInfo bci;
    memset(&bci, 0, sizeof(bci));
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size = size;
    bci.usage = usage;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VkResult r = pCreate(g_dev, &bci, NULL, &out.buffer);
    if (r != VK_SUCCESS) die("vkCreateBuffer", r);
    VkMemoryRequirements req;
    pReq(g_dev, out.buffer, &req);
    VkPhysicalDeviceMemoryProperties mp;
    VkPhysicalDeviceMemoryProperties2 mp2;
    memset(&mp2, 0, sizeof(mp2));
    mp2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2;
    g_getMemProps2(g_phys, &mp2);
    mp = mp2.memoryProperties;
    uint32_t typeIdx = find_mem_type(mp, req.memoryTypeBits, want);
    if (typeIdx == UINT32_MAX) {
        fprintf(stderr, "no memory type for bits=0x%x want=0x%x\n", req.memoryTypeBits, (unsigned)want);
        exit(1);
    }
    VkMemoryAllocateFlagsInfo flagsInfo;
    memset(&flagsInfo, 0, sizeof(flagsInfo));
    flagsInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO;
    flagsInfo.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
    VkMemoryAllocateInfo mai;
    memset(&mai, 0, sizeof(mai));
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.pNext = &flagsInfo;
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = typeIdx;
    r = pAlloc(g_dev, &mai, NULL, &out.mem);
    if (r != VK_SUCCESS) die("vkAllocateMemory", r);
    r = pBind(g_dev, out.buffer, out.mem, 0);
    if (r != VK_SUCCESS) die("vkBindBufferMemory", r);
    VkBufferDeviceAddressInfo bdai;
    memset(&bdai, 0, sizeof(bdai));
    bdai.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
    bdai.buffer = out.buffer;
    out.addr = pAddr(g_dev, &bdai);
    out.size = size;
    if (mapIt) {
        r = pMap(g_dev, out.mem, 0, VK_WHOLE_SIZE, 0, &out.mapped);
        if (r != VK_SUCCESS) die("vkMapMemory", r);
    }
    return out;
}

static std::vector<uint32_t> load_spv(const char* path) {
    FILE* f = NULL;
    if (fopen_s(&f, path, "rb") != 0 || !f) { fprintf(stderr, "cannot open %s\n", path); exit(1); }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    std::vector<uint32_t> out((size_t)n / 4);
    if (n > 0) fread(out.data(), 1, (size_t)n, f);
    fclose(f);
    return out;
}

int main(int argc, char** argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    uint32_t width = 1024, height = 1024;
    bool manyStages = false;
    if (argc >= 3) { width = (uint32_t)atoi(argv[1]); height = (uint32_t)atoi(argv[2]); }
    if (argc >= 4 && strcmp(argv[3], "many") == 0) manyStages = true;
    printf("vkrt_test %ux%u many=%d\n", width, height, (int)manyStages);
    fflush(stdout);

    HMODULE vk = LoadLibraryA("vulkan-1.dll");
    if (!vk) { fprintf(stderr, "cannot load vulkan-1.dll\n"); return 1; }
    gipa = (PFN_vkGetInstanceProcAddr)GetProcAddress(vk, "vkGetInstanceProcAddr");

    PFN_vkCreateInstance pCreateInstance = (PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance");
    VkApplicationInfo ai;
    memset(&ai, 0, sizeof(ai));
    ai.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    ai.pApplicationName = "vkrt_test";
    ai.applicationVersion = 1;
    ai.pEngineName = "vkrt_test";
    ai.engineVersion = 1;
    ai.apiVersion = VK_API_VERSION_1_2;
    VkInstanceCreateInfo ici;
    memset(&ici, 0, sizeof(ici));
    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &ai;
    VkResult r = pCreateInstance(&ici, NULL, &g_inst);
    if (r != VK_SUCCESS) die("vkCreateInstance", r);
    gdpa = (PFN_vkGetDeviceProcAddr)gipa(g_inst, "vkGetDeviceProcAddr");

    PFN_vkEnumeratePhysicalDevices pEnumPhys = (PFN_vkEnumeratePhysicalDevices)gipa(g_inst, "vkEnumeratePhysicalDevices");
    uint32_t nphys = 0;
    pEnumPhys(g_inst, &nphys, NULL);
    std::vector<VkPhysicalDevice> phys(nphys);
    pEnumPhys(g_inst, &nphys, phys.data());
    if (nphys == 0) { fprintf(stderr, "no physical devices\n"); return 1; }
    g_phys = phys[0];

    PFN_vkGetPhysicalDeviceProperties2 pGetProps2 = (PFN_vkGetPhysicalDeviceProperties2)gipa(g_inst, "vkGetPhysicalDeviceProperties2");
    g_getMemProps2 = (PFN_vkGetPhysicalDeviceMemoryProperties2)gipa(g_inst, "vkGetPhysicalDeviceMemoryProperties2");
    g_budgetExt = 1;

    VkPhysicalDeviceAccelerationStructurePropertiesKHR asProps;
    memset(&asProps, 0, sizeof(asProps));
    asProps.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR;
    VkPhysicalDeviceRayTracingPipelinePropertiesKHR rtProps;
    memset(&rtProps, 0, sizeof(rtProps));
    rtProps.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_PROPERTIES_KHR;
    VkPhysicalDeviceProperties2 p2;
    memset(&p2, 0, sizeof(p2));
    p2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    p2.pNext = &asProps;
    asProps.pNext = &rtProps;
    pGetProps2(g_phys, &p2);
    printf("GPU: %s api=%u.%u.%u scratchAlign=%u handleSize=%u handleAlign=%u baseAlign=%u\n",
        p2.properties.deviceName,
        VK_API_VERSION_MAJOR(p2.properties.apiVersion), VK_API_VERSION_MINOR(p2.properties.apiVersion), VK_API_VERSION_PATCH(p2.properties.apiVersion),
        asProps.minAccelerationStructureScratchOffsetAlignment,
        rtProps.shaderGroupHandleSize, rtProps.shaderGroupHandleAlignment, rtProps.shaderGroupBaseAlignment);
    fflush(stdout);

    PFN_vkEnumerateDeviceExtensionProperties pEnumExt = (PFN_vkEnumerateDeviceExtensionProperties)gipa(g_inst, "vkEnumerateDeviceExtensionProperties");
    uint32_t next = 0;
    pEnumExt(g_phys, NULL, &next, NULL);
    std::vector<VkExtensionProperties> avail(next);
    pEnumExt(g_phys, NULL, &next, avail.data());
    const char* wanted[] = {
        "VK_KHR_acceleration_structure",
        "VK_KHR_ray_tracing_pipeline",
        "VK_KHR_deferred_host_operations",
        "VK_KHR_buffer_device_address",
        "VK_KHR_spirv_1_4",
        "VK_KHR_shader_float_controls",
        "VK_EXT_descriptor_indexing",
        "VK_KHR_pipeline_library",
        "VK_EXT_memory_budget",
    };
    std::vector<const char*> enabled;
    for (const char* w : wanted) {
        if (has_ext(avail, w)) enabled.push_back(w);
        else printf("missing ext: %s\n", w);
    }
    bool hasRT = has_ext(avail, "VK_KHR_acceleration_structure") && has_ext(avail, "VK_KHR_ray_tracing_pipeline");
    if (!hasRT) { fprintf(stderr, "RT extensions missing\n"); return 1; }

    PFN_vkGetPhysicalDeviceFeatures2 pGetFeat2 = (PFN_vkGetPhysicalDeviceFeatures2)gipa(g_inst, "vkGetPhysicalDeviceFeatures2");
    VkPhysicalDeviceAccelerationStructureFeaturesKHR asFeat;
    memset(&asFeat, 0, sizeof(asFeat));
    asFeat.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;
    VkPhysicalDeviceRayTracingPipelineFeaturesKHR rtFeat;
    memset(&rtFeat, 0, sizeof(rtFeat));
    rtFeat.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_FEATURES_KHR;
    VkPhysicalDeviceBufferDeviceAddressFeatures bdaFeat;
    memset(&bdaFeat, 0, sizeof(bdaFeat));
    bdaFeat.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES;
    VkPhysicalDeviceFeatures2 f2;
    memset(&f2, 0, sizeof(f2));
    f2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    f2.pNext = &asFeat;
    asFeat.pNext = &rtFeat;
    rtFeat.pNext = &bdaFeat;
    pGetFeat2(g_phys, &f2);
    printf("features: AS=%u RT=%u BDA=%u\n", asFeat.accelerationStructure, rtFeat.rayTracingPipeline, bdaFeat.bufferDeviceAddress);
    if (!asFeat.accelerationStructure || !rtFeat.rayTracingPipeline || !bdaFeat.bufferDeviceAddress) {
        fprintf(stderr, "required features missing\n"); return 1;
    }

    PFN_vkGetPhysicalDeviceQueueFamilyProperties pGetQF = (PFN_vkGetPhysicalDeviceQueueFamilyProperties)gipa(g_inst, "vkGetPhysicalDeviceQueueFamilyProperties");
    uint32_t nqf = 0;
    pGetQF(g_phys, &nqf, NULL);
    std::vector<VkQueueFamilyProperties> qfs(nqf);
    pGetQF(g_phys, &nqf, qfs.data());
    uint32_t qfi = UINT32_MAX;
    for (uint32_t i = 0; i < nqf; ++i) if (qfs[i].queueFlags & VK_QUEUE_COMPUTE_BIT) { qfi = i; break; }
    if (qfi == UINT32_MAX) { fprintf(stderr, "no compute queue\n"); return 1; }

    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci;
    memset(&qci, 0, sizeof(qci));
    qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qci.queueFamilyIndex = qfi;
    qci.queueCount = 1;
    qci.pQueuePriorities = &prio;
    VkDeviceCreateInfo dci;
    memset(&dci, 0, sizeof(dci));
    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.pNext = &f2;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = (uint32_t)enabled.size();
    dci.ppEnabledExtensionNames = enabled.data();
    PFN_vkCreateDevice pCreateDevice = (PFN_vkCreateDevice)gipa(g_inst, "vkCreateDevice");
    r = pCreateDevice(g_phys, &dci, NULL, &g_dev);
    if (r != VK_SUCCESS) die("vkCreateDevice", r);
    printf("device created with %u extensions\n", (unsigned)enabled.size());
    fflush(stdout);

#define DFN(name) PFN_##name name = (PFN_##name)gdpa(g_dev, #name)
    DFN(vkGetDeviceQueue);
    DFN(vkCreateCommandPool);
    DFN(vkAllocateCommandBuffers);
    DFN(vkBeginCommandBuffer);
    DFN(vkEndCommandBuffer);
    DFN(vkCmdBuildAccelerationStructuresKHR);
    DFN(vkCmdPipelineBarrier);
    DFN(vkCreateAccelerationStructureKHR);
    DFN(vkGetAccelerationStructureBuildSizesKHR);
    DFN(vkGetAccelerationStructureDeviceAddressKHR);
    DFN(vkCreateShaderModule);
    DFN(vkCreateDescriptorSetLayout);
    DFN(vkCreatePipelineLayout);
    DFN(vkCreateDescriptorPool);
    DFN(vkAllocateDescriptorSets);
    DFN(vkUpdateDescriptorSets);
    DFN(vkCreateRayTracingPipelinesKHR);
    DFN(vkGetRayTracingShaderGroupHandlesKHR);
    DFN(vkCmdTraceRaysKHR);

    DFN(vkGetRayTracingShaderGroupStackSizeKHR);
    DFN(vkCmdBindPipeline);
    DFN(vkCmdBindDescriptorSets);
    DFN(vkQueueSubmit);
    DFN(vkQueueWaitIdle);
    DFN(vkCreateFence);
    DFN(vkWaitForFences);
#undef DFN

    VkQueue queue = VK_NULL_HANDLE;
    vkGetDeviceQueue(g_dev, qfi, 0, &queue);
    if (!queue) { fprintf(stderr, "no queue\n"); return 1; }

    query_budget("start");

    VkCommandPoolCreateInfo cpci;
    memset(&cpci, 0, sizeof(cpci));
    cpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cpci.queueFamilyIndex = qfi;
    VkCommandPool cmdPool = VK_NULL_HANDLE;
    r = vkCreateCommandPool(g_dev, &cpci, NULL, &cmdPool);
    if (r != VK_SUCCESS) die("vkCreateCommandPool", r);
    VkCommandBufferAllocateInfo cbai;
    memset(&cbai, 0, sizeof(cbai));
    cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cbai.commandPool = cmdPool;
    cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = 1;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    r = vkAllocateCommandBuffers(g_dev, &cbai, &cmd);
    if (r != VK_SUCCESS) die("vkAllocateCommandBuffers", r);

    // host-visible geometry buffers
    float verts[9] = { -1.0f, -1.0f, 2.0f,  1.0f, -1.0f, 2.0f,  0.0f, 1.0f, 2.0f };
    BufferObj vbuf = create_buffer(sizeof(verts),
        VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, true);
    memcpy(vbuf.mapped, verts, sizeof(verts));

    BufferObj ibuf = create_buffer(sizeof(VkAccelerationStructureInstanceKHR),
        VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, true);
    memset(ibuf.mapped, 0, sizeof(VkAccelerationStructureInstanceKHR));

    // BLAS build info and sizes
    VkAccelerationStructureGeometryKHR blasGeom;
    memset(&blasGeom, 0, sizeof(blasGeom));
    blasGeom.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
    blasGeom.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
    blasGeom.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
    blasGeom.geometry.triangles.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
    blasGeom.geometry.triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
    blasGeom.geometry.triangles.vertexData.deviceAddress = vbuf.addr;
    blasGeom.geometry.triangles.vertexStride = 12;
    blasGeom.geometry.triangles.maxVertex = 2;
    blasGeom.geometry.triangles.indexType = VK_INDEX_TYPE_NONE_KHR;

    VkAccelerationStructureBuildGeometryInfoKHR blasBI;
    memset(&blasBI, 0, sizeof(blasBI));
    blasBI.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
    blasBI.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
    blasBI.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    blasBI.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    blasBI.geometryCount = 1;
    blasBI.pGeometries = &blasGeom;
    uint32_t maxPrim = 1;
    VkAccelerationStructureBuildSizesInfoKHR blasSizes;
    memset(&blasSizes, 0, sizeof(blasSizes));
    blasSizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
    vkGetAccelerationStructureBuildSizesKHR(g_dev, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &blasBI, &maxPrim, &blasSizes);
    printf("BLAS sizes: as=%llu buildScratch=%llu\n",
        (unsigned long long)blasSizes.accelerationStructureSize, (unsigned long long)blasSizes.buildScratchSize);

    BufferObj blasBuf = create_buffer(blasSizes.accelerationStructureSize,
        VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
        VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, false);
    VkAccelerationStructureCreateInfoKHR blasCI;
    memset(&blasCI, 0, sizeof(blasCI));
    blasCI.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
    blasCI.buffer = blasBuf.buffer;
    blasCI.size = blasSizes.accelerationStructureSize;
    blasCI.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
    VkAccelerationStructureKHR blas = VK_NULL_HANDLE;
    r = vkCreateAccelerationStructureKHR(g_dev, &blasCI, NULL, &blas);
    if (r != VK_SUCCESS) die("vkCreateAccelerationStructureKHR(blas)", r);
    VkAccelerationStructureDeviceAddressInfoKHR blasDAI;
    memset(&blasDAI, 0, sizeof(blasDAI));
    blasDAI.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
    blasDAI.accelerationStructure = blas;
    VkDeviceAddress blasAddr = vkGetAccelerationStructureDeviceAddressKHR(g_dev, &blasDAI);

    // TLAS
    VkAccelerationStructureInstanceKHR inst;
    memset(&inst, 0, sizeof(inst));
    inst.transform.matrix[0][0] = 1.0f;
    inst.transform.matrix[1][1] = 1.0f;
    inst.transform.matrix[2][2] = 1.0f;
    inst.mask = 0xFF;
    inst.flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
    inst.accelerationStructureReference = blasAddr;
    memcpy(ibuf.mapped, &inst, sizeof(inst));

    VkAccelerationStructureGeometryKHR tlasGeom;
    memset(&tlasGeom, 0, sizeof(tlasGeom));
    tlasGeom.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
    tlasGeom.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
    tlasGeom.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
    tlasGeom.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
    tlasGeom.geometry.instances.arrayOfPointers = VK_FALSE;
    tlasGeom.geometry.instances.data.deviceAddress = ibuf.addr;

    VkAccelerationStructureBuildGeometryInfoKHR tlasBI;
    memset(&tlasBI, 0, sizeof(tlasBI));
    tlasBI.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
    tlasBI.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
    tlasBI.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    tlasBI.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    tlasBI.geometryCount = 1;
    tlasBI.pGeometries = &tlasGeom;
    VkAccelerationStructureBuildSizesInfoKHR tlasSizes;
    memset(&tlasSizes, 0, sizeof(tlasSizes));
    tlasSizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
    vkGetAccelerationStructureBuildSizesKHR(g_dev, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &tlasBI, &maxPrim, &tlasSizes);
    printf("TLAS sizes: as=%llu buildScratch=%llu\n",
        (unsigned long long)tlasSizes.accelerationStructureSize, (unsigned long long)tlasSizes.buildScratchSize);

    BufferObj tlasBuf = create_buffer(tlasSizes.accelerationStructureSize,
        VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
        VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, false);
    VkAccelerationStructureCreateInfoKHR tlasCI;
    memset(&tlasCI, 0, sizeof(tlasCI));
    tlasCI.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
    tlasCI.buffer = tlasBuf.buffer;
    tlasCI.size = tlasSizes.accelerationStructureSize;
    tlasCI.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
    VkAccelerationStructureKHR tlas = VK_NULL_HANDLE;
    r = vkCreateAccelerationStructureKHR(g_dev, &tlasCI, NULL, &tlas);
    if (r != VK_SUCCESS) die("vkCreateAccelerationStructureKHR(tlas)", r);

    VkDeviceSize scratchSize = blasSizes.buildScratchSize > tlasSizes.buildScratchSize ? blasSizes.buildScratchSize : tlasSizes.buildScratchSize;
    if (scratchSize < 256) scratchSize = 256;
    BufferObj scratch = create_buffer(scratchSize,
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
        VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, false);
    uint32_t scratchAlign = asProps.minAccelerationStructureScratchOffsetAlignment ? asProps.minAccelerationStructureScratchOffsetAlignment : 256;
    printf("scratch addr=0x%llx align=%u (mod=%llu)\n", (unsigned long long)scratch.addr, scratchAlign,
        (unsigned long long)(scratch.addr % scratchAlign));

    // record AS build
    VkCommandBufferBeginInfo cbbi;
    memset(&cbbi, 0, sizeof(cbbi));
    cbbi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    cbbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    r = vkBeginCommandBuffer(cmd, &cbbi);
    if (r != VK_SUCCESS) die("vkBeginCommandBuffer(build)", r);
    blasBI.dstAccelerationStructure = blas;
    blasBI.scratchData.deviceAddress = scratch.addr;
    VkAccelerationStructureBuildRangeInfoKHR blasRange;
    memset(&blasRange, 0, sizeof(blasRange));
    blasRange.primitiveCount = 1;
    const VkAccelerationStructureBuildRangeInfoKHR* pBlasRange = &blasRange;
    vkCmdBuildAccelerationStructuresKHR(cmd, 1, &blasBI, &pBlasRange);
    VkMemoryBarrier mb;
    memset(&mb, 0, sizeof(mb));
    mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    mb.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
    mb.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
        VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, 0, 1, &mb, 0, NULL, 0, NULL);
    tlasBI.dstAccelerationStructure = tlas;
    tlasBI.scratchData.deviceAddress = scratch.addr;
    VkAccelerationStructureBuildRangeInfoKHR tlasRange;
    memset(&tlasRange, 0, sizeof(tlasRange));
    tlasRange.primitiveCount = 1;
    const VkAccelerationStructureBuildRangeInfoKHR* pTlasRange = &tlasRange;
    vkCmdBuildAccelerationStructuresKHR(cmd, 1, &tlasBI, &pTlasRange);
    r = vkEndCommandBuffer(cmd);
    if (r != VK_SUCCESS) die("vkEndCommandBuffer(build)", r);
    VkSubmitInfo si;
    memset(&si, 0, sizeof(si));
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    r = vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE);
    if (r != VK_SUCCESS) die("vkQueueSubmit(build)", r);
    r = vkQueueWaitIdle(queue);
    if (r != VK_SUCCESS) die("vkQueueWaitIdle(build)", r);
    printf("AS build done\n");
    fflush(stdout);

    // descriptor layout & pipeline layout
    VkDescriptorSetLayout layouts[11] = {};
    VkShaderStageFlags allRT = VK_SHADER_STAGE_RAYGEN_BIT_KHR | VK_SHADER_STAGE_ANY_HIT_BIT_KHR | VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR | VK_SHADER_STAGE_MISS_BIT_KHR | VK_SHADER_STAGE_INTERSECTION_BIT_KHR | VK_SHADER_STAGE_CALLABLE_BIT_KHR;
    auto addB = [](std::vector<VkDescriptorSetLayoutBinding>& v, uint32_t b, VkDescriptorType ty, VkShaderStageFlags st) {
        VkDescriptorSetLayoutBinding x; memset(&x, 0, sizeof(x)); x.binding = b; x.descriptorType = ty; x.descriptorCount = 1; x.stageFlags = st; v.push_back(x);
    };
    for (int s = 0; s < 11; ++s) {
        std::vector<VkDescriptorSetLayoutBinding> bs;
        if (s == 0) { addB(bs, 0, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, allRT); addB(bs, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, allRT); addB(bs, 3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, allRT); }
        else if (s == 3) { addB(bs, 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, allRT); addB(bs, 2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, allRT); addB(bs, 11, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, allRT); addB(bs, 12, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, allRT); }
        else if (s == 10) { addB(bs, 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, allRT); addB(bs, 27, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, allRT); }
        VkDescriptorSetLayoutCreateInfo dslci; memset(&dslci, 0, sizeof(dslci));
        dslci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        dslci.bindingCount = (uint32_t)bs.size();
        dslci.pBindings = bs.empty() ? NULL : bs.data();
        r = vkCreateDescriptorSetLayout(g_dev, &dslci, NULL, &layouts[s]);
        if (r != VK_SUCCESS) die("vkCreateDescriptorSetLayout", r);
    }
    VkDescriptorSetLayout dsl = layouts[0];
    VkPipelineLayoutCreateInfo plci;
    memset(&plci, 0, sizeof(plci));
    plci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    plci.setLayoutCount = 11;
    plci.pSetLayouts = layouts;
    VkPipelineLayout pl = VK_NULL_HANDLE;
    r = vkCreatePipelineLayout(g_dev, &plci, NULL, &pl);
    if (r != VK_SUCCESS) die("vkCreatePipelineLayout", r);

    VkDescriptorPoolSize dps[3];
    memset(dps, 0, sizeof(dps));
    dps[0].type = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
    dps[0].descriptorCount = 1;
    dps[1].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    dps[1].descriptorCount = 4;

    dps[2].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;

    dps[2].descriptorCount = 2;
    VkDescriptorPoolCreateInfo dpci;
    memset(&dpci, 0, sizeof(dpci));
    dpci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    dpci.maxSets = 1;
    dpci.poolSizeCount = 3;
    dpci.pPoolSizes = dps;
    VkDescriptorPool dp = VK_NULL_HANDLE;
    r = vkCreateDescriptorPool(g_dev, &dpci, NULL, &dp);
    if (r != VK_SUCCESS) die("vkCreateDescriptorPool", r);
    VkDescriptorSetAllocateInfo dsai;
    memset(&dsai, 0, sizeof(dsai));
    dsai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    dsai.descriptorPool = dp;
    dsai.descriptorSetCount = 1;
    dsai.pSetLayouts = &dsl;
    VkDescriptorSet ds = VK_NULL_HANDLE;
    r = vkAllocateDescriptorSets(g_dev, &dsai, &ds);
    if (r != VK_SUCCESS) die("vkAllocateDescriptorSets", r);
    VkWriteDescriptorSetAccelerationStructureKHR wdsas;
    memset(&wdsas, 0, sizeof(wdsas));
    wdsas.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR;
    wdsas.accelerationStructureCount = 1;
    wdsas.pAccelerationStructures = &tlas;
    VkWriteDescriptorSet wds;
    memset(&wds, 0, sizeof(wds));
    wds.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    wds.pNext = &wdsas;
    wds.dstSet = ds;
    wds.dstBinding = 0;
    wds.descriptorCount = 1;
    wds.descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
    BufferObj outBuf = create_buffer(4096 * sizeof(float),
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, false);
    VkDescriptorBufferInfo dbi;
    memset(&dbi, 0, sizeof(dbi));
    dbi.buffer = outBuf.buffer;
    dbi.offset = 0;
    dbi.range = VK_WHOLE_SIZE;
    VkWriteDescriptorSet wds1;
    memset(&wds1, 0, sizeof(wds1));
    wds1.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    wds1.dstSet = ds;
    wds1.dstBinding = 1;
    wds1.descriptorCount = 1;
    wds1.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    wds1.pBufferInfo = &dbi;
    VkWriteDescriptorSet writes[2] = { wds, wds1 };
    vkUpdateDescriptorSets(g_dev, 2, writes, 0, NULL);

    // shaders: resolve relative to exe directory (or VKRT_DIR override).
    char dirbuf[1024];
    DWORD dn = GetEnvironmentVariableA("VKRT_DIR", dirbuf, sizeof(dirbuf));
    if (dn == 0 || dn >= sizeof(dirbuf)) {
        GetModuleFileNameA(NULL, dirbuf, sizeof(dirbuf));
        char* sl = strrchr(dirbuf, '\\');
        if (sl) sl[1] = 0; else strcpy_s(dirbuf, sizeof(dirbuf), ".\\");
    }
    std::string dir = dirbuf;
    if (!dir.empty() && dir.back() != '\\' && dir.back() != '/') dir += '\\';
    char path[1200];
    auto make_module = [&](const char* fn) -> VkShaderModule {
        if (fn[0] == '\\' || (fn[0] && fn[1] == ':')) snprintf(path, sizeof(path), "%s", fn);
        else snprintf(path, sizeof(path), "%s%s", dir.c_str(), fn);
        auto spv = load_spv(path);
        VkShaderModuleCreateInfo smci;
        memset(&smci, 0, sizeof(smci));
        smci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        smci.codeSize = spv.size() * 4;
        smci.pCode = spv.data();
        VkShaderModule mod = VK_NULL_HANDLE;
        VkResult rr = vkCreateShaderModule(g_dev, &smci, NULL, &mod);
        if (rr != VK_SUCCESS) die(fn, rr);
        return mod;
    };
    const char* rgenFn = getenv("VKRT_RAYGEN"); if (!rgenFn || !*rgenFn) rgenFn = "raygen.spv";
    const char* missFn = getenv("VKRT_MISS"); if (!missFn || !*missFn) missFn = "miss.spv";
    const char* hitFn = getenv("VKRT_HIT"); if (!hitFn || !*hitFn) hitFn = "closesthit.spv";
    VkShaderModule mRay = make_module(rgenFn);
    VkShaderModule mMiss = make_module(missFn);
    VkShaderModule mHit = make_module(hitFn);
    const char* isecPath = getenv("ISEC_SPV");
    VkShaderModule mIsec = VK_NULL_HANDLE;
    if (isecPath && *isecPath) {
        printf("loading ISEC_SPV=%s\n", isecPath); fflush(stdout);
        mIsec = make_module(isecPath);
        if (!mIsec) { fprintf(stderr, "failed to create isec module\n"); return 1; }
    }

    auto init_stage = [](VkPipelineShaderStageCreateInfo& s, VkShaderStageFlagBits st, VkShaderModule mod) {
        memset(&s, 0, sizeof(s));
        s.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        s.stage = st;
        s.module = mod;
        s.pName = "main";
    };
    auto init_group = [](VkRayTracingShaderGroupCreateInfoKHR& g) {
        memset(&g, 0, sizeof(g));
        g.sType = VK_STRUCTURE_TYPE_RAY_TRACING_SHADER_GROUP_CREATE_INFO_KHR;
        g.generalShader = VK_SHADER_UNUSED_KHR;
        g.closestHitShader = VK_SHADER_UNUSED_KHR;
        g.anyHitShader = VK_SHADER_UNUSED_KHR;
        g.intersectionShader = VK_SHADER_UNUSED_KHR;
    };

    std::vector<VkPipelineShaderStageCreateInfo> stages;
    std::vector<VkRayTracingShaderGroupCreateInfoKHR> groups;
    if (!manyStages) {
        stages.resize(3);
        init_stage(stages[0], VK_SHADER_STAGE_RAYGEN_BIT_KHR, mRay);
        init_stage(stages[1], VK_SHADER_STAGE_MISS_BIT_KHR, mMiss);
        init_stage(stages[2], VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR, mHit);
        groups.resize(3);
        for (auto& g : groups) init_group(g);
        groups[0].type = VK_RAY_TRACING_SHADER_GROUP_TYPE_GENERAL_KHR;
        groups[0].generalShader = 0;
        groups[1].type = VK_RAY_TRACING_SHADER_GROUP_TYPE_GENERAL_KHR;
        groups[1].generalShader = 1;
        groups[2].type = VK_RAY_TRACING_SHADER_GROUP_TYPE_TRIANGLES_HIT_GROUP_KHR;
        groups[2].closestHitShader = 2;
    } else {
        const int nRay = 21, nMiss = 12;
        stages.reserve(nRay + nMiss + 1);
        for (int i = 0; i < nRay; ++i) {
            VkPipelineShaderStageCreateInfo s;
            init_stage(s, VK_SHADER_STAGE_RAYGEN_BIT_KHR, mRay);
            stages.push_back(s);
        }
        for (int i = 0; i < nMiss; ++i) {
            VkPipelineShaderStageCreateInfo s;
            init_stage(s, VK_SHADER_STAGE_MISS_BIT_KHR, mMiss);
            stages.push_back(s);
        }
        {
            VkPipelineShaderStageCreateInfo s;
            init_stage(s, VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR, mHit);
            stages.push_back(s);
        }
        const int hitStage = nRay + nMiss;
        groups.reserve(3 + (nRay - 1) + (nMiss - 1));
        {
            VkRayTracingShaderGroupCreateInfoKHR g;
            init_group(g);
            g.type = VK_RAY_TRACING_SHADER_GROUP_TYPE_GENERAL_KHR;
            g.generalShader = 0;
            groups.push_back(g);
        }
        {
            VkRayTracingShaderGroupCreateInfoKHR g;
            init_group(g);
            g.type = VK_RAY_TRACING_SHADER_GROUP_TYPE_GENERAL_KHR;
            g.generalShader = nRay;
            groups.push_back(g);
        }
        {
            VkRayTracingShaderGroupCreateInfoKHR g;
            init_group(g);
            g.type = VK_RAY_TRACING_SHADER_GROUP_TYPE_TRIANGLES_HIT_GROUP_KHR;
            g.closestHitShader = hitStage;
            groups.push_back(g);
        }
        for (int i = 1; i < nRay; ++i) {
            VkRayTracingShaderGroupCreateInfoKHR g;
            init_group(g);
            g.type = VK_RAY_TRACING_SHADER_GROUP_TYPE_GENERAL_KHR;
            g.generalShader = i;
            groups.push_back(g);
        }
        for (int i = 1; i < nMiss; ++i) {
            VkRayTracingShaderGroupCreateInfoKHR g;
            init_group(g);
            g.type = VK_RAY_TRACING_SHADER_GROUP_TYPE_GENERAL_KHR;
            g.generalShader = nRay + i;
            groups.push_back(g);
        }
    }

    if (mIsec) {
        VkPipelineShaderStageCreateInfo siI; init_stage(siI, VK_SHADER_STAGE_INTERSECTION_BIT_KHR, mIsec);
        uint32_t isecStage = (uint32_t)stages.size(); stages.push_back(siI);
        VkRayTracingShaderGroupCreateInfoKHR gI; init_group(gI);
        gI.type = VK_RAY_TRACING_SHADER_GROUP_TYPE_PROCEDURAL_HIT_GROUP_KHR;
        gI.closestHitShader = 2; gI.intersectionShader = isecStage;
        groups.push_back(gI);
        printf("added procedural group %u with intersection stage %u\n", (unsigned)(groups.size()-1), isecStage);
    }
    VkRayTracingPipelineCreateInfoKHR rtpci;
    memset(&rtpci, 0, sizeof(rtpci));
    rtpci.sType = VK_STRUCTURE_TYPE_RAY_TRACING_PIPELINE_CREATE_INFO_KHR;
    rtpci.stageCount = (uint32_t)stages.size();
    rtpci.pStages = stages.data();
    rtpci.groupCount = (uint32_t)groups.size();
    rtpci.pGroups = groups.data();
    rtpci.maxPipelineRayRecursionDepth = 1;
    rtpci.layout = pl;
    VkPipeline rtpipe = VK_NULL_HANDLE;
    printf("creating RT pipeline stages=%u groups=%u\n", (unsigned)stages.size(), (unsigned)groups.size()); fflush(stdout);
    r = vkCreateRayTracingPipelinesKHR(g_dev, VK_NULL_HANDLE, VK_NULL_HANDLE, 1, &rtpci, NULL, &rtpipe);
    printf("vkCreateRayTracingPipelinesKHR rc=%d pipe=%p\n", (int)r, (void*)rtpipe); fflush(stdout);
    if (r != VK_SUCCESS) die("vkCreateRayTracingPipelinesKHR", r);
    printf("RT pipeline created\n");
    fflush(stdout);
    if (mIsec && vkGetRayTracingShaderGroupStackSizeKHR) {
        VkDeviceSize gs[4];
        VkShaderGroupShaderKHR kinds[4] = { VK_SHADER_GROUP_SHADER_GENERAL_KHR, VK_SHADER_GROUP_SHADER_CLOSEST_HIT_KHR, VK_SHADER_GROUP_SHADER_ANY_HIT_KHR, VK_SHADER_GROUP_SHADER_INTERSECTION_KHR };
        for (uint32_t gi = 0; gi < (uint32_t)groups.size(); ++gi) {
            for (int k = 0; k < 4; ++k) gs[k] = vkGetRayTracingShaderGroupStackSizeKHR(g_dev, rtpipe, gi, kinds[k]);
            printf("STACK group=%u gen=%llu chit=%llu any=%llu isec=%llu\n", gi,
                (unsigned long long)gs[0], (unsigned long long)gs[1], (unsigned long long)gs[2], (unsigned long long)gs[3]);
        }
        fflush(stdout);
        if (getenv("NO_TRACE")) { printf("NO_TRACE: exiting before TraceRays\n"); return 0; }
    }

    // SBT
    uint32_t handleSize = rtProps.shaderGroupHandleSize;
    uint32_t baseAlign = rtProps.shaderGroupBaseAlignment ? rtProps.shaderGroupBaseAlignment : 256;
    if (baseAlign < handleSize) baseAlign = handleSize;
    BufferObj sbt = create_buffer((VkDeviceSize)baseAlign * 4,
        VK_BUFFER_USAGE_SHADER_BINDING_TABLE_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, true);
    std::vector<unsigned char> handles((size_t)handleSize * 3);
    r = vkGetRayTracingShaderGroupHandlesKHR(g_dev, rtpipe, 0, 3, (size_t)handleSize * 3, handles.data());
    if (r != VK_SUCCESS) die("vkGetRayTracingShaderGroupHandlesKHR", r);
    VkDeviceAddress sbtBase = (sbt.addr + baseAlign - 1) / baseAlign * baseAlign;
    VkDeviceSize sbtOffset = sbtBase - sbt.addr;
    memset((unsigned char*)sbt.mapped + sbtOffset, 0, (size_t)baseAlign * 3);
    for (int i = 0; i < 3; ++i) {
        memcpy((unsigned char*)sbt.mapped + sbtOffset + (VkDeviceSize)i * baseAlign, handles.data() + (size_t)i * handleSize, handleSize);
    }

    VkStridedDeviceAddressRegionKHR rgen, rmiss, rhit, rcall;
    memset(&rgen, 0, sizeof(rgen));
    memset(&rmiss, 0, sizeof(rmiss));
    memset(&rhit, 0, sizeof(rhit));
    memset(&rcall, 0, sizeof(rcall));
    rgen.deviceAddress = sbtBase + 0 * baseAlign; rgen.stride = baseAlign; rgen.size = baseAlign;
    rmiss.deviceAddress = sbtBase + 1 * baseAlign; rmiss.stride = baseAlign; rmiss.size = baseAlign;
    rhit.deviceAddress = sbtBase + 2 * baseAlign; rhit.stride = baseAlign; rhit.size = baseAlign;

    // record trace rays
    r = vkBeginCommandBuffer(cmd, &cbbi);
    if (r != VK_SUCCESS) die("vkBeginCommandBuffer(trace)", r);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR, rtpipe);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR, pl, 0, 1, &ds, 0, NULL);
    vkCmdTraceRaysKHR(cmd, &rgen, &rmiss, &rhit, &rcall, width, height, 1);
    r = vkEndCommandBuffer(cmd);
    if (r != VK_SUCCESS) die("vkEndCommandBuffer(trace)", r);
    query_budget("before-submit");

    LARGE_INTEGER freq, t0, t1, t2;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t0);
    r = vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE);
    QueryPerformanceCounter(&t1);
    printf("vkQueueSubmit rc=%d ms=%.1f\n", (int)r, (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)freq.QuadPart);
    fflush(stdout);
    query_budget("after-submit");
    if (r != VK_SUCCESS) {
        printf("submit failed; skipping wait\n");
        return 0;
    }
    r = vkQueueWaitIdle(queue);
    QueryPerformanceCounter(&t2);
    printf("vkQueueWaitIdle rc=%d ms=%.1f (submit+wait=%.1f)\n", (int)r,
        (double)(t2.QuadPart - t1.QuadPart) * 1000.0 / (double)freq.QuadPart,
        (double)(t2.QuadPart - t0.QuadPart) * 1000.0 / (double)freq.QuadPart);
    fflush(stdout);
    query_budget("after-waitidle");
    return 0;
}
