// Minimal Vulkan layer for the OptiX replacement
#pragma once
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <cstdint>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#define VK_FUNCS(X) \
    X(vkGetDeviceQueue) X(vkCreateCommandPool) X(vkAllocateCommandBuffers) X(vkBeginCommandBuffer) X(vkEndCommandBuffer) \
    X(vkResetCommandBuffer) X(vkQueueSubmit) X(vkCreateFence) X(vkWaitForFences) X(vkResetFences) X(vkCreateBuffer) X(vkDestroyBuffer) \
    X(vkGetBufferMemoryRequirements) X(vkAllocateMemory) X(vkFreeMemory) X(vkBindBufferMemory) X(vkMapMemory) X(vkGetBufferDeviceAddress) \
    X(vkCmdCopyBuffer) X(vkCmdFillBuffer) X(vkCmdPipelineBarrier) X(vkCreateImage) X(vkDestroyImage) X(vkGetImageMemoryRequirements) X(vkBindImageMemory) \
    X(vkCreateImageView) X(vkDestroyImageView) X(vkCreateSampler) X(vkDestroySampler) X(vkCmdCopyBufferToImage) \
    X(vkCreateDescriptorSetLayout) X(vkDestroyDescriptorSetLayout) X(vkCreatePipelineLayout) X(vkDestroyPipelineLayout) X(vkCreateDescriptorPool) \
    X(vkDestroyDescriptorPool) X(vkAllocateDescriptorSets) X(vkUpdateDescriptorSets) X(vkCreateShaderModule) X(vkDestroyShaderModule) \
    X(vkCreateComputePipelines) X(vkDestroyPipeline) X(vkCmdBindPipeline) X(vkCmdBindDescriptorSets) X(vkCmdUpdateBuffer) X(vkCmdPushConstants) X(vkCmdDispatch) \
    X(vkCreatePipelineCache) X(vkGetPipelineCacheData) X(vkDestroyPipelineCache) X(vkDeviceWaitIdle) X(vkDestroyDevice) X(vkDestroyCommandPool) \
    X(vkDestroyFence) X(vkInvalidateMappedMemoryRanges) X(vkFlushMappedMemoryRanges) \
    X(vkCreateAccelerationStructureKHR) X(vkDestroyAccelerationStructureKHR) X(vkGetAccelerationStructureBuildSizesKHR) \
    X(vkCmdBuildAccelerationStructuresKHR) X(vkGetAccelerationStructureDeviceAddressKHR) X(vkCmdWriteAccelerationStructuresPropertiesKHR) \
    X(vkCmdCopyAccelerationStructureKHR) X(vkCreateQueryPool) X(vkDestroyQueryPool) X(vkCmdResetQueryPool) X(vkGetQueryPoolResults)

#define VK_INST_FUNCS(X) \
    X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties) X(vkGetPhysicalDeviceProperties2) X(vkGetPhysicalDeviceFeatures2) \
    X(vkGetPhysicalDeviceMemoryProperties) X(vkGetPhysicalDeviceMemoryProperties2) X(vkGetPhysicalDeviceQueueFamilyProperties) X(vkCreateDevice) X(vkGetDeviceProcAddr) \
    X(vkEnumerateDeviceExtensionProperties) X(vkGetPhysicalDeviceFormatProperties)

#define X(n) extern PFN_##n n;
VK_FUNCS(X)
VK_INST_FUNCS(X)
#undef X

struct GpuError : std::runtime_error {
    VkResult code;
    GpuError(const std::string& s, VkResult c) : std::runtime_error(s), code(c) {}
};

extern const char* const kVersion;

// What the window in Unity's Bakery menu saved. Read once by each process, so a change counts from the next bake step on.
struct Settings {
    std::string gpu, gpuName;       // ID of the chosen card; empty: the fastest one
    bool debug = false;             // log everything, not only errors
    bool cpuDenoiser = false;
};
const Settings& settings();
void logf(const char* fmt, ...);    // only written in debug mode
void errorf(const char* fmt, ...);  // always written, with the version and the card
const std::wstring& cacheDir();
uint64_t hash64(const void* p, size_t n, uint64_t h = 14695981039346656037ull);
// A missing, damaged or outdated cache file gives an empty result.
std::vector<char> readCache(const std::wstring& name, uint64_t key);
void writeCache(const std::wstring& name, uint64_t key, const void* data, size_t size);

struct MemBlock {
    VkDeviceMemory mem = VK_NULL_HANDLE;
    VkDeviceSize size = 0;
    std::map<VkDeviceSize, VkDeviceSize> freeRanges;    // offset -> size
};

struct Allocation {
    VkDeviceMemory mem = VK_NULL_HANDLE;
    VkDeviceSize offset = 0, size = 0;
    MemBlock* block = nullptr;                          // null for dedicated memory
    bool video = false;             // counts as video memory
};

struct GpuBuffer {
    VkBuffer buf = VK_NULL_HANDLE;
    Allocation mem;
    VkDeviceSize size = 0;
    VkDeviceAddress addr = 0;
    void* mapped = nullptr;
};

struct GpuDeviceInfo {
    VkPhysicalDevice phys = VK_NULL_HANDLE;
    std::string name;
    uint32_t vendor = 0;
    VkPhysicalDeviceType type = VK_PHYSICAL_DEVICE_TYPE_OTHER;
    uint64_t memory = 0;
    uint32_t driver = 0;
    std::string id;                                     // stays the same after a restart
    uint8_t uuid[VK_UUID_SIZE] = {}, luid[VK_LUID_SIZE] = {};
    bool hasLuid = false;
    double speed = 0;                                   // rays per second; 0: not tested, negative: failed
    bool usable = false;
    std::string why;                                    // reason if not usable
};

// What Bakery's "GPU priority" setting means here
struct Priority {
    const char* name;
    bool low;               // ask the driver to run other programs first
    double pieceMs;         // aimed length of one piece of GPU work
    int inFlight;           // pieces handed to the GPU at once; with more than one it does not idle in between
};
// Puts the card to use first. test measures one that has no saved result yet, and may throw.
double speedTest(const GpuDeviceInfo& d);           // in optix6.cpp
void chooseDevice(std::vector<GpuDeviceInfo>& list, double (*test)(const GpuDeviceInfo&));
const Priority& bakeryPriority();       // from the settings file of the running bake

struct Gpu {
    static const int kSlots = 3;
    struct Slot {
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        VkFence fence = VK_NULL_HANDLE;
        bool busy = false;
        double t0 = 0, pixels = 0, samples = 0;
    };
    Slot slots[kSlots];
    int current = 0;                                    // the slot that is being recorded
    double lastDone = 0;
    GpuDeviceInfo info;
    VkDevice dev = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkPipelineCache pcache = VK_NULL_HANDLE;
    VkPhysicalDeviceMemoryProperties memProps{};
    uint32_t scratchAlign = 256;
    bool floatControls = false;
    bool memoryBudget = false;
    bool lowPriority = false;                           // the driver lets other programs go first
    bool pcacheDirty = false;
    bool loaded = false;                                // the device functions are usable
    uint32_t maxImage2D = 0, maxImageCube = 0;
    uint64_t maxAllocation = 0;                         // largest single allocation, 2 GB with AMD's own driver
    uint64_t used = 0;                                  // bytes of video memory allocated at the moment
    uint64_t pcacheKey = 0;
    std::map<uint32_t, std::vector<std::unique_ptr<MemBlock>>> blocks;  // key: memory type * 2 + isImage
    GpuBuffer upBuf, downBuf;
    struct Pending {
        VkBuffer buf;
        std::vector<uint32_t> data;
    };
    std::vector<Pending> pending;                       // small writes that go along with the next submission
    uint64_t submissions = 0;
    double gpuMs = 0, longestMs = 0;                    // for the summary in the log

    static std::vector<GpuDeviceInfo>& devices();       // enumerates once
    Gpu() {}
    Gpu(const GpuDeviceInfo& d, bool wantLowPriority);
    Gpu(const Gpu&) = delete;
    Gpu& operator=(const Gpu&) = delete;
    ~Gpu();
    uint32_t memType(uint32_t bits, VkMemoryPropertyFlags want, VkMemoryPropertyFlags prefer);
    Allocation alloc(const VkMemoryRequirements& r, uint32_t type, bool image);
    void release(Allocation& a);
    void allocateMemory(const VkMemoryAllocateInfo& info, VkDeviceMemory& mem);
    enum Kind { Local, Upload, Readback };
    GpuBuffer createBuffer(VkDeviceSize size, VkBufferUsageFlags usage, Kind kind);
    void destroy(GpuBuffer& b);
    VkCommandBuffer begin();
    void submit();                                      // submits and waits
    void send();                                        // submits only
    double wait(int slot);                              // returns how long the GPU worked on it, in ms
    void waitAll();
    void update(const GpuBuffer& dst, const std::vector<uint32_t>& data);     // takes effect with the next submission
    void upload(const GpuBuffer& dst, const void* src, VkDeviceSize size, VkDeviceSize offset = 0);
    void download(const GpuBuffer& src, void* dst, VkDeviceSize size, VkDeviceSize offset = 0);
    void copy(const GpuBuffer& src, const GpuBuffer& dst, VkDeviceSize size);
    uint64_t availableMemory();
    void savePipelineCache();
};

// A temporary buffer that is also freed when an error ends the work early.
struct ScopedBuffer {
    Gpu& gpu;
    GpuBuffer b;
    explicit ScopedBuffer(Gpu& g) : gpu(g) {}
    ScopedBuffer(Gpu& g, VkDeviceSize size, VkBufferUsageFlags usage, Gpu::Kind kind) : gpu(g), b(g.createBuffer(size, usage, kind)) {}
    ScopedBuffer(const ScopedBuffer&) = delete;
    ScopedBuffer& operator=(const ScopedBuffer&) = delete;
    ~ScopedBuffer() {
        gpu.destroy(b);
    }
};

void vkCheck(VkResult r, const char* what);
double nowMs();

// Creates a Vulkan object. The handle is only stored on success: after a failed call its value is undefined.
template <class F, class D, class I, class T> void vkMake(F create, D dev, const I& info, T& out, const char* what) {
    T h = VK_NULL_HANDLE;
    vkCheck(create(dev, &info, nullptr, &h), what);
    out = h;
}
