// Memory test of the whole DLL, built natively with AddressSanitizer (see build.sh).
// usage: memtest <folder with Bakery's .ptx files> vk <first> <step>     fail the n-th Vulkan call, for n = first, first + step, ...
//        memtest <folder> new <seed> <cases>                             fail a random memory allocation
//        memtest <folder> loop <count>                                   repeat without failures and watch the memory use
//        memtest <folder> terrain <size>                                 a height field with size x size squares
//        memtest <folder> misuse                                         wrong handles order, sizes, counts and ids
//        memtest <folder> speed <cases>                                  the speed test, with failing calls and allocations
// Every Vulkan object and memory range is tracked: leaks, double frees, overlaps and use after free are reported.
// MEMTEST_AMD=1 offers the driver's memory as on a discrete AMD card: a type that the CPU cannot see comes first.
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include "windows.h"
#include <dlfcn.h>
#include <malloc.h>
#include <atomic>
#include <cmath>
#include <execinfo.h>
#include <map>
#include <new>
#include <random>
#include <sanitizer/lsan_interface.h>
#include <vector>

// ---------------------------------------------------------------- failing C++ allocations
static std::atomic<long> gNewLeft{-1}, gNewCount{0};
static thread_local bool gArmed;       // only on the thread that calls the DLL, not on those of the test GPU driver
// The driver's own C++ code also ends up here. An exception from there would pass through the C code of the Vulkan
// loader and leave it locked, so only calls from this program count (libstdc++ is linked in for that reason).
static void* gThrown[40];             // where the last failure was injected
static int gThrownFrames;
extern "C" char __executable_start, etext;
void* operator new(size_t n) {
    char* caller = (char*)__builtin_return_address(0);
    if (gArmed && caller >= &__executable_start && caller < &etext) {
        gNewCount++;
        if (gNewLeft >= 0 && gNewLeft-- == 0) {
            gThrownFrames = backtrace(gThrown, 40);
            throw std::bad_alloc();
        }
    }
    void* p = malloc(n);
    if (!p) {
        throw std::bad_alloc();
    }
    memset(p, 0xCD, n);
    return p;
}
void operator delete(void* p) noexcept {
    free(p);
}
void operator delete(void* p, size_t) noexcept {
    free(p);
}

// ---------------------------------------------------------------- tracked Vulkan
static int gProblems;
#define PROBLEM(...) do { gProblems++; printf("PROBLEM: " __VA_ARGS__); printf("\n"); } while (0)
static std::map<std::pair<std::string, uint64_t>, bool> live;
struct Range { uint64_t mem, off, size; };
static std::map<uint64_t, Range> ranges;           // by buffer or image
static std::map<uint64_t, uint64_t> need, memSize;
static long gVkLeft = -1, gVkCount;
static uint64_t gLiveBytes, gPeakBytes;
static std::string gFailed;
static PFN_vkGetInstanceProcAddr realGipa;
static PFN_vkGetDeviceProcAddr realGdpa;
static VkInstance gInst;
static VkDevice gDev;
static bool amd() {
    static bool a = getenv("MEMTEST_AMD");
    return a;
}
static bool failNow(const char* n) {
    gVkCount++;
    if (gVkLeft >= 0 && gVkLeft-- == 0) {
        gFailed = n;
        return true;
    }
    return false;
}
static void born(const char* t, uint64_t h) {
    if (!live.emplace(std::make_pair(std::string(t), h), true).second) {
        // lavapipe may hand out an address again only after a destroy
        PROBLEM("%s created twice", t);
    }
}
static void dead(const char* t, uint64_t h) {
    if (h && !live.erase({t, h})) {
        PROBLEM("%s destroyed twice or never created", t);
    }
}
template <class F> static F real(const char* n) {
    return (F)(gDev ? realGdpa(gDev, n) : nullptr);
}
// The bookkeeping of the test must not fail
struct Quiet {
    bool was = gArmed;
    Quiet() {
        gArmed = false;
    }
    ~Quiet() {
        gArmed = was;
    }
};
#define REAL(n) Quiet quiet; static auto r = real<PFN_##n>(#n)

#define CREATE(fn, Info, T) \
    static VKAPI_ATTR VkResult VKAPI_CALL w_##fn(VkDevice d, const Info* i, const VkAllocationCallbacks* a, T* o) { \
        REAL(fn); \
        if (failNow(#fn)) { memset(o, 0xEE, sizeof(*o)); return VK_ERROR_OUT_OF_DEVICE_MEMORY; } \
        VkResult x = r(d, i, a, o); \
        if (x == VK_SUCCESS) { born(#T, (uint64_t)*o); } \
        return x; \
    }
#define DESTROY(fn, T) \
    static VKAPI_ATTR void VKAPI_CALL w_##fn(VkDevice d, T o, const VkAllocationCallbacks* a) { \
        REAL(fn); \
        dead(#T, (uint64_t)o); \
        ranges.erase((uint64_t)o); \
        r(d, o, a); \
    }
#define PAIRS(P) \
    P(vkCreateFence, vkDestroyFence, VkFenceCreateInfo, VkFence) P(vkCreateBuffer, vkDestroyBuffer, VkBufferCreateInfo, VkBuffer) \
    P(vkCreateImage, vkDestroyImage, VkImageCreateInfo, VkImage) P(vkCreateImageView, vkDestroyImageView, VkImageViewCreateInfo, VkImageView) \
    P(vkCreateSampler, vkDestroySampler, VkSamplerCreateInfo, VkSampler) \
    P(vkCreateDescriptorSetLayout, vkDestroyDescriptorSetLayout, VkDescriptorSetLayoutCreateInfo, VkDescriptorSetLayout) \
    P(vkCreatePipelineLayout, vkDestroyPipelineLayout, VkPipelineLayoutCreateInfo, VkPipelineLayout) \
    P(vkCreateDescriptorPool, vkDestroyDescriptorPool, VkDescriptorPoolCreateInfo, VkDescriptorPool) \
    P(vkCreateShaderModule, vkDestroyShaderModule, VkShaderModuleCreateInfo, VkShaderModule) \
    P(vkCreatePipelineCache, vkDestroyPipelineCache, VkPipelineCacheCreateInfo, VkPipelineCache) \
    P(vkCreateQueryPool, vkDestroyQueryPool, VkQueryPoolCreateInfo, VkQueryPool) \
    P(vkCreateCommandPool, vkDestroyCommandPool, VkCommandPoolCreateInfo, VkCommandPool) \
    P(vkCreateAccelerationStructureKHR, vkDestroyAccelerationStructureKHR, VkAccelerationStructureCreateInfoKHR, VkAccelerationStructureKHR)
#define P(c, d, I, T) CREATE(c, I, T) DESTROY(d, T)
PAIRS(P)
#undef P

static VKAPI_ATTR VkResult VKAPI_CALL w_vkAllocateMemory(VkDevice d, const VkMemoryAllocateInfo* i, const VkAllocationCallbacks* a, VkDeviceMemory* o) {
    REAL(vkAllocateMemory);
    static uint64_t limit = getenv("MEMTEST_LIMIT_MB") ? strtoull(getenv("MEMTEST_LIMIT_MB"), nullptr, 10) << 20 : UINT64_MAX;
    if (failNow("vkAllocateMemory") || i->allocationSize > limit) {
        memset(o, 0xEE, sizeof(*o));
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    VkMemoryAllocateInfo c = *i;
    c.memoryTypeIndex = 0;
    VkResult x = r(d, &c, a, o);
    if (x == VK_SUCCESS) {
        born("VkDeviceMemory", (uint64_t)*o);
        memSize[(uint64_t)*o] = i->allocationSize;
        gLiveBytes += i->allocationSize;
        gPeakBytes = std::max(gPeakBytes, gLiveBytes);
    }
    return x;
}
static VKAPI_ATTR void VKAPI_CALL w_vkFreeMemory(VkDevice d, VkDeviceMemory m, const VkAllocationCallbacks* a) {
    REAL(vkFreeMemory);
    dead("VkDeviceMemory", (uint64_t)m);
    for (auto& x : ranges) {
        if (x.second.mem == (uint64_t)m) {
            PROBLEM("memory freed under a live buffer or image");
        }
    }
    gLiveBytes -= memSize[(uint64_t)m];
    r(d, m, a);
}
static void bound(uint64_t o, uint64_t m, uint64_t off) {
    uint64_t n = need[o];
    if (off + n > memSize[m]) {
        PROBLEM("bound past the end of its memory");
    }
    for (auto& x : ranges) {
        if (x.second.mem == m && off < x.second.off + x.second.size && x.second.off < off + n) {
            PROBLEM("two live objects share memory");
        }
    }
    ranges[o] = {m, off, n};
}
static VKAPI_ATTR VkResult VKAPI_CALL w_vkBindBufferMemory(VkDevice d, VkBuffer b, VkDeviceMemory m, VkDeviceSize o) {
    REAL(vkBindBufferMemory);
    if (failNow("vkBindBufferMemory")) {
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    bound((uint64_t)b, (uint64_t)m, o);
    return r(d, b, m, o);
}
static VKAPI_ATTR VkResult VKAPI_CALL w_vkBindImageMemory(VkDevice d, VkImage b, VkDeviceMemory m, VkDeviceSize o) {
    REAL(vkBindImageMemory);
    if (failNow("vkBindImageMemory")) {
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    bound((uint64_t)b, (uint64_t)m, o);
    return r(d, b, m, o);
}
static VKAPI_ATTR void VKAPI_CALL w_vkGetBufferMemoryRequirements(VkDevice d, VkBuffer b, VkMemoryRequirements* q) {
    REAL(vkGetBufferMemoryRequirements);
    r(d, b, q);
    need[(uint64_t)b] = q->size;
    q->memoryTypeBits = amd() ? 3 : q->memoryTypeBits;
}
static VKAPI_ATTR void VKAPI_CALL w_vkGetImageMemoryRequirements(VkDevice d, VkImage b, VkMemoryRequirements* q) {
    REAL(vkGetImageMemoryRequirements);
    r(d, b, q);
    need[(uint64_t)b] = q->size;
    q->memoryTypeBits = amd() ? 3 : q->memoryTypeBits;
}
static VKAPI_ATTR VkResult VKAPI_CALL w_vkMapMemory(VkDevice d, VkDeviceMemory m, VkDeviceSize o, VkDeviceSize s, VkMemoryMapFlags f, void** p) {
    REAL(vkMapMemory);
    return failNow("vkMapMemory") ? VK_ERROR_MEMORY_MAP_FAILED : r(d, m, o, s, f, p);
}
static VKAPI_ATTR VkResult VKAPI_CALL w_vkQueueSubmit(VkQueue q, uint32_t n, const VkSubmitInfo* s, VkFence f) {
    REAL(vkQueueSubmit);
    return failNow("vkQueueSubmit") ? VK_ERROR_DEVICE_LOST : r(q, n, s, f);
}
static VKAPI_ATTR VkResult VKAPI_CALL w_vkAllocateDescriptorSets(VkDevice d, const VkDescriptorSetAllocateInfo* i, VkDescriptorSet* s) {
    REAL(vkAllocateDescriptorSets);
    return failNow("vkAllocateDescriptorSets") ? VK_ERROR_OUT_OF_POOL_MEMORY : r(d, i, s);
}
static VKAPI_ATTR VkResult VKAPI_CALL w_vkAllocateCommandBuffers(VkDevice d, const VkCommandBufferAllocateInfo* i, VkCommandBuffer* s) {
    REAL(vkAllocateCommandBuffers);
    return failNow("vkAllocateCommandBuffers") ? VK_ERROR_OUT_OF_HOST_MEMORY : r(d, i, s);
}
static VKAPI_ATTR VkResult VKAPI_CALL w_vkBeginCommandBuffer(VkCommandBuffer c, const VkCommandBufferBeginInfo* i) {
    REAL(vkBeginCommandBuffer);
    return failNow("vkBeginCommandBuffer") ? VK_ERROR_OUT_OF_HOST_MEMORY : r(c, i);
}
static VKAPI_ATTR VkResult VKAPI_CALL w_vkCreateComputePipelines(VkDevice d, VkPipelineCache c, uint32_t n, const VkComputePipelineCreateInfo* i, const VkAllocationCallbacks* a, VkPipeline* p) {
    REAL(vkCreateComputePipelines);
    if (failNow("vkCreateComputePipelines")) {
        memset(p, 0xEE, sizeof(*p));
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    VkResult x = r(d, c, n, i, a, p);
    if (x == VK_SUCCESS) {
        born("VkPipeline", (uint64_t)*p);
    }
    return x;
}
DESTROY(vkDestroyPipeline, VkPipeline)
static VKAPI_ATTR void VKAPI_CALL w_vkDestroyDevice(VkDevice d, const VkAllocationCallbacks* a) {
    for (auto& o : live) {
        PROBLEM("%s leaked", o.first.first.c_str());
    }
    live.clear();
    ranges.clear();
    auto r = (PFN_vkDestroyDevice)realGdpa(d, "vkDestroyDevice");
    r(d, a);
    gDev = nullptr;
}
static VKAPI_ATTR VkResult VKAPI_CALL w_vkCreateDevice(VkPhysicalDevice p, const VkDeviceCreateInfo* i, const VkAllocationCallbacks* a, VkDevice* o) {
    auto r = (PFN_vkCreateDevice)realGipa(gInst, "vkCreateDevice");
    if (failNow("vkCreateDevice")) {
        memset(o, 0xEE, sizeof(*o));
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    VkDeviceCreateInfo ci = *i;
    std::vector<const char*> ext;
    bool low = false;
    for (uint32_t k = 0; k < i->enabledExtensionCount; k++) {
        if (!strcmp(i->ppEnabledExtensionNames[k], "VK_EXT_global_priority")) {
            low = true;
        } else {
            ext.push_back(i->ppEnabledExtensionNames[k]);
        }
    }
    if (low != (i->pQueueCreateInfos->pNext != nullptr)) {
        PROBLEM("queue priority without its extension, or the other way round");
    }
    if (low && !strcmp(getenv("MEMTEST_PRIORITY"), "refuse")) {
        memset(o, 0xEE, sizeof(*o));
        return VK_ERROR_NOT_PERMITTED_KHR;
    }
    VkDeviceQueueCreateInfo qi = *i->pQueueCreateInfos;     // the test GPU does not know priorities
    qi.pNext = nullptr;
    ci.pQueueCreateInfos = &qi;
    ci.enabledExtensionCount = (uint32_t)ext.size();
    ci.ppEnabledExtensionNames = ext.data();
    VkResult x = r(p, &ci, a, o);
    gDev = x == VK_SUCCESS ? *o : nullptr;
    return x;
}
// MEMTEST_PRIORITY=allow or refuse: a driver that offers queue priorities, and grants or refuses the low one
static VKAPI_ATTR VkResult VKAPI_CALL w_vkEnumerateDeviceExtensionProperties(VkPhysicalDevice p, const char* layer, uint32_t* n, VkExtensionProperties* e) {
    auto r = (PFN_vkEnumerateDeviceExtensionProperties)realGipa(gInst, "vkEnumerateDeviceExtensionProperties");
    if (!getenv("MEMTEST_PRIORITY")) {
        return r(p, layer, n, e);
    }
    if (!e) {
        VkResult x = r(p, layer, n, e);
        ++*n;
        return x;
    }
    uint32_t have = *n - 1;
    VkResult x = r(p, layer, &have, e);
    e[have] = {};
    strcpy(e[have].extensionName, "VK_EXT_global_priority");
    *n = have + 1;
    return x;
}
static VKAPI_ATTR void VKAPI_CALL w_vkGetPhysicalDeviceMemoryProperties(VkPhysicalDevice p, VkPhysicalDeviceMemoryProperties* m) {
    auto r = (PFN_vkGetPhysicalDeviceMemoryProperties)realGipa(gInst, "vkGetPhysicalDeviceMemoryProperties");
    r(p, m);
    if (amd()) {
        m->memoryTypes[1] = m->memoryTypes[0];
        m->memoryTypes[1].propertyFlags &= ~(VkMemoryPropertyFlags)VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
        m->memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
        m->memoryTypeCount = 2;
    }
}
static std::map<std::string, void*>& table() {
#define P(c, d, I, T) {#c, (void*)w_##c}, {#d, (void*)w_##d},
#define W(n) {#n, (void*)w_##n}
    static std::map<std::string, void*> t = {PAIRS(P) W(vkAllocateMemory), W(vkFreeMemory), W(vkBindBufferMemory), W(vkBindImageMemory), W(vkGetBufferMemoryRequirements),
        W(vkGetImageMemoryRequirements), W(vkMapMemory), W(vkQueueSubmit), W(vkAllocateDescriptorSets), W(vkAllocateCommandBuffers), W(vkBeginCommandBuffer),
        W(vkCreateComputePipelines), W(vkDestroyPipeline), W(vkDestroyDevice)};
    return t;
}
static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL w_vkGetDeviceProcAddr(VkDevice d, const char* n) {
    auto it = table().find(n);
    return it != table().end() ? (PFN_vkVoidFunction)it->second : realGdpa(d, n);
}
static VKAPI_ATTR VkResult VKAPI_CALL w_vkCreateInstance(const VkInstanceCreateInfo* i, const VkAllocationCallbacks* a, VkInstance* o) {
    VkResult x = ((PFN_vkCreateInstance)realGipa(nullptr, "vkCreateInstance"))(i, a, o);
    gInst = *o;
    realGdpa = (PFN_vkGetDeviceProcAddr)realGipa(gInst, "vkGetDeviceProcAddr");
    return x;
}
static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL w_vkGetInstanceProcAddr(VkInstance i, const char* n) {
    std::string s = n;
    return s == "vkCreateInstance" ? (PFN_vkVoidFunction)w_vkCreateInstance
           : s == "vkCreateDevice" ? (PFN_vkVoidFunction)w_vkCreateDevice
           : s == "vkGetDeviceProcAddr" ? (PFN_vkVoidFunction)w_vkGetDeviceProcAddr
           : s == "vkEnumerateDeviceExtensionProperties" ? (PFN_vkVoidFunction)w_vkEnumerateDeviceExtensionProperties
           : s == "vkGetPhysicalDeviceMemoryProperties" ? (PFN_vkVoidFunction)w_vkGetPhysicalDeviceMemoryProperties
           : realGipa(i, n);
}
HMODULE LoadLibraryExW(const wchar_t*, void*, DWORD) {
    void* m = dlopen("libvulkan.so.1", RTLD_NOW);
    realGipa = m ? (PFN_vkGetInstanceProcAddr)dlsym(m, "vkGetInstanceProcAddr") : nullptr;
    return m;
}
void* GetProcAddress(HMODULE, const char*) {
    return (void*)w_vkGetInstanceProcAddr;
}

// ---------------------------------------------------------------- the DLL's interface, with plain pointers for handles
typedef void* H;
extern "C" {
int rtContextCreate(H*); int rtContextDestroy(H); void rtContextGetErrorString(H, int, const char**);
int rtContextSetEntryPointCount(H, unsigned); int rtContextSetRayTypeCount(H, unsigned); int rtContextSetRayGenerationProgram(H, unsigned, H);
int rtContextSetMissProgram(H, unsigned, H); int rtContextLaunch2D(H, unsigned, size_t, size_t); int rtContextDeclareVariable(H, const char*, H*);
int rtContextRemoveVariable(H, H); int rtGeometryInstanceDeclareVariable(H, const char*, H*); int rtVariableSetObject(H, H); int rtVariableSet1i(H, int);
int rtVariableSet1f(H, float); int rtVariableSet3f(H, float, float, float); int rtVariableSet4fv(H, const float*); int rtVariableSetMatrix3x3fv(H, int, const float*);
int rtProgramCreateFromPTXFile(H, const char*, const char*, H*); int rtBufferCreate(H, unsigned, H*); int rtBufferSetFormat(H, unsigned);
int rtBufferSetElementSize(H, size_t); int rtBufferSetSize1D(H, size_t); int rtBufferSetSize2D(H, size_t, size_t); int rtBufferSetSize3D(H, size_t, size_t, size_t);
int rtBufferSetMipLevelCount(H, unsigned); int rtBufferMap(H, void**); int rtBufferMapEx(H, unsigned, unsigned, void*, void**); int rtBufferUnmap(H);
int rtBufferGetId(H, int*); int rtBufferDestroy(H); int rtTextureSamplerCreate(H, H*); int rtTextureSamplerDestroy(H); int rtTextureSamplerGetId(H, int*);
int rtTextureSamplerSetReadMode(H, int); int rtTextureSamplerSetBuffer(H, unsigned, unsigned, H); int rtTextureSamplerSetFilteringModes(H, int, int, int);
int rtAccelerationCreate(H, H*); int rtAccelerationMarkDirty(H); int rtGroupCreate(H, H*); int rtGeometryGroupCreate(H, H*); int rtGroupSetAcceleration(H, H);
int rtGroupSetChildCount(H, unsigned); int rtGroupSetChild(H, unsigned, H); int rtGeometryInstanceCreate(H, H*); int rtGeometryInstanceSetGeometry(H, H);
int rtGeometryInstanceSetMaterialCount(H, unsigned); int rtGeometryInstanceSetMaterial(H, unsigned, H); int rtMaterialCreate(H, H*);
int rtMaterialSetAnyHitProgram(H, unsigned, H); int rtMaterialSetClosestHitProgram(H, unsigned, H); int rtGeometryCreate(H, H*); int rtGeometryTrianglesCreate(H, H*);
int rtGeometrySetPrimitiveCount(H, unsigned); int rtGeometrySetBoundingBoxProgram(H, H); int rtGeometrySetIntersectionProgram(H, H);
int rtAccelerationSetProperty(H, const char*, const char*); int rtGeometryDeclareVariable(H, const char*, H*);
int rtGeometryTrianglesSetAttributeProgram(H, H); int rtGeometryTrianglesSetVertices(H, unsigned, H, size_t, size_t, unsigned);
int rtGeometryTrianglesSetTriangleIndices(H, H, size_t, size_t, unsigned);
}
enum { FLOAT1 = 0x101, FLOAT3 = 0x103, FLOAT4 = 0x104, INT1 = 0x115, INT3 = 0x117, UINT3 = 0x11B, UB2 = 0x10A, UB4 = 0x10C, HALF4 = 0x123, USER = 0x11D };

// Like Bakery, the scenes ignore failed calls and use whatever handle they got.
static int gErrors;
#define ok(x) do { gArmed = true; int result = (x); gArmed = false; gErrors += result != 0; } while (0)
struct Scene {
    H c = nullptr, sun = nullptr, sky = nullptr, vb = nullptr, ib = nullptr, image = nullptr, root = nullptr, accel = nullptr, tri = nullptr, inst = nullptr;
    std::vector<H> samplers, texBuffers;

    void object(const char* n, H o) {
        H v;
        ok(rtContextDeclareVariable(c, n, &v));
        ok(rtVariableSetObject(v, o));
    }
    H buffer(unsigned type, unsigned fmt, size_t w, size_t h, const void* data, size_t bytes, unsigned levels = 1) {
        H b;
        void* p;
        ok(rtBufferCreate(c, type, &b));
        ok(rtBufferSetFormat(b, fmt));
        if (fmt == USER) {
            ok(rtBufferSetElementSize(b, 16));
        }
        ok(rtBufferSetMipLevelCount(b, levels));
        ok(h ? rtBufferSetSize2D(b, w, h) : rtBufferSetSize1D(b, w));
        for (unsigned l = 0; l < levels; l++) {
            ok(rtBufferMapEx(b, 2, l, nullptr, &p));
            if (p) {
                if (data) {
                    memcpy(p, data, bytes);
                } else {
                    memset(p, 0, std::max<size_t>(w >> l, 1) * std::max<size_t>(h >> l, 1));
                }
                ok(rtBufferUnmap(b));
            }
        }
        return b;
    }
    H program(const char* f, const char* e) {
        H p;
        ok(rtProgramCreateFromPTXFile(c, f, e, &p));
        return p;
    }
    H sampler(H b, int mode) {
        H s;
        int id;
        ok(rtTextureSamplerCreate(c, &s));
        ok(rtTextureSamplerSetReadMode(s, mode));
        ok(rtTextureSamplerSetFilteringModes(s, 1, 1, 1));
        ok(rtTextureSamplerSetBuffer(s, 0, 0, b));
        ok(rtTextureSamplerGetId(s, &id));
        samplers.push_back(s);
        return s;
    }
    // the lightmap's points, all facing up, and the picture
    void surface(const std::vector<float>& pos) {
        std::vector<uint32_t> up(32 * 32, 0xff80ff80);
        object("uvpos", buffer(3, FLOAT3, 32, 32, pos.data(), pos.size() * 4));
        object("uvnormal", buffer(3, UB4, 32, 32, up.data(), up.size() * 4));
        image = buffer(3, HALF4, 32, 32, nullptr, 0);
    }
    uint64_t hash() {
        void* p;
        uint64_t h = 14695981039346656037ull;
        ok(rtBufferMap(image, &p));
        if (!p) {
            return 0;
        }
        for (size_t i = 0; i < 32 * 32 * 8; i++) {
            h = (h ^ ((uint8_t*)p)[i]) * 1099511628211ull;
        }
        ok(rtBufferUnmap(image));
        return h;
    }

    uint64_t run(bool custom) {
        uint64_t h = 0;
        ok(rtContextCreate(&c));
        ok(rtContextSetEntryPointCount(c, 2));
        ok(rtContextSetRayTypeCount(c, 2));
        sun = program("lmSun.ptx", "oxMain");
        sky = program("lmSkyTex.ptx", "oxMain");
        ok(rtContextSetRayGenerationProgram(c, 0, sun));
        ok(rtContextSetRayGenerationProgram(c, 1, sky));
        ok(rtContextSetMissProgram(c, 0, program("miss.ptx", "oxMain")));
        const float v[] = {-4, 1, -4, 4, 1, -4, 4, 1, 4, -4, 1, 4};
        const int t[] = {0, 1, 2, 0, 2, 3};
        vb = buffer(1, FLOAT3, 4, 0, v, sizeof(v));
        ib = buffer(1, INT3, 2, 0, t, sizeof(t));
        std::vector<float> pos(32 * 32 * 3);
        for (int i = 0; i < 32 * 32; i++) {
            pos[i * 3] = (float)(i % 32) / 4 - 6;
            pos[i * 3 + 2] = (float)(i / 32) / 4 - 4;
        }
        surface(pos);
        for (const char* n : {"image", "image_HDR"}) {
            object(n, image);
        }
        for (const char* n : {"image_Mask", "image_Dir", "rnd_seeds"}) {
            object(n, buffer(3, USER, 32, 32, nullptr, 0));
        }
        object("vertex_buffer", vb);
        object("index_buffer", ib);
        H var, mat, geom;
        ok(rtContextDeclareVariable(c, "samples", &var));
        ok(rtVariableSet1i(var, 1));
        ok(rtContextDeclareVariable(c, "imageEnabled", &var));
        ok(rtVariableSet1i(var, 4));
        ok(rtContextDeclareVariable(c, "directDir", &var));
        ok(rtVariableSet3f(var, 0.3f, -0.8f, 0.4f));
        ok(rtContextDeclareVariable(c, "directColor", &var));
        ok(rtVariableSet3f(var, 1, 0.5f, 0.25f));
        ok(rtContextDeclareVariable(c, "firstAlphaTriangle", &var));
        ok(rtVariableSet1i(var, 2));
        ok(rtMaterialCreate(c, &mat));
        ok(rtMaterialSetAnyHitProgram(mat, 0, program("clip_rtx.ptx", "oxMain")));
        ok(rtMaterialSetAnyHitProgram(mat, 1, program("shadow_rtx.ptx", "oxMain")));
        ok(rtGeometryTrianglesCreate(c, &tri));
        ok(rtGeometrySetPrimitiveCount(tri, 2));
        ok(rtGeometryTrianglesSetVertices(tri, 4, vb, 0, 12, FLOAT3));
        ok(rtGeometryTrianglesSetTriangleIndices(tri, ib, 0, 12, INT3));
        ok(rtGeometryTrianglesSetAttributeProgram(tri, program("attrib_trimesh.ptx", "interpolate")));
        ok(rtGeometryGroupCreate(c, &root));
        ok(rtAccelerationCreate(c, &accel));
        ok(rtGroupSetAcceleration(root, accel));
        ok(rtGroupSetChildCount(root, custom ? 3 : 1));
        for (int i = 0; i < (custom ? 3 : 1); i++) {
            geom = tri;
            if (i == 2) {
                // a terrain that hides behind the mesh, so that the picture stays the same
                std::vector<float> heights(9 * 9, 0.5f);
                H map = buffer(1, FLOAT1, 9, 9, heights.data(), 2 * 2 * 4, 3), field;
                void* all;
                ok(rtBufferMapEx(map, 0, 0, nullptr, &all));
                if (all) {
                    memcpy(all, heights.data(), 9 * 9 * 4);
                    ok(rtBufferUnmap(map));
                }
                sampler(map, 0);
                int id = 0;
                ok(rtTextureSamplerGetId(samplers.back(), &id));
                samplers.pop_back();
                ok(rtGeometryCreate(c, &geom));
                ok(rtGeometrySetPrimitiveCount(geom, 1));
                ok(rtGeometrySetBoundingBoxProgram(geom, program("heightfield.ptx", "bbox")));
                ok(rtGeometrySetIntersectionProgram(geom, program("heightfield.ptx", "intersect")));
                ok(rtAccelerationSetProperty(accel, "refit", "0"));
                ok(rtGeometryDeclareVariable(geom, "heightmap", &field));
                ok(rtVariableSet1i(field, id));
                ok(rtGeometryDeclareVariable(geom, "heightmapMaxMip", &field));
                ok(rtVariableSet1f(field, 2));
                ok(rtGeometryDeclareVariable(geom, "heightmapMin", &field));
                ok(rtVariableSet3f(field, -3, 1.5f, -3));
                ok(rtGeometryDeclareVariable(geom, "heightmapMax", &field));
                ok(rtVariableSet3f(field, 3, 2, 3));
            } else if (i) {
                ok(rtGeometryCreate(c, &geom));
                ok(rtGeometrySetPrimitiveCount(geom, 2));
                ok(rtGeometrySetBoundingBoxProgram(geom, program("trimesh.ptx", "bbox")));
                ok(rtGeometrySetIntersectionProgram(geom, program("trimesh.ptx", "intersect")));
            }
            ok(rtGeometryInstanceCreate(c, &inst));
            ok(rtGeometryInstanceSetGeometry(inst, geom));
            ok(rtGeometryInstanceSetMaterialCount(inst, 1));
            ok(rtGeometryInstanceSetMaterial(inst, 0, mat));
            ok(rtGroupSetChild(root, i, inst));
        }
        object("root", root);
        ok(rtContextLaunch2D(c, 0, 32, 32));
        h = hash();

        // textures: three channels, tightly packed mip levels, a cubemap, and enough of them to outgrow the first descriptor set
        std::vector<uint8_t> px(4096, 77);
        texBuffers = {buffer(1, FLOAT3, 5, 5, px.data(), 25 * 12), buffer(1, UB2, 5, 5, px.data(), 2, 3), buffer(1, UB4, 8, 8, px.data(), 4, 4)};
        H cube;
        ok(rtBufferCreate(c, 1 | 0x400000, &cube));
        ok(rtBufferSetFormat(cube, UB4));
        ok(rtBufferSetSize3D(cube, 4, 4, 6));
        for (int i = 0; i < 4; i++) {
            sampler(i < 3 ? texBuffers[i] : cube, 1);
        }
        object("sky", samplers[2]);
        ok(rtContextLaunch2D(c, 1, 32, 32));
        for (int i = 0; i < 70; i++) {
            sampler(texBuffers[i % 3], 1);
        }
        ok(rtContextLaunch2D(c, 1, 32, 32));
        h ^= hash() * 3;

        // moved mesh: the old vertex buffer goes away and a new one takes its place
        ok(rtBufferDestroy(vb));
        float w[12];
        for (int i = 0; i < 12; i++) {
            w[i] = v[i] * 0.5f;
        }
        w[1] = w[4] = w[7] = w[10] = 1;
        vb = buffer(1, FLOAT3, 4, 0, w, sizeof(w));
        object("vertex_buffer", vb);
        ok(rtGeometryTrianglesSetVertices(tri, 4, vb, 0, 12, FLOAT3));
        ok(rtAccelerationMarkDirty(accel));
        for (int i = 0; i < 40; i++) {
            ok(rtTextureSamplerDestroy(samplers[i]));
        }
        ok(rtBufferDestroy(texBuffers[1]));
        ok(rtContextLaunch2D(c, 0, 32, 32));
        uint64_t moved = hash();
        if (!gErrors && moved == h) {
            PROBLEM("the moved mesh gives the old picture");
        }
        ok(rtContextDestroy(c));
        return h ^ moved * 5;
    }
};

static uint64_t gGood;
static uint64_t scenario(bool custom) {
    gErrors = 0;
    gVkCount = 0;
    gNewCount = 0;
    gFailed.clear();
    uint64_t h = Scene().run(custom);
    if (!live.empty() || gDev) {
        PROBLEM("%zu Vulkan objects were still alive after the context was gone", live.size());
        live.clear();
    }
    ranges.clear();
    need.clear();
    memSize.clear();
    if (gGood && !gErrors && h != gGood) {
        PROBLEM("a failure of %s gives a wrong picture and no error", gFailed.empty() ? "a memory allocation" : gFailed.c_str());
        fflush(stdout);
        if (gFailed.empty()) {
            backtrace_symbols_fd(gThrown, gThrownFrames, 1);
        }
    }
    return h;
}

static void misuse() {
    H c, b, s, g, v, i;
    void* p;
    int id;
    rtContextCreate(&c);
#define BAD(x) do { if (!(x)) { PROBLEM("accepted: " #x); } } while (0)
    rtBufferCreate(c, 3, &b);
    rtBufferSetFormat(b, FLOAT4);
    BAD(rtBufferSetSize3D(b, (size_t)1 << 40, 1, 1));
    BAD(rtBufferSetSize2D(b, SIZE_MAX, SIZE_MAX));
    BAD(rtBufferSetElementSize(b, SIZE_MAX));
    BAD(rtBufferSetMipLevelCount(b, 4000000000u));
    BAD(rtBufferMapEx(b, 2, 7, nullptr, &p));
    BAD(rtBufferUnmap(b));
    rtBufferSetSize1D(b, 10);
    rtBufferMap(b, &p);
    memset(p, 1, 160);
    BAD(rtBufferSetFormat(b, INT1));
    BAD(rtBufferSetSize1D(b, 5));
    BAD(rtBufferSetElementSize(b, 5));
    memset(p, 2, 160);              // still the caller's memory
    rtBufferUnmap(b);
    BAD(rtContextSetEntryPointCount(c, 4000000000u));
    BAD(rtContextSetRayTypeCount(c, 4000000000u));
    BAD(rtContextSetRayGenerationProgram(c, 5, nullptr));
    BAD(rtContextSetMissProgram(c, 5, nullptr));
    BAD(rtContextLaunch2D(c, 0, 8, 8));
    BAD(rtContextLaunch2D(c, 4000000000u, 8, 8));
    rtGroupCreate(c, &g);
    BAD(rtGroupSetChildCount(g, 4000000000u));
    BAD(rtGroupSetChild(g, 3, nullptr));
    rtGeometryInstanceCreate(c, &i);
    BAD(rtGeometryInstanceSetMaterialCount(i, 4000000000u));
    BAD(rtGeometryInstanceSetMaterial(i, 3, nullptr));
    rtContextDeclareVariable(c, "x", &v);
    BAD(rtVariableSet4fv(v, nullptr));
    BAD(rtVariableSetMatrix3x3fv(v, 0, nullptr));
    rtContextRemoveVariable(c, v);
    rtBufferGetId(b, &id);
    rtTextureSamplerCreate(c, &s);
    rtTextureSamplerSetBuffer(s, 0, 0, b);
    rtBufferDestroy(b);
    rtTextureSamplerDestroy(s);
    BAD(rtProgramCreateFromPTXFile(c, "no such file", "x", &p));
    BAD(p != nullptr ? 0 : 1);
    BAD(rtProgramCreateFromPTXFile(c, "miss.ptx", "no such program", &p));
    rtContextDestroy(c);
    for (int k = 0; k < 4; k++) {
        // meshes and textures whose sizes do not fit their data
        Scene t;
        rtContextCreate(&t.c);
        rtContextSetEntryPointCount(t.c, 1);
        rtContextSetRayTypeCount(t.c, 2);
        rtContextSetRayGenerationProgram(t.c, 0, t.program("lmSun.ptx", "oxMain"));
        float f[12] = {};
        int idx[6] = {0, 1, 2, 0, 1, 2};
        t.vb = t.buffer(1, FLOAT3, 4, 0, f, sizeof(f));
        t.ib = t.buffer(1, INT3, 2, 0, idx, sizeof(idx));
        rtGeometryTrianglesCreate(t.c, &t.tri);
        rtGeometrySetPrimitiveCount(t.tri, k == 0 ? 1000000 : 2);
        rtGeometryTrianglesSetVertices(t.tri, k == 1 ? 1000000 : 4, t.vb, 0, 12, FLOAT3);
        rtGeometryTrianglesSetTriangleIndices(t.tri, t.ib, k == 2 ? (size_t)1 << 40 : 0, 12, INT3);
        rtGeometryGroupCreate(t.c, &t.root);
        rtGroupSetChildCount(t.root, 1);
        rtGeometryInstanceCreate(t.c, &t.inst);
        rtGeometryInstanceSetGeometry(t.inst, t.tri);
        rtGroupSetChild(t.root, 0, t.inst);
        t.object("root", t.root);
        if (k == 3) {
            H cube;
            rtBufferCreate(t.c, 1 | 0x400000, &cube);
            rtBufferSetFormat(cube, UB4);
            rtBufferSetSize3D(cube, 4, 4, 1);
            t.sampler(cube, 1);
        }
        BAD(rtContextLaunch2D(t.c, 0, 8, 8));
        rtContextDestroy(t.c);
    }
}

static void terrain(int n) {
    // the picture must not depend on how the mesh is split
    Scene t;
    gErrors = 0;
    gPeakBytes = 0;
    ok(rtContextCreate(&t.c));
    ok(rtContextSetEntryPointCount(t.c, 1));
    ok(rtContextSetRayTypeCount(t.c, 2));
    ok(rtContextSetRayGenerationProgram(t.c, 0, t.program("lmSun.ptx", "oxMain")));
    ok(rtContextSetMissProgram(t.c, 0, t.program("miss.ptx", "oxMain")));
    auto height = [&](double x, double z) { return (float)(1.2 * std::sin(x * 1.7) * std::cos(z * 1.3) + 0.3 * std::sin(x * 9 + z * 5)); };
    size_t verts = (size_t)(n + 1) * (n + 1);
    uint32_t tris = (uint32_t)n * n * 2;
    void* p;
    ok(rtBufferCreate(t.c, 1, &t.vb));
    ok(rtBufferSetFormat(t.vb, FLOAT3));
    ok(rtBufferSetSize1D(t.vb, verts));
    ok(rtBufferMap(t.vb, &p));
    for (size_t i = 0; i < verts; i++) {
        float* v = (float*)p + i * 3;
        v[0] = (float)(i % (n + 1)) * 8 / n - 4;
        v[2] = (float)(i / (n + 1)) * 8 / n - 4;
        v[1] = height(v[0], v[2]);
    }
    ok(rtBufferUnmap(t.vb));
    ok(rtBufferCreate(t.c, 1, &t.ib));
    ok(rtBufferSetFormat(t.ib, INT3));
    ok(rtBufferSetSize1D(t.ib, tris));
    ok(rtBufferMap(t.ib, &p));
    int* q = (int*)p;
    for (int z = 0; z < n; z++) {
        for (int x = 0; x < n; x++) {
            int a = z * (n + 1) + x, c = a + n + 1;
            for (int k : {a, a + 1, c, c, a + 1, c + 1}) {
                *q++ = k;
            }
        }
    }
    ok(rtBufferUnmap(t.ib));
    std::vector<float> pos(32 * 32 * 3);
    for (int i = 0; i < 32 * 32; i++) {
        pos[i * 3] = (float)(i % 32) / 4 - 3.9f;
        pos[i * 3 + 2] = (float)(i / 32) / 4 - 3.9f;
        pos[i * 3 + 1] = height(pos[i * 3], pos[i * 3 + 2]) + 0.05f;
    }
    t.surface(pos);
    t.object("image", t.image);
    t.object("image_HDR", t.image);
    for (const char* s : {"image_Mask", "image_Dir", "rnd_seeds"}) {
        t.object(s, t.buffer(3, USER, 32, 32, nullptr, 0));
    }
    t.object("vertex_buffer", t.vb);
    t.object("index_buffer", t.ib);
    H var, mat;
    ok(rtContextDeclareVariable(t.c, "samples", &var));
    ok(rtVariableSet1i(var, 1));
    ok(rtContextDeclareVariable(t.c, "imageEnabled", &var));
    ok(rtVariableSet1i(var, 4));
    ok(rtContextDeclareVariable(t.c, "directDir", &var));
    ok(rtVariableSet3f(var, 0.8f, -0.45f, 0.4f));
    ok(rtContextDeclareVariable(t.c, "directColor", &var));
    ok(rtVariableSet3f(var, 1, 0.5f, 0.25f));
    ok(rtContextDeclareVariable(t.c, "firstAlphaTriangle", &var));
    ok(rtVariableSet1i(var, getenv("MEMTEST_FIRST_ALPHA") ? atoi(getenv("MEMTEST_FIRST_ALPHA")) : (int)tris));
    ok(rtMaterialCreate(t.c, &mat));
    ok(rtMaterialSetAnyHitProgram(mat, 0, t.program("clip_rtx.ptx", "oxMain")));
    ok(rtMaterialSetAnyHitProgram(mat, 1, t.program("shadow_rtx.ptx", "oxMain")));
    ok(rtGeometryTrianglesCreate(t.c, &t.tri));
    ok(rtGeometrySetPrimitiveCount(t.tri, tris));
    ok(rtGeometryTrianglesSetVertices(t.tri, (unsigned)verts, t.vb, 0, 12, FLOAT3));
    ok(rtGeometryTrianglesSetTriangleIndices(t.tri, t.ib, 0, 12, INT3));
    ok(rtGeometryTrianglesSetAttributeProgram(t.tri, t.program("attrib_trimesh.ptx", "interpolate")));
    ok(rtGeometryGroupCreate(t.c, &t.root));
    ok(rtGroupSetChildCount(t.root, 1));
    ok(rtGeometryInstanceCreate(t.c, &t.inst));
    ok(rtGeometryInstanceSetGeometry(t.inst, t.tri));
    ok(rtGeometryInstanceSetMaterialCount(t.inst, 1));
    ok(rtGeometryInstanceSetMaterial(t.inst, 0, mat));
    ok(rtGroupSetChild(t.root, 0, t.inst));
    t.object("root", t.root);
    int before = gErrors;
    ok(rtContextLaunch2D(t.c, 0, 32, 32));
    const char* e = "";
    if (gErrors > before) {
        rtContextGetErrorString(t.c, 0x502, &e);
    }
    uint64_t h = t.hash();
    float lit = 0;
    if (!rtBufferMap(t.image, &p)) {
        // lmSun writes four half floats per pixel, packed
        for (int i = 0; i < 32 * 32; i++) {
            lit += ((uint16_t*)p)[i * 4] != 0;
        }
        rtBufferUnmap(t.image);
    }
    printf("terrain with %u triangles: %d errors, picture %016llx, %.0f%% lit, peak %.0f MB of GPU memory %s\n", tris, gErrors, (unsigned long long)h, lit / 10.24, (double)gPeakBytes / 1048576, e);
    rtContextDestroy(t.c);
}

double runSpeedTest();      // speed.cpp

int main(int argc, char** argv) {
    if (argc < 3 || chdir(argv[1])) {
        printf("see the first lines of memtest.cpp\n");
        return 2;
    }
    setvbuf(stdout, nullptr, _IOLBF, 0);
    std::string mode = argv[2];
    auto arg = [&](int i, long d) { return argc > i ? atol(argv[i]) : d; };
    uint64_t good[2];
    for (int k = 0; k < 2; k++) {
        good[k] = scenario(k);
        printf("clean run %d: %ld Vulkan calls that can fail, %ld allocations, %d errors, peak %.0f MB of GPU memory, picture %016llx\n", k, gVkCount, gNewCount.load(), gErrors,
               (double)gPeakBytes / 1048576, (unsigned long long)good[k]);
        if (gErrors) {
            PROBLEM("errors in a clean run");
        }
    }
    gGood = good[1];
    long calls = gVkCount, allocs = gNewCount;
    int runs = 0, reported = 0;
    if (mode == "vk") {
        for (long n = arg(3, 0); n < calls; n += arg(4, 1)) {
            gVkLeft = n;
            scenario(true);
            gVkLeft = -1;
            runs++;
            reported += gErrors > 0;
        }
    } else if (mode == "new") {
        std::mt19937_64 rnd(arg(3, 1));
        for (long n = 0; n < arg(4, 50); n++) {
            gNewLeft = (long)(rnd() % (uint64_t)allocs);
            scenario(true);
            gNewLeft = -1;
            runs++;
            reported += gErrors > 0;
        }
    } else if (mode == "loop") {
        size_t first = 0;
        for (long n = 0; n < arg(3, 20); n++) {
            if (scenario(true) != good[1]) {
                PROBLEM("the picture changed");
            }
            runs++;
            size_t used = mallinfo2().uordblks;
            if (n == 2) {
                first = used;
            }
            if (n % 5 == 2) {
                printf("after %ld runs: %.2f MB of heap in use, GPU memory in use %llu\n", n + 1, (double)used / 1048576, (unsigned long long)gLiveBytes);
            }
        }
        (void)first;
    } else if (mode == "terrain") {
        terrain((int)arg(3, 1024));
    } else if (mode == "speed") {
        // the speed test, with each Vulkan call and some allocations failing once
        auto run = [&]() {
            uint64_t before = gLiveBytes;
            runs++;
            gArmed = true;
            try {
                if (runSpeedTest() <= 0) {
                    PROBLEM("no speed");
                }
            } catch (std::exception&) {
                reported++;
            }
            gArmed = false;
            gVkLeft = -1;
            gNewLeft = -1;
            if (gLiveBytes != before) {
                PROBLEM("GPU memory is still in use");
            }
        };
        gVkCount = 0;
        gNewCount = 0;
        run();
        long c = gVkCount, a = gNewCount;
        printf("clean speed test: %ld Vulkan calls, %ld allocations, %d failed\n", c, a, reported);
        for (long n = 0; n < c; n++) {
            gVkLeft = n;
            run();
        }
        std::mt19937_64 rnd(1);
        for (long n = 0; n < arg(3, 100); n++) {
            gNewLeft = (long)(rnd() % (uint64_t)a);
            run();
        }
    } else if (mode == "misuse") {
        misuse();
    }
    if (scenario(true) != good[1]) {
        PROBLEM("a clean run after the failures gives another picture");
    }
    printf("%s: %d runs, %d of them reported an error to the caller, %d problems\n", mode.c_str(), runs, reported, gProblems);
    fflush(stdout);
    return gProblems ? 1 : 0;
}
