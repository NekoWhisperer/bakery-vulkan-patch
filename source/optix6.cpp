// optix.6.0.0.dll replacement: the subset of the OptiX 6 host API that Bakery uses, on Vulkan ray queries.
#include "gpu.hpp"
#include "ptx.hpp"
#include "version.h"
#include "glslang/Public/ResourceLimits.h"
#include "glslang/Public/ShaderLang.h"
#include "SPIRV/GlslangToSpv.h"
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <fstream>
#include <set>
#include <sstream>

const char* const kVersion = BAKERYVK_VERSION;
typedef size_t RTsize;
enum RTresult {
    RT_SUCCESS = 0, RT_ERROR_INVALID_CONTEXT = 0x500, RT_ERROR_INVALID_VALUE = 0x501, RT_ERROR_MEMORY_ALLOCATION_FAILED = 0x502,
    RT_ERROR_TYPE_MISMATCH = 0x503, RT_ERROR_INVALID_SOURCE = 0x507, RT_ERROR_NO_DEVICE = 0x601, RT_ERROR_FILE_NOT_FOUND = 0x604, RT_ERROR_ALREADY_MAPPED = 0x605,
    RT_ERROR_LAUNCH_FAILED = 0x900, RT_ERROR_NOT_SUPPORTED = 0xA00
};
enum { FMT_FLOAT = 0x101, FMT_BYTE = 0x105, FMT_UBYTE = 0x109, FMT_SHORT = 0x10D, FMT_USHORT = 0x111, FMT_INT = 0x115, FMT_UINT = 0x119, FMT_USER = 0x11D, FMT_BUFFER_ID = 0x11E, FMT_PROGRAM_ID = 0x11F, FMT_HALF = 0x120, FMT_LL = 0x124, FMT_ULL = 0x128 };
enum { BUF_OUTPUT = 2, BUF_CUBEMAP = 0x400000 };

struct Ctx;
enum ObjType { T_CONTEXT, T_BUFFER, T_VARIABLE, T_PROGRAM, T_SAMPLER, T_MATERIAL, T_GEOMETRY, T_TRIANGLES, T_INSTANCE, T_GGROUP, T_GROUP, T_ACCEL, T_OTHER };

struct Obj {
    ObjType type;
    Ctx* ctx;
    Obj(ObjType t, Ctx* c) : type(t), ctx(c) {}
    virtual ~Obj() {}
};

struct Variable : Obj {
    std::string name;
    uint32_t data[16] = {};
    Obj* obj = nullptr;
    Variable(Ctx* c, const char* n) : Obj(T_VARIABLE, c), name(n) {}
};
typedef std::map<std::string, Variable*> VarMap;

struct Buffer : Obj {
    uint32_t desc = 0;
    uint32_t format = 0x100;
    size_t userSize = 0;
    size_t w = 0, h = 1, d = 1;
    uint32_t dims = 1, levels = 1;
    int id = 0;
    std::vector<uint8_t> host;      // the CPU's copy, unless it is in "direct"
    GpuBuffer direct;               // for large buffers: system memory that the GPU can copy from and to by itself
    bool hostValid = false;         // host copy matches the contents
    bool gpuValid = false;          // GPU copy matches the contents
    int mapCount = 0;
    bool mapWrites = false;
    uint64_t version = 0;           // changes with the contents and is never shared by two buffers
    GpuBuffer gpu;
    explicit Buffer(Ctx* c) : Obj(T_BUFFER, c) {
        touch();
    }

    void touch() {
        static uint64_t last = 0;
        version = ++last;
    }

    size_t elementSize() const {
        if (format == FMT_USER) {
            return userSize;
        }
        if (format == FMT_BUFFER_ID || format == FMT_PROGRAM_ID) {
            return 4;
        }
        static const struct { uint32_t base; int sz; } t[] = {{FMT_FLOAT, 4}, {FMT_BYTE, 1}, {FMT_UBYTE, 1}, {FMT_SHORT, 2}, {FMT_USHORT, 2}, {FMT_INT, 4}, {FMT_UINT, 4}, {FMT_HALF, 2}, {FMT_LL, 8}, {FMT_ULL, 8}};
        for (auto& e : t) {
            if (format >= e.base && format < e.base + 4) {
                return (format - e.base + 1) * e.sz;
            }
        }
        return 0;
    }

    size_t levelBytes(uint32_t l) const {
        size_t depth = (desc & BUF_CUBEMAP) ? d : std::max<size_t>(d >> l, 1);
        if (w == 0 || h == 0 || d == 0) {
            return 0;
        }
        return std::max<size_t>(w >> l, 1) * std::max<size_t>(h >> l, 1) * depth * elementSize();
    }

    size_t levelOffset(uint32_t l) const {
        size_t o = 0;
        for (uint32_t i = 0; i < l; i++) {
            o += levelBytes(i);
        }
        return o;
    }

    size_t bytes() const {
        return levelOffset(levels);
    }

    uint8_t* data() {
        return direct.mapped ? (uint8_t*)direct.mapped : host.data();
    }
};

struct Sampler : Obj {
    int id = 0;
    Buffer* buffer = nullptr;
    int wrap[3] = {0, 0, 0};
    int minF = 1, magF = 1, mipF = 2;
    int readMode = 1, indexMode = 0;
    bool dirty = true;
    uint64_t seenVersion = 0;
    VkImage img = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkSampler smp = VK_NULL_HANDLE;
    Allocation mem;
    bool cube = false, integer = false;
    explicit Sampler(Ctx* c) : Obj(T_SAMPLER, c) {}
};

struct Program : Obj {
    ProgramRef info;
    explicit Program(Ctx* c) : Obj(T_PROGRAM, c) {}
};

struct Material : Obj {
    std::map<uint32_t, Program*> ch, ah;
    explicit Material(Ctx* c) : Obj(T_MATERIAL, c) {}
};

struct GeometryBase : Obj {
    VarMap vars;
    bool triangles;                 // traced by the triangle hardware
    uint32_t prims = 0;
    Program* bbox = nullptr;
    Program* isect = nullptr;
    Program* attrib = nullptr;
    Buffer* vb = nullptr;
    Buffer* ib = nullptr;
    uint32_t vcount = 0;
    size_t voff = 0, vstride = 0, ioff = 0, istride = 0;
    GeometryBase(ObjType t, Ctx* c) : Obj(t, c), triangles(t == T_TRIANGLES) {}
};

struct Instance : Obj {
    VarMap vars;
    GeometryBase* geom = nullptr;
    std::vector<Material*> mats;
    explicit Instance(Ctx* c) : Obj(T_INSTANCE, c) {}
};

struct Accel : Obj {
    bool dirty = true;
    explicit Accel(Ctx* c) : Obj(T_ACCEL, c) {}
};

struct Group : Obj {
    std::vector<Obj*> kids;
    Accel* accel = nullptr;
    Group(ObjType t, Ctx* c) : Obj(t, c) {}
};

struct AccelStruct {
    VkAccelerationStructureKHR as = VK_NULL_HANDLE;
    GpuBuffer buf;
    VkDeviceAddress addr = 0;
};

static const uint32_t kPushBytes = 44;

struct Pipeline {
    LinkOutput link;
    VkPipeline pipe = VK_NULL_HANDLE;
    double msPerPixel = 0;          // measured cost, used to size dispatches
    double maxPixels = 256;         // most pixels in the next submission
    double msPerSample = 0;         // of one pixel, for programs that can stop between samples
};

// Drivers limit the size of a single memory block, so a large mesh becomes several structures.
struct Blas {
    uint32_t first;                 // index of the first primitive
    AccelStruct as;
};

struct BlasList {
    std::vector<Blas> parts;
    std::vector<GpuBuffer> pools;   // memory shared by the parts of a large mesh
};

struct Scene {
    struct Part {
        uint32_t instance, first;   // index into instances, index of the first primitive
    };
    std::vector<Part> parts;        // one per instance in the top level structure
    std::vector<Instance*> instances;
    std::map<GeometryBase*, BlasList> blas;
    std::map<GeometryBase*, std::pair<uint64_t, uint64_t>> blasVersion;
    AccelStruct tlas;
    bool valid = false;
};

struct Ctx : Obj {
    const Priority& priority;
    Gpu gpu;
    std::vector<std::unique_ptr<Obj>> objs;
    VarMap vars;
    std::vector<Program*> raygen;
    std::vector<Program*> miss;
    std::map<std::string, std::shared_ptr<PtxModule>> modules;
    std::map<std::string, std::shared_ptr<ProgramInfo>> programs;
    std::vector<Buffer*> buffers{nullptr};
    std::vector<Sampler*> samplers{nullptr};
    std::map<std::string, std::unique_ptr<Pipeline>> pipelines;
    std::map<Group*, Scene> scenes;
    std::string error;
    GpuBuffer sink, varBuf, idBuf, texInfo, pauseState, pauseCount;
    VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
    VkPipelineLayout pipeLayout = VK_NULL_HANDLE;
    VkDescriptorPool descPool = VK_NULL_HANDLE;
    VkDescriptorSet set = VK_NULL_HANDLE;
    uint32_t descTex = 0;
    uint64_t launches = 0, paused = 0;
    uint32_t partSize = 500000;     // triangles in one ray tracing structure
    bool boxesOnly = false;         // never use the triangle hardware for meshes with their own intersection program
    size_t directSize = 1 << 20;    // buffers from this size on are mapped in memory that the GPU can access

    explicit Ctx(const GpuDeviceInfo& d) : Obj(T_CONTEXT, nullptr), priority(bakeryPriority()), gpu(d, priority.low) {
        ctx = this;
        char b[16];
        if (GetEnvironmentVariableA("BAKERYVK_PART", b, sizeof(b)) - 1u < sizeof(b) - 1) {      // for tests
            partSize = std::max(1, atoi(b));
            directSize = 1;
        }
        boxesOnly = GetEnvironmentVariableA("BAKERYVK_BOXES", b, sizeof(b));                    // for tests
        sink = gpu.createBuffer(4096, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, Gpu::Local);
        try {
            vkCmdFillBuffer(gpu.begin(), sink.buf, 0, VK_WHOLE_SIZE, 0);
            gpu.submit();
        } catch (...) {
            gpu.destroy(sink);
            throw;
        }
    }

    template <class T> T* add(T* o) {
        std::unique_ptr<Obj> p(o);
        objs.push_back(std::move(p));
        return o;
    }

    void freeGpu(Sampler* s) {
        if (s->view) {
            vkDestroyImageView(gpu.dev, s->view, nullptr);
        }
        if (s->img) {
            vkDestroyImage(gpu.dev, s->img, nullptr);
        }
        if (s->smp) {
            vkDestroySampler(gpu.dev, s->smp, nullptr);
        }
        gpu.release(s->mem);
        s->view = VK_NULL_HANDLE;
        s->img = VK_NULL_HANDLE;
        s->smp = VK_NULL_HANDLE;
    }

    void freeAs(AccelStruct& a) {
        if (a.as) {
            vkDestroyAccelerationStructureKHR(gpu.dev, a.as, nullptr);
        }
        gpu.destroy(a.buf);
        a = AccelStruct();
    }

    void freeBlas(BlasList& list) {
        for (Blas& b : list.parts) {
            freeAs(b.as);
        }
        list.parts.clear();
        for (GpuBuffer& b : list.pools) {
            gpu.destroy(b);
        }
        list.pools.clear();
    }

    void freeDescriptors() {
        vkDestroyDescriptorPool(gpu.dev, descPool, nullptr);
        vkDestroyPipelineLayout(gpu.dev, pipeLayout, nullptr);
        vkDestroyDescriptorSetLayout(gpu.dev, setLayout, nullptr);
        descPool = VK_NULL_HANDLE;
        pipeLayout = VK_NULL_HANDLE;
        setLayout = VK_NULL_HANDLE;
        set = VK_NULL_HANDLE;
        descTex = 0;
        for (auto& p : pipelines) {
            if (p.second->pipe) {
                vkDestroyPipeline(gpu.dev, p.second->pipe, nullptr);
                p.second->pipe = VK_NULL_HANDLE;
            }
        }
    }

    ~Ctx() {
        gpu.savePipelineCache();
        vkDeviceWaitIdle(gpu.dev);
        freeDescriptors();
        for (auto& s : scenes) {
            for (auto& b : s.second.blas) {
                freeBlas(b.second);
            }
            freeAs(s.second.tlas);
        }
        for (auto& o : objs) {
            if (!o) {
                continue;
            }
            if (o->type == T_SAMPLER) {
                freeGpu((Sampler*)o.get());
            } else if (o->type == T_BUFFER) {
                gpu.destroy(((Buffer*)o.get())->gpu);
                freeHost((Buffer*)o.get());
            }
        }
        gpu.destroy(sink);
        gpu.destroy(varBuf);
        gpu.destroy(idBuf);
        gpu.destroy(texInfo);
        gpu.destroy(pauseState);
        gpu.destroy(pauseCount);
    }

    // ---- buffers
    void freeHost(Buffer* b) {
        gpu.destroy(b->direct);
        std::vector<uint8_t>().swap(b->host);
        b->hostValid = false;
    }

    void ensureGpu(Buffer* b) {
        size_t n = b->bytes();
        if (!b->gpu.buf || b->gpu.size < n) {
            if (b->gpu.buf && b->gpuValid && !b->hostValid) {
                toHost(b);
            }
            b->gpuValid = false;    // first, because creating the new buffer can fail
            gpu.destroy(b->gpu);
            b->gpu = gpu.createBuffer(n, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                                      VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR, Gpu::Local);
        }
        if (b->gpuValid) {
            return;
        }
        if (!b->hostValid) {
            vkCmdFillBuffer(gpu.begin(), b->gpu.buf, 0, VK_WHOLE_SIZE, 0);
            gpu.submit();
            b->gpuValid = true;
            return;
        }
        double t0 = nowMs();
        if (b->direct.mapped) {
            gpu.copy(b->direct, b->gpu, n);
        } else {
            gpu.upload(b->gpu, b->host.data(), n);
        }
        uploadMs += nowMs() - t0;
        if (b->mapCount == 0) {
            b->gpuValid = true;
            freeHost(b);            // the GPU copy is authoritative from here on
        }
    }

    void toHost(Buffer* b) {
        if (b->hostValid) {
            return;
        }
        size_t n = b->bytes();
        if (n >= directSize && !b->direct.mapped) {
            try {
                b->direct = gpu.createBuffer(n, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, Gpu::Readback);
            } catch (GpuError&) {
                // ordinary memory works too, with one more copy
            }
        }
        if (!b->direct.mapped) {
            b->host.resize(n);
        }
        if (b->gpuValid) {
            if (b->direct.mapped) {
                gpu.copy(b->gpu, b->direct, n);
            } else {
                gpu.download(b->gpu, b->host.data(), n);
            }
        }
        b->hostValid = true;
    }

    // ---- textures
    void ensureTexture(Sampler* s) {
        Buffer* b = s->buffer;
        if (!b || b->bytes() == 0 || (!s->dirty && s->seenVersion == b->version)) {
            return;
        }
        ensureGpu(b);
        freeGpu(s);
        VkFormat f = VK_FORMAT_UNDEFINED;
        bool norm = s->readMode & 1, srgb = s->readMode & 2;
        s->integer = false;
        bool expand3 = false;
        switch (b->format) {
        case FMT_FLOAT: f = VK_FORMAT_R32_SFLOAT; break;
        case FMT_FLOAT + 1: f = VK_FORMAT_R32G32_SFLOAT; break;
        case FMT_FLOAT + 2: f = VK_FORMAT_R32G32B32A32_SFLOAT; expand3 = true; break;
        case FMT_FLOAT + 3: f = VK_FORMAT_R32G32B32A32_SFLOAT; break;
        case FMT_HALF: f = VK_FORMAT_R16_SFLOAT; break;
        case FMT_HALF + 1: f = VK_FORMAT_R16G16_SFLOAT; break;
        case FMT_HALF + 3: f = VK_FORMAT_R16G16B16A16_SFLOAT; break;
        case FMT_UBYTE: f = norm ? VK_FORMAT_R8_UNORM : VK_FORMAT_R8_UINT; s->integer = !norm; break;
        case FMT_UBYTE + 1: f = norm ? VK_FORMAT_R8G8_UNORM : VK_FORMAT_R8G8_UINT; s->integer = !norm; break;
        case FMT_UBYTE + 3: f = norm ? (srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM) : VK_FORMAT_R8G8B8A8_UINT; s->integer = !norm; break;
        case FMT_USHORT: f = norm ? VK_FORMAT_R16_UNORM : VK_FORMAT_R16_UINT; s->integer = !norm; break;
        case FMT_USHORT + 1: f = norm ? VK_FORMAT_R16G16_UNORM : VK_FORMAT_R16G16_UINT; s->integer = !norm; break;
        case FMT_USHORT + 3: f = norm ? VK_FORMAT_R16G16B16A16_UNORM : VK_FORMAT_R16G16B16A16_UINT; s->integer = !norm; break;
        case FMT_UINT: f = VK_FORMAT_R32_UINT; s->integer = true; break;
        case FMT_UINT + 1: f = VK_FORMAT_R32G32_UINT; s->integer = true; break;
        case FMT_UINT + 3: f = VK_FORMAT_R32G32B32A32_UINT; s->integer = true; break;
        }
        if (f == VK_FORMAT_UNDEFINED) {
            throw std::runtime_error("unsupported texture format " + std::to_string(b->format));
        }
        s->cube = b->desc & BUF_CUBEMAP;
        if (!s->cube && b->d > 1) {
            throw std::runtime_error("3D and layered textures are not supported");
        }
        if (s->cube && (b->d != 6 || b->w != b->h)) {
            throw std::runtime_error("a cubemap needs six square faces");
        }
        if (std::max(b->w, b->h) > (s->cube ? gpu.maxImageCube : gpu.maxImage2D)) {
            throw std::runtime_error("a texture of " + std::to_string(b->w) + "x" + std::to_string(b->h) + " is larger than this GPU supports");
        }
        uint32_t layers = s->cube ? 6 : 1, levels = 1;
        while (levels < b->levels && (std::max(b->w, b->h) >> levels)) {
            levels++;
        }
        VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ci.flags = s->cube ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0;
        ci.imageType = VK_IMAGE_TYPE_2D;
        ci.format = f;
        ci.extent = {(uint32_t)b->w, (uint32_t)b->h, 1};
        ci.mipLevels = levels;
        ci.arrayLayers = layers;
        ci.samples = VK_SAMPLE_COUNT_1_BIT;
        ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        vkMake(vkCreateImage, gpu.dev, ci, s->img, "creating a texture");
        VkMemoryRequirements r;
        vkGetImageMemoryRequirements(gpu.dev, s->img, &r);
        s->mem = gpu.alloc(r, gpu.memType(r.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0), true);
        vkCheck(vkBindImageMemory(gpu.dev, s->img, s->mem.mem, s->mem.offset), "vkBindImageMemory");

        ScopedBuffer tmp(gpu);
        VkBuffer src = b->gpu.buf;
        std::vector<VkBufferImageCopy> rg;
        size_t texel = b->elementSize();
        if (expand3) {
            size_t n = b->bytes() / 12;
            std::vector<float> in(n * 3), ex(n * 4);
            gpu.download(b->gpu, in.data(), n * 12);
            for (size_t i = 0; i < n; i++) {
                memcpy(&ex[i * 4], &in[i * 3], 12);
            }
            tmp.b = gpu.createBuffer(n * 16, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, Gpu::Local);
            gpu.upload(tmp.b, ex.data(), n * 16);
            src = tmp.b.buf;
            texel = 16;
        }
        for (uint32_t l = 0; l < levels; l++) {
            VkBufferImageCopy c{};
            c.bufferOffset = b->levelOffset(l) / b->elementSize() * texel;
            c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, l, 0, layers};
            c.imageExtent = {(uint32_t)std::max<size_t>(b->w >> l, 1), (uint32_t)std::max<size_t>(b->h >> l, 1), 1};
            rg.push_back(c);
        }
        // Copies out of a buffer need 4-byte aligned offsets on compute queues; tightly packed small formats can violate that.
        bool aligned = std::all_of(rg.begin(), rg.end(), [](const VkBufferImageCopy& c) { return c.bufferOffset % 4 == 0; });
        if (!aligned) {
            std::vector<uint8_t> in(b->bytes()), ex;
            gpu.download(b->gpu, in.data(), in.size());
            for (uint32_t l = 0; l < levels; l++) {
                while (ex.size() % 16) {
                    ex.push_back(0);
                }
                size_t o = b->levelOffset(l);
                rg[l].bufferOffset = ex.size();
                ex.insert(ex.end(), in.begin() + o, in.begin() + o + b->levelBytes(l));
            }
            tmp.b = gpu.createBuffer(ex.size(), VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, Gpu::Local);
            gpu.upload(tmp.b, ex.data(), ex.size());
            src = tmp.b.buf;
        }
        VkCommandBuffer cmd = gpu.begin();
        VkImageMemoryBarrier ib{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        ib.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        ib.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        ib.image = s->img;
        ib.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, levels, 0, layers};
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &ib);
        vkCmdCopyBufferToImage(cmd, src, s->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, (uint32_t)rg.size(), rg.data());
        ib.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        ib.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        ib.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        ib.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &ib);
        gpu.submit();

        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image = s->img;
        vi.viewType = s->cube ? VK_IMAGE_VIEW_TYPE_CUBE : VK_IMAGE_VIEW_TYPE_2D;
        vi.format = f;
        vi.subresourceRange = ib.subresourceRange;
        vkMake(vkCreateImageView, gpu.dev, vi, s->view, "vkCreateImageView");
        VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        VkFormatProperties fp;
        vkGetPhysicalDeviceFormatProperties(gpu.info.phys, f, &fp);
        bool linear = !s->integer && (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT);
        si.magFilter = linear && s->magF == 1 ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
        si.minFilter = linear && s->minF == 1 ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
        si.mipmapMode = linear && s->mipF == 1 ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
        auto wrap = [&](int i) {
            // like CUDA, repeat and mirror only work with normalized coordinates
            int m = s->wrap[i];
            if (s->indexMode == 1 && (m == 0 || m == 2)) {
                m = 1;
            }
            return m == 0 ? VK_SAMPLER_ADDRESS_MODE_REPEAT : m == 1 ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE : m == 2 ? VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT : VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
        };
        si.addressModeU = wrap(0);
        si.addressModeV = wrap(1);
        si.addressModeW = wrap(2);
        si.borderColor = s->integer ? VK_BORDER_COLOR_INT_TRANSPARENT_BLACK : VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
        si.maxLod = s->mipF == 2 ? 0.0f : (float)levels;
        vkMake(vkCreateSampler, gpu.dev, si, s->smp, "vkCreateSampler");
        s->dirty = false;
        s->seenVersion = b->version;
        texturesChanged = true;
    }
    bool texturesChanged = true;

    // ---- descriptors
    void ensureDescriptors() {
        uint32_t need = 64;
        while (need < samplers.size()) {
            need *= 2;
        }
        if (descTex >= need) {
            return;
        }
        freeDescriptors();
        VkDescriptorSetLayoutBinding b[5] = {};
        VkDescriptorBindingFlags fl[5] = {};
        VkDescriptorType ty[5] = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                  VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER};
        for (uint32_t i = 0; i < 5; i++) {
            b[i].binding = i;
            b[i].descriptorType = ty[i];
            b[i].descriptorCount = i < 2 ? 1 : need;
            b[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
            fl[i] = i ? VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT : 0;
        }
        VkDescriptorSetLayoutBindingFlagsCreateInfo bf{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO};
        bf.bindingCount = 5;
        bf.pBindingFlags = fl;
        VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        li.pNext = &bf;
        li.bindingCount = 5;
        li.pBindings = b;
        vkMake(vkCreateDescriptorSetLayout, gpu.dev, li, setLayout, "vkCreateDescriptorSetLayout");
        VkPushConstantRange pr{VK_SHADER_STAGE_COMPUTE_BIT, 0, kPushBytes};
        VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pl.setLayoutCount = 1;
        pl.pSetLayouts = &setLayout;
        pl.pushConstantRangeCount = 1;
        pl.pPushConstantRanges = &pr;
        vkMake(vkCreatePipelineLayout, gpu.dev, pl, pipeLayout, "vkCreatePipelineLayout");
        VkDescriptorPoolSize ps[3] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1}, {VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 1}, {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, need * 3}};
        VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        pi.maxSets = 1;
        pi.poolSizeCount = 3;
        pi.pPoolSizes = ps;
        vkMake(vkCreateDescriptorPool, gpu.dev, pi, descPool, "vkCreateDescriptorPool");
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = descPool;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &setLayout;
        vkCheck(vkAllocateDescriptorSets(gpu.dev, &ai, &set), "vkAllocateDescriptorSets");
        descTex = need;             // set last, so that a failure above is retried and not mistaken for a finished set
        texturesChanged = true;
    }

    void writeDescriptors(VkAccelerationStructureKHR tlas) {
        VkDescriptorBufferInfo bi{varBuf.buf, 0, VK_WHOLE_SIZE};
        std::vector<VkWriteDescriptorSet> w(1, VkWriteDescriptorSet{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET});
        w[0].dstSet = set;
        w[0].descriptorCount = 1;
        w[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        w[0].pBufferInfo = &bi;
        VkWriteDescriptorSetAccelerationStructureKHR wa{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR};
        wa.accelerationStructureCount = 1;
        wa.pAccelerationStructures = &tlas;
        if (tlas) {
            VkWriteDescriptorSet x{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            x.pNext = &wa;
            x.dstSet = set;
            x.dstBinding = 1;
            x.descriptorCount = 1;
            x.descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
            w.push_back(x);
        }
        std::vector<VkDescriptorImageInfo> ii(samplers.size());
        if (texturesChanged) {
            for (Sampler* s : samplers) {
                if (!s || !s->view || !s->smp) {
                    continue;
                }
                ii[s->id] = {s->smp, s->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
                VkWriteDescriptorSet x{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
                x.dstSet = set;
                x.dstBinding = s->cube ? 4 : s->integer ? 3 : 2;
                x.dstArrayElement = s->id;
                x.descriptorCount = 1;
                x.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                x.pImageInfo = &ii[s->id];
                w.push_back(x);
            }
            texturesChanged = false;
        }
        vkUpdateDescriptorSets(gpu.dev, (uint32_t)w.size(), w.data(), 0, nullptr);
    }

    // ---- pipelines
    VkPipeline compile(const std::string& glsl) {
        uint64_t h = 1469598103934665603ull;
        for (char c : glsl + kVersion) {
            h = (h ^ (uint8_t)c) * 1099511628211ull;
        }
        wchar_t name[32];
        swprintf(name, 32, L"%016llx.spv", (unsigned long long)h);
        std::vector<char> cached = readCache(name, h);
        std::vector<uint32_t> spv(cached.size() / 4);
        if (cached.size() % 4 || spv.size() < 6) {
            spv.clear();
        } else {
            memcpy(spv.data(), cached.data(), cached.size());
            if (spv[0] != 0x07230203) {
                spv.clear();
            }
        }
        if (spv.empty()) {
            static bool init = glslang::InitializeProcess();
            (void)init;
            glslang::TShader s(EShLangCompute);
            const char* src = glsl.c_str();
            s.setStrings(&src, 1);
            s.setEnvInput(glslang::EShSourceGlsl, EShLangCompute, glslang::EShClientVulkan, 460);
            s.setEnvClient(glslang::EShClientVulkan, glslang::EShTargetVulkan_1_2);
            s.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_5);
            if (!s.parse(GetDefaultResources(), 460, false, EShMsgDefault)) {
                errorf("shader compile error: %.2000s", s.getInfoLog());
                throw std::runtime_error("internal shader compile error, see the BakeryVulkan log");
            }
            glslang::TProgram p;
            p.addShader(&s);
            if (!p.link(EShMsgDefault)) {
                throw std::runtime_error("internal shader link error");
            }
            glslang::GlslangToSpv(*p.getIntermediate(EShLangCompute), spv);
            writeCache(name, h, spv.data(), spv.size() * 4);
        }
        VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        mi.codeSize = spv.size() * 4;
        mi.pCode = spv.data();
        VkShaderModule mod;
        vkMake(vkCreateShaderModule, gpu.dev, mi, mod, "vkCreateShaderModule");
        VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        ci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        ci.stage.module = mod;
        ci.stage.pName = "main";
        ci.layout = pipeLayout;
        VkPipeline p;
        VkResult r = vkCreateComputePipelines(gpu.dev, gpu.pcache, 1, &ci, nullptr, &p);
        vkDestroyShaderModule(gpu.dev, mod, nullptr);
        vkCheck(r, "compiling a bake shader");
        gpu.pcacheDirty = true;
        return p;
    }

    double shaderMs = 0, sceneMs = 0, uploadMs = 0, startMs = nowMs();       // for the summary in the log

    Pipeline* getPipeline(const LinkInput& in) {
        // ProgramInfo objects are unique per (file, entry) and live as long as the context
        // a stream hides running out of memory unless it is told not to, and then text is cut off
        std::ostringstream k;
        k.exceptions(std::ios::badbit);
        k << in.raygen.get() << '|' << in.bbox.get();
        for (auto& m : in.miss) {
            k << ",m" << m.get();
        }
        for (auto& h : in.kinds) {
            k << ";" << h.triangles << h.attrib.get() << "," << h.isect.get();
            for (auto& p : h.anyHit) {
                k << ",a" << p.get();
            }
            for (auto& p : h.closestHit) {
                k << ",c" << p.get();
            }
        }
        auto it = pipelines.find(k.str());
        if (it == pipelines.end()) {
            std::unique_ptr<Pipeline> n(new Pipeline);
            double t0 = nowMs();
            n->link = linkPrograms(in);
            shaderMs += nowMs() - t0;
            it = pipelines.emplace(k.str(), std::move(n)).first;
        }
        Pipeline* p = it->second.get();
        if (!p->pipe) {
            double t0 = nowMs();
            p->pipe = compile(p->link.glsl);
            shaderMs += nowMs() - t0;
        }
        return p;
    }

    // ---- variables
    Variable* lookup(const std::string& n, Instance* gi) {
        if (gi) {
            auto it = gi->vars.find(n);
            if (it != gi->vars.end()) {
                return it->second;
            }
            if (gi->geom) {
                it = gi->geom->vars.find(n);
                if (it != gi->geom->vars.end()) {
                    return it->second;
                }
            }
        }
        auto it = vars.find(n);
        return it == vars.end() ? nullptr : it->second;
    }

    void prepareObjects(ProgramInfo* p, Instance* gi) {
        for (auto& s : p->slots) {
            Variable* v = lookup(s.name, gi);
            if (!v || !v->obj) {
                continue;
            }
            if (v->obj->type == T_BUFFER) {
                ensureGpu((Buffer*)v->obj);
            } else if (v->obj->type == T_SAMPLER) {
                ensureTexture((Sampler*)v->obj);
            }
        }
    }

    void bufferRecord(uint32_t* w, Buffer* b) {
        w[0] = (uint32_t)b->gpu.addr;
        w[1] = (uint32_t)(b->gpu.addr >> 32);
        w[2] = (uint32_t)b->w;
        w[3] = (uint32_t)b->h;
        w[4] = (uint32_t)b->d;
        w[5] = (uint32_t)b->elementSize();
    }

    std::map<std::string, bool> warned;

    void fillRecord(uint32_t* rec, ProgramInfo* p, Instance* gi) {
        for (auto& s : p->slots) {
            Variable* v = lookup(s.name, gi);
            if (!v) {
                if (!warned[s.name]) {
                    warned[s.name] = true;
                    logf("note: variable \"%s\" used by %s is never set", s.name.c_str(), p->mod->file.c_str());
                }
                continue;
            }
            uint32_t* w = rec + s.word;
            if (s.kind == SymKind::Buffer) {
                if (v->obj && v->obj->type == T_BUFFER) {
                    bufferRecord(w, (Buffer*)v->obj);
                }
            } else if (v->obj && v->obj->type == T_SAMPLER) {
                w[0] = ((Sampler*)v->obj)->id;
            } else if (v->obj && v->obj->type == T_BUFFER) {
                w[0] = ((Buffer*)v->obj)->id;
            } else {
                memcpy(w, v->data, std::min<size_t>(s.words, 16) * 4);
            }
        }
    }

    // ---- acceleration structures
    // pool: memory that belongs to someone else, or nothing for memory of its own
    AccelStruct createAs(VkAccelerationStructureTypeKHR type, VkDeviceSize size, const GpuBuffer* pool = nullptr, VkDeviceSize offset = 0) {
        AccelStruct a;
        if (!pool) {
            a.buf = gpu.createBuffer(size, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR, Gpu::Local);
        }
        VkAccelerationStructureCreateInfoKHR ci{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR};
        ci.buffer = pool ? pool->buf : a.buf.buf;
        ci.offset = offset;
        ci.size = size;
        ci.type = type;
        try {
            vkMake(vkCreateAccelerationStructureKHR, gpu.dev, ci, a.as, "creating the ray tracing structure");
        } catch (...) {
            freeAs(a);
            throw;
        }
        VkAccelerationStructureDeviceAddressInfoKHR ai{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR};
        ai.accelerationStructure = a.as;
        a.addr = vkGetAccelerationStructureDeviceAddressKHR(gpu.dev, &ai);
        return a;
    }

    AccelStruct buildAs(VkAccelerationStructureTypeKHR type, const VkAccelerationStructureGeometryKHR& g, uint32_t count) {
        VkAccelerationStructureBuildGeometryInfoKHR bi{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
        bi.type = type;
        bi.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
        bi.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
        bi.geometryCount = 1;
        bi.pGeometries = &g;
        VkAccelerationStructureBuildSizesInfoKHR sz{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
        vkGetAccelerationStructureBuildSizesKHR(gpu.dev, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &bi, &count, &sz);
        AccelStruct a = createAs(type, sz.accelerationStructureSize);
        try {
            ScopedBuffer scratch(gpu, sz.buildScratchSize + gpu.scratchAlign, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, Gpu::Local);
            bi.dstAccelerationStructure = a.as;
            bi.scratchData.deviceAddress = (scratch.b.addr + gpu.scratchAlign - 1) / gpu.scratchAlign * gpu.scratchAlign;
            VkAccelerationStructureBuildRangeInfoKHR rg{count, 0, 0, 0};
            const VkAccelerationStructureBuildRangeInfoKHR* prg = &rg;
            vkCmdBuildAccelerationStructuresKHR(gpu.begin(), 1, &bi, &prg);
            gpu.submit();
        } catch (...) {
            freeAs(a);
            throw;
        }
        return a;
    }

    // Builds the parts of a large mesh one after the other in two reused work areas, and packs the results into a few
    // shared blocks. Reserving memory for each part would take longer than building them.
    struct PartBuilder {
        Ctx& c;
        AccelStruct work[2];
        GpuBuffer scratch;
        VkQueryPool query = VK_NULL_HANDLE;
        explicit PartBuilder(Ctx& ctx) : c(ctx) {}
        ~PartBuilder() {
            vkDestroyQueryPool(c.gpu.dev, query, nullptr);
            c.freeAs(work[0]);
            c.freeAs(work[1]);
            c.gpu.destroy(scratch);
        }
    };

    template <class F> void buildParts(F geometry, uint32_t prims, uint32_t part, BlasList& out) {
        const VkAccelerationStructureTypeKHR type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
        const VkDeviceSize kAlign = 256, kPool = 512ull << 20;
        PartBuilder w(*this);
        uint32_t count = (uint32_t)(((uint64_t)prims + part - 1) / part), most = std::min(part, prims);
        VkAccelerationStructureGeometryKHR g = geometry(0);
        VkAccelerationStructureBuildGeometryInfoKHR bi{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
        bi.type = type;
        bi.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR | VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_COMPACTION_BIT_KHR;
        bi.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
        bi.geometryCount = 1;
        bi.pGeometries = &g;
        VkAccelerationStructureBuildSizesInfoKHR sz{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
        vkGetAccelerationStructureBuildSizesKHR(gpu.dev, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &bi, &most, &sz);
        for (uint32_t i = 0; i < std::min(count, 2u); i++) {
            w.work[i] = createAs(type, sz.accelerationStructureSize);
        }
        w.scratch = gpu.createBuffer(sz.buildScratchSize + gpu.scratchAlign, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, Gpu::Local);
        bi.scratchData.deviceAddress = (w.scratch.addr + gpu.scratchAlign - 1) / gpu.scratchAlign * gpu.scratchAlign;
        VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        qi.queryType = VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR;
        qi.queryCount = 2;
        vkMake(vkCreateQueryPool, gpu.dev, qi, w.query, "vkCreateQueryPool");
        out.parts.reserve(count);
        VkDeviceSize top = 0;
        // each submission packs one part and builds the next
        for (uint32_t i = 0; i <= count; i++) {
            if (i > 0) {
                VkDeviceSize size = 0;
                vkCheck(vkGetQueryPoolResults(gpu.dev, w.query, (i - 1) % 2, 1, sizeof(size), &size, sizeof(size), VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT), "vkGetQueryPoolResults");
                if (!size) {
                    throw std::runtime_error("the driver gave no size for a ray tracing structure");
                }
                size = (size + kAlign - 1) / kAlign * kAlign;
                if (out.pools.empty() || top + size > out.pools.back().size) {
                    VkDeviceSize rest = size * (count - i + 1);
                    out.pools.reserve(out.pools.size() + 1);
                    out.pools.push_back(gpu.createBuffer(std::max(size, std::min(kPool, rest + rest / 50)), VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR, Gpu::Local));
                    top = 0;
                }
                out.parts.push_back({(i - 1) * part, createAs(type, size, &out.pools.back(), top)});
                top += size;
            }
            VkCommandBuffer cmd = gpu.begin();
            if (i > 0) {
                VkCopyAccelerationStructureInfoKHR ci{VK_STRUCTURE_TYPE_COPY_ACCELERATION_STRUCTURE_INFO_KHR};
                ci.src = w.work[(i - 1) % 2].as;
                ci.dst = out.parts.back().as.as;
                ci.mode = VK_COPY_ACCELERATION_STRUCTURE_MODE_COMPACT_KHR;
                vkCmdCopyAccelerationStructureKHR(cmd, &ci);
            }
            if (i < count) {
                g = geometry(i * part);
                bi.dstAccelerationStructure = w.work[i % 2].as;
                VkAccelerationStructureBuildRangeInfoKHR rg{std::min(part, prims - i * part), 0, 0, 0};
                const VkAccelerationStructureBuildRangeInfoKHR* prg = &rg;
                vkCmdResetQueryPool(cmd, w.query, i % 2, 1);
                vkCmdBuildAccelerationStructuresKHR(cmd, 1, &bi, &prg);
                VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
                mb.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
                mb.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR;
                vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, 0, 1, &mb, 0, nullptr, 0, nullptr);
                vkCmdWriteAccelerationStructuresPropertiesKHR(cmd, 1, &w.work[i % 2].as, qi.queryType, w.query, i % 2);
            }
            gpu.submit();
        }
    }

    static void collect(Obj* o, std::vector<Instance*>& out, bool& dirty) {
        if (!o) {
            return;
        }
        if (o->type == T_GROUP || o->type == T_GGROUP) {
            Group* g = (Group*)o;
            if (g->accel && g->accel->dirty) {
                dirty = true;
                g->accel->dirty = false;
            }
            for (Obj* k : g->kids) {
                collect(k, out, dirty);
            }
        } else if (o->type == T_INSTANCE && ((Instance*)o)->geom) {
            out.push_back((Instance*)o);
        }
    }

    // Bakery's non-RTX lightmapper traces ordinary meshes with its own trimesh*.ptx programs. The hardware can still
    // find the triangles, and the program then only checks the ones that were found.
    void findTriangles(Instance* gi) {
        GeometryBase* g = gi->geom;
        if (g->type != T_GEOMETRY) {
            return;
        }
        g->triangles = false;
        g->vb = g->ib = nullptr;
        if (boxesOnly || !g->prims || !g->isect || g->isect->info->mod->file.compare(0, 7, "trimesh")) {
            return;
        }
        Variable* v = lookup("vertex_buffer", gi);
        Variable* i = lookup("index_buffer", gi);
        if (!v || !i || !v->obj || !i->obj || v->obj->type != T_BUFFER || i->obj->type != T_BUFFER) {
            return;
        }
        Buffer* vb = (Buffer*)v->obj;
        Buffer* ib = (Buffer*)i->obj;
        size_t stride = vb->elementSize();
        if (stride < 12 || stride % 4 || ib->elementSize() != 12 || ib->bytes() / 12 < g->prims || vb->bytes() < stride || vb->bytes() / stride > UINT32_MAX) {
            return;
        }
        g->vb = vb;
        g->ib = ib;
        g->vstride = stride;
        g->vcount = (uint32_t)(vb->bytes() / stride);
        g->triangles = true;
    }

    // Finished parts are in the list even if a later one fails.
    void buildBlas(Instance* gi, BlasList& out) {
        GeometryBase* g = gi->geom;
        VkAccelerationStructureGeometryKHR ag{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
        // light filters multiply their colour in the any-hit program, so each triangle must be reported only once
        ag.flags = VK_GEOMETRY_NO_DUPLICATE_ANY_HIT_INVOCATION_BIT_KHR;
        if (g->triangles) {
            if (!g->vb) {
                throw std::runtime_error("triangle geometry without vertices");
            }
            // the driver reads these ranges without any check of its own
            uint64_t stride = g->vstride ? g->vstride : 12, corners = (uint64_t)g->prims * 3;
            if (stride < 12 || stride > 65536 || g->voff > g->vb->bytes() || (g->vcount && (g->vcount - 1) * stride + 12 > g->vb->bytes() - g->voff)) {
                throw std::runtime_error("the vertex buffer is smaller than the mesh");
            }
            if (g->ib ? g->ioff > g->ib->bytes() || corners * 4 > g->ib->bytes() - g->ioff : corners > g->vcount) {
                throw std::runtime_error("the index buffer is smaller than the mesh");
            }
            ensureGpu(g->vb);
            ag.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
            auto& t = ag.geometry.triangles;
            t.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
            t.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
            t.vertexData.deviceAddress = g->vb->gpu.addr + g->voff;
            t.vertexStride = g->vstride ? g->vstride : 12;
            t.maxVertex = g->vcount ? g->vcount - 1 : 0;
            t.indexType = VK_INDEX_TYPE_NONE_KHR;
            if (g->ib) {
                ensureGpu(g->ib);
                t.indexType = VK_INDEX_TYPE_UINT32;
                t.indexData.deviceAddress = g->ib->gpu.addr + g->ioff;
            }
            uint32_t bytesPerTriangle = g->ib ? 12 : (uint32_t)stride * 3;
            uint32_t part = std::min<uint32_t>(partSize, UINT32_MAX / bytesPerTriangle);
            bool compact = g->prims && g->prims >= std::min(part, 262144u);
            if (!compact) {
                out.parts.reserve(1);
                out.parts.push_back({0, buildAs(VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, ag, g->prims)});
                return;
            }
            buildParts([&](uint32_t first) {
                VkAccelerationStructureGeometryKHR pg = ag;
                (g->ib ? pg.geometry.triangles.indexData : pg.geometry.triangles.vertexData).deviceAddress += (uint64_t)first * bytesPerTriangle;
                return pg;
            }, g->prims, part, out);
            uint64_t total = 0;
            for (GpuBuffer& b : out.pools) {
                total += b.size;
            }
            logf("mesh with %u triangles: %u part(s), %llu MB; %llu MB of GPU memory in use", g->prims, (unsigned)out.parts.size(), (unsigned long long)(total >> 20), (unsigned long long)(gpu.used >> 20));
            return;
        }
        if (!g->bbox) {
            throw std::runtime_error("custom geometry without a bounding box program");
        }
        LinkInput in;
        in.floatControls = gpu.floatControls;
        in.bbox = g->bbox->info;
        Pipeline* p = getPipeline(in);
        prepareObjects(in.bbox.get(), gi);
        ScopedBuffer boxes(gpu, std::max(1u, g->prims) * 24ull, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, Gpu::Local);
        std::vector<uint32_t> v(p->link.instanceBase + p->link.instanceStride);
        header(v, p);
        v[10] = (uint32_t)boxes.b.addr;
        v[11] = (uint32_t)(boxes.b.addr >> 32);
        fillRecord(v.data() + p->link.instanceBase + p->link.instanceRecords[in.bbox.get()], in.bbox.get(), gi);
        setVars(v);
        writeDescriptors(VK_NULL_HANDLE);
        uint32_t w = std::min(g->prims, 65536u);
        dispatch(p, w, (g->prims + w - 1) / std::max(w, 1u), g->prims);
        ag.geometryType = VK_GEOMETRY_TYPE_AABBS_KHR;
        ag.geometry.aabbs.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_AABBS_DATA_KHR;
        ag.geometry.aabbs.data.deviceAddress = boxes.b.addr;
        ag.geometry.aabbs.stride = 24;
        out.parts.reserve(1);
        out.parts.push_back({0, buildAs(VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, ag, g->prims)});
    }

    Scene& ensureScene(Group* root) {
        Scene& s = scenes[root];
        bool dirty = !s.valid;
        std::vector<Instance*> list;
        collect(root, list, dirty);
        if (list != s.instances) {
            dirty = true;
        }
        if (!dirty) {
            return s;
        }
        double t0 = nowMs();
        s.valid = false;
        s.instances = list;
        std::set<GeometryBase*> used;
        for (Instance* gi : list) {
            GeometryBase* g = gi->geom;
            if (!used.insert(g).second) {
                continue;
            }
            findTriangles(gi);
            // custom geometry depends on arbitrary variables, so it is always rebuilt
            std::pair<uint64_t, uint64_t> ver(g->vb ? g->vb->version : 0, g->ib ? g->ib->version : 0);
            auto old = s.blas.find(g);
            if (g->triangles && old != s.blas.end() && s.blasVersion.count(g) && s.blasVersion[g] == ver) {
                continue;
            }
            // every structure stays owned by the scene, so that nothing is lost if a build fails half-way
            BlasList& slot = s.blas[g];
            freeBlas(slot);
            s.blasVersion.erase(g);
            buildBlas(gi, slot);
            s.blasVersion[g] = ver;
        }
        for (auto it = s.blas.begin(); it != s.blas.end();) {
            if (used.count(it->first)) {
                ++it;
                continue;
            }
            freeBlas(it->second);
            s.blasVersion.erase(it->first);
            it = s.blas.erase(it);
        }
        s.parts.clear();
        std::vector<VkDeviceAddress> addr;
        for (size_t i = 0; i < list.size(); i++) {
            for (Blas& b : s.blas[list[i]->geom].parts) {
                s.parts.push_back({(uint32_t)i, b.first});
                addr.push_back(b.as.addr);
            }
        }
        if (addr.size() > (1u << 24)) {
            throw std::runtime_error("too many geometry instances");
        }
        std::vector<VkAccelerationStructureInstanceKHR> inst(std::max<size_t>(addr.size(), 1));
        for (size_t i = 0; i < addr.size(); i++) {
            auto& x = inst[i];
            x = {};
            x.transform.matrix[0][0] = x.transform.matrix[1][1] = x.transform.matrix[2][2] = 1;
            x.instanceCustomIndex = (uint32_t)i;
            x.mask = 0xff;
            x.flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
            x.accelerationStructureReference = addr[i];
        }
        ScopedBuffer ib(gpu, inst.size() * sizeof(inst[0]), VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR | VK_BUFFER_USAGE_TRANSFER_DST_BIT, Gpu::Local);
        gpu.upload(ib.b, inst.data(), inst.size() * sizeof(inst[0]));
        VkAccelerationStructureGeometryKHR ag{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
        ag.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
        ag.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
        ag.geometry.instances.data.deviceAddress = ib.b.addr;
        freeAs(s.tlas);
        s.tlas = buildAs(VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, ag, (uint32_t)addr.size());
        s.valid = true;
        sceneMs += nowMs() - t0;
        return s;
    }

    // ---- launching
    void header(std::vector<uint32_t>& v, Pipeline* p) {
        auto ad = [&](int i, VkDeviceAddress a) {
            v[i] = (uint32_t)a;
            v[i + 1] = (uint32_t)(a >> 32);
        };
        // tables for access by id
        std::vector<uint32_t> ids(buffers.size() * 8);
        for (Buffer* b : buffers) {
            if (b && b->gpu.buf) {
                bufferRecord(&ids[b->id * 8], b);
            }
        }
        std::vector<uint32_t> tex(samplers.size());
        for (Sampler* s : samplers) {
            if (s && s->view && s->smp) {
                tex[s->id] = (s->indexMode == 1 ? 1 : 0) | (s->cube ? 8 : s->integer ? 4 : 2);
            }
        }
        put(idBuf, ids);
        put(texInfo, tex);
        ad(0, sink.addr);
        ad(2, idBuf.addr);
        ad(4, texInfo.addr);
        v[6] = (uint32_t)buffers.size();
        v[7] = (uint32_t)samplers.size();
        v[8] = p->link.instanceBase;
        v[9] = p->link.instanceStride;
    }

    std::map<GpuBuffer*, std::vector<uint32_t>> sent;

    void put(GpuBuffer& b, const std::vector<uint32_t>& v) {
        size_t n = v.size() * 4;
        std::vector<uint32_t>& last = sent[&b];
        if (b.buf && last == v) {
            return;
        }
        last.clear();
        if (b.size < n || !b.buf) {
            gpu.destroy(b);
            b = gpu.createBuffer(std::max<size_t>(n * 2, 4096), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, Gpu::Local);
        }
        gpu.update(b, v);
        last = v;
    }

    void setVars(const std::vector<uint32_t>& v) {
        put(varBuf, v);
    }

    void dispatch(Pipeline* p, uint32_t w, uint32_t h, uint32_t extra) {
        try {
            dispatchPieces(p, w, h, extra);
        } catch (...) {
            vkDeviceWaitIdle(gpu.dev);      // the caller may free what other pieces still use
            throw;
        }
    }

    // Costs vary a lot between pieces, so react to slow ones at once and to fast ones gradually.
    void measure(Pipeline* p, int slot) {
        double px = gpu.slots[slot].pixels, ms = gpu.wait(slot);
        // the first pixels can be unusually cheap, so the size grows in steps
        p->maxPixels = std::min(std::max(p->maxPixels, px * 8), 1e9);
        // very short ones mostly measure the submission itself
        double per = std::max(ms - 0.2, 0.001) / px;
        p->msPerPixel = per > p->msPerPixel ? per : p->msPerPixel * 0.5 + per * 0.5;
    }

    // Cuts a launch into tiles of about the given number of pixels, row by row.
    struct Tiles {
        uint32_t w, h, x = 0, y = 0, rowH = 0, tw = 0;

        bool next(double pixels) {
            x += tw;
            if (x >= w) {
                x = 0;
                y += rowH;
            }
            if (!w || y >= h) {
                return false;
            }
            if (x == 0) {
                if (pixels >= w) {
                    rowH = (uint32_t)std::min<double>(h - y, std::max(8.0, std::min(pixels / w, 1e9)));
                } else {
                    rowH = 8;
                    for (uint32_t s = 16; (double)s * s <= pixels; s *= 2) {
                        rowH = s;
                    }
                }
                rowH = std::min(((rowH + 7) / 8) * 8, 65528u);
            }
            tw = (uint32_t)std::min<double>(w - x, std::max(8.0, pixels / rowH));
            tw = std::min(((tw + 7) / 8) * 8, 65528u);
            return true;
        }

        double pixels() const {
            return (double)std::min(tw, w - x) * std::min(rowH, h - y);
        }
    };

    // must match PC in ptx.cpp
    struct Push {
        uint32_t origin[2], dim[2], extra, more;
        uint64_t state;
        uint32_t samples, stride, rows;
    };

    void record(VkCommandBuffer cmd, Pipeline* p, const Tiles& t, const Push& pc) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p->pipe);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeLayout, 0, 1, &set, 0, nullptr);
        vkCmdPushConstants(cmd, pipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, kPushBytes, &pc);
        vkCmdDispatch(cmd, t.tw / 8, t.rowH / 8, 1);
    }

    // The desktop and other programs only get the GPU between submissions, and Windows resets the driver when one
    // runs for about two seconds. So launches are cut into pieces of a length that depends on Bakery's priority
    // setting, sized by the measured speed.
    void dispatchPieces(Pipeline* p, uint32_t w, uint32_t h, uint32_t extra) {
        if (p->link.stateWords) {
            dispatchSamples(p, w, h);
            return;
        }
        std::deque<int> flying;
        Tiles t{w, h};
        while (t.next(std::max(std::min(p->msPerPixel > 0 ? priority.pieceMs / p->msPerPixel : 256, p->maxPixels), 64.0))) {
            Push pc{{t.x, t.y}, {w, h}, extra};
            record(gpu.begin(), p, t, pc);
            flying.push_back(gpu.current);
            gpu.slots[gpu.current].pixels = t.pixels();
            gpu.send();
            if (flying.size() >= (size_t)priority.inFlight) {
                measure(p, flying.front());
                flying.pop_front();
            }
        }
        for (int slot : flying) {
            measure(p, slot);
        }
    }

    // For programs that can stop between two samples: a piece is a few samples of many pixels. A GPU works on tens of
    // thousands of pixels at a time and is mostly idle with fewer, while the time of a single pixel stays the same.
    void dispatchSamples(Pipeline* p, uint32_t w, uint32_t h) {
        const double kMost = 512 * 512, kLeast = 16384;
        if (!pauseCount.buf) {
            pauseCount = gpu.createBuffer(Gpu::kSlots * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, Gpu::Readback);
        }
        paused++;
        Tiles t{w, h};
        while (t.next(std::max(std::min(p->msPerSample > 0 ? priority.pieceMs / p->msPerSample : 65536, kMost), kLeast))) {
            VkDeviceSize need = 4 * (kStateHeaderWords + (VkDeviceSize)p->link.stateWords * t.tw * t.rowH);
            if (pauseState.size < need) {
                gpu.destroy(pauseState);
                pauseState = gpu.createBuffer(need, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, Gpu::Local);
            }
            std::deque<int> flying;
            double active = t.pixels(), samples = 1;
            bool more = false;
            // the number of pixels that are not finished after the oldest piece
            auto finish = [&]() {
                int slot = flying.front();
                flying.pop_front();
                double done = gpu.slots[slot].samples, ms = std::max(gpu.wait(slot) - 0.2, 0.001), before = active;
                active = ((const uint32_t*)pauseCount.mapped)[slot];
                if (before == 0) {
                    return;                             // a piece without work
                }
                // pixels that finished took fewer samples than the others, so in the last piece this is a lower limit
                double per = ms / ((active > 0 ? active : before) * done);
                if (per > p->msPerSample) {
                    p->msPerSample = per;
                } else if (active > 0) {
                    p->msPerSample = p->msPerSample * 0.5 + per * 0.5;
                }
                samples = std::min(samples * 8, 1e6);
            };
            while (active > 0) {
                double fit = p->msPerSample > 0 ? priority.pieceMs / (p->msPerSample * active) : 1;
                Push pc{{t.x, t.y}, {w, h}, 0, more, pauseState.addr, (uint32_t)std::max(std::min(fit, samples), 1.0), t.tw, t.rowH};
                more = true;
                VkCommandBuffer cmd = gpu.begin();
                VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT};
                vkCmdFillBuffer(cmd, pauseState.buf, 0, 4, 0);
                vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
                record(cmd, p, t, pc);
                mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
                mb.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
                vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
                VkBufferCopy c{0, (VkDeviceSize)gpu.current * 4, 4};
                vkCmdCopyBuffer(cmd, pauseState.buf, pauseCount.buf, 1, &c);
                flying.push_back(gpu.current);
                gpu.slots[gpu.current].samples = pc.samples;
                gpu.send();
                if (flying.size() >= (size_t)priority.inFlight) {
                    finish();
                }
            }
            while (!flying.empty()) {
                finish();
            }
        }
    }

    static ProgramRef ref(const std::map<uint32_t, Program*>& m, uint32_t rt) {
        auto it = m.find(rt);
        return it == m.end() || !it->second ? nullptr : it->second->info;
    }

    void launch(uint32_t entry, size_t w, size_t h) {
        if (entry >= raygen.size() || !raygen[entry]) {
            throw std::runtime_error("no ray generation program for this entry point");
        }
        launches++;
        LinkInput in;
        in.floatControls = gpu.floatControls;
        in.raygen = raygen[entry]->info;
        for (Program* m : miss) {
            in.miss.push_back(m ? m->info : nullptr);
        }
        bool traces = false;
        for (auto& b : in.raygen->entry->blocks) {
            for (auto& s : b.code) {
                for (auto& a : s.args) {
                    traces |= a == "_rt_trace_64";
                }
            }
        }
        Scene* scene = nullptr;
        std::vector<uint32_t> kindOf;
        ensureDescriptors();
        if (traces) {
            Group* root = nullptr;
            for (auto& s : in.raygen->slots) {
                Variable* v = lookup(s.name, nullptr);
                if (v && v->obj && (v->obj->type == T_GROUP || v->obj->type == T_GGROUP)) {
                    if (root && root != v->obj) {
                        throw std::runtime_error("more than one scene root in a launch");
                    }
                    root = (Group*)v->obj;
                }
            }
            if (!root) {
                throw std::runtime_error("no scene to trace against");
            }
            scene = &ensureScene(root);
            std::map<std::string, uint32_t> seen;
            uint32_t rts = (uint32_t)miss.size();
            for (Instance* gi : scene->instances) {
                HitKind k;
                GeometryBase* g = gi->geom;
                if (!g) {
                    throw std::runtime_error("a geometry instance has no geometry");
                }
                k.triangles = g->triangles;
                k.attrib = g->attrib ? g->attrib->info : nullptr;
                k.isect = g->isect ? g->isect->info : nullptr;
                if (gi->mats.size() > 1) {
                    throw std::runtime_error("more than one material per geometry instance is not supported");
                }
                Material* m = gi->mats.empty() ? nullptr : gi->mats[0];
                std::ostringstream key;
                key.exceptions(std::ios::badbit);
                key << k.triangles << k.attrib.get() << k.isect.get();
                for (uint32_t r = 0; r < rts; r++) {
                    k.anyHit.push_back(m ? ref(m->ah, r) : nullptr);
                    k.closestHit.push_back(m ? ref(m->ch, r) : nullptr);
                    key << "," << k.anyHit.back().get() << "," << k.closestHit.back().get();
                }
                auto it = seen.find(key.str());
                if (it == seen.end()) {
                    it = seen.emplace(key.str(), (uint32_t)in.kinds.size()).first;
                    in.kinds.push_back(k);
                }
                kindOf.push_back(it->second);
            }
        }
        Pipeline* p = getPipeline(in);
        const LinkOutput& L = p->link;
        for (auto& r : L.globalRecords) {
            prepareObjects(r.first, nullptr);
        }
        if (scene) {
            for (Instance* gi : scene->instances) {
                for (auto& r : L.instanceRecords) {
                    prepareObjects(r.first, gi);
                }
            }
        }
        // anything reachable by id can be touched by any launch
        for (Buffer* b : buffers) {
            if (b && b->bytes()) {
                ensureGpu(b);
            }
        }
        for (Sampler* s : samplers) {
            if (s) {
                ensureTexture(s);
            }
        }
        std::vector<uint32_t> v(L.instanceBase + (size_t)L.instanceStride * (scene ? std::max<size_t>(scene->parts.size(), 1) : 1));
        header(v, p);
        for (auto& r : L.globalRecords) {
            fillRecord(v.data() + r.second, r.first, nullptr);
        }
        if (scene) {
            for (size_t i = 0; i < scene->parts.size(); i++) {
                const Scene::Part& part = scene->parts[i];
                uint32_t* rec = v.data() + L.instanceBase + i * L.instanceStride;
                rec[0] = kindOf[part.instance];
                rec[1] = part.first;
                for (auto& r : L.instanceRecords) {
                    fillRecord(rec + r.second, r.first, scene->instances[part.instance]);
                }
            }
        }
        setVars(v);
        writeDescriptors(scene ? scene->tlas.as : VK_NULL_HANDLE);
        dispatch(p, (uint32_t)w, (uint32_t)h, 0);
        for (auto& o : objs) {
            if (o && o->type == T_BUFFER) {
                Buffer* b = (Buffer*)o.get();
                if ((b->desc & BUF_OUTPUT) && b->gpuValid) {
                    b->hostValid = false;
                    b->touch();
                }
            }
        }
    }
};

// ---------------------------------------------------------------- speed test

static const char* kSpeedShader = R"(#version 460
#extension GL_EXT_ray_query : require
#extension GL_EXT_buffer_reference : require
#extension GL_EXT_buffer_reference_uvec2 : require
layout(local_size_x = 8, local_size_y = 8) in;
layout(buffer_reference, std430) buffer Out {
    uint hits;
};
layout(push_constant) uniform Pc {
    uvec2 scene;
    uvec2 result;
    uint rays;
} pc;
uint seed;
float rnd() {
    seed = seed * 747796405u + 2891336453u;
    uint w = ((seed >> ((seed >> 28) + 4u)) ^ seed) * 277803737u;
    return float((w >> 22) ^ w) / 4294967296.0;
}
void main() {
    seed = gl_GlobalInvocationID.y * 65536u + gl_GlobalInvocationID.x;
    uint n = 0u;
    for (uint i = 0u; i < pc.rays; i++) {
        vec3 from = vec3(rnd() * 256.0, 4.5 + rnd(), rnd() * 256.0);
        float y = rnd() * 2.0 - 1.0, a = rnd() * 6.2831853, r = sqrt(1.0 - y * y);
        rayQueryEXT q;
        rayQueryInitializeEXT(q, accelerationStructureEXT(pc.scene), gl_RayFlagsOpaqueEXT, 0xff, from, 0.001, vec3(cos(a) * r, y, sin(a) * r), 1e6);
        while (rayQueryProceedEXT(q)) {
        }
        n += rayQueryGetIntersectionTypeEXT(q, true) == gl_RayQueryCommittedIntersectionNoneEXT ? 0u : 1u;
    }
    atomicAdd(Out(pc.result).hits, n);
}
)";

// Rays per second in a small hilly scene, like bounce light on a terrain.
double speedTest(const GpuDeviceInfo& d) {
    Ctx c(d);
    Gpu& gpu = c.gpu;
    const uint32_t kGrid = 256, kSide = 256;
    std::vector<float> v;
    std::vector<uint32_t> ix;
    for (uint32_t z = 0; z <= kGrid; z++) {
        for (uint32_t x = 0; x <= kGrid; x++) {
            v.insert(v.end(), {(float)x, 3 * sinf(x * 0.21f) * cosf(z * 0.17f) + sinf(x * 1.3f + z * 0.9f), (float)z});
            if (x < kGrid && z < kGrid) {
                uint32_t a = z * (kGrid + 1) + x, b = a + kGrid + 1;
                ix.insert(ix.end(), {a, b, a + 1, a + 1, b, b + 1});
            }
        }
    }
    struct Freed {
        Ctx& c;
        AccelStruct blas, tlas;
        VkPipeline pipe = VK_NULL_HANDLE;
        explicit Freed(Ctx& ctx) : c(ctx) {}
        ~Freed() {
            vkDeviceWaitIdle(c.gpu.dev);
            c.freeAs(tlas);
            c.freeAs(blas);
            vkDestroyPipeline(c.gpu.dev, pipe, nullptr);
            c.gpu.pcacheDirty = false;      // the cache file belongs to the card that bakes
        }
    };
    const VkBufferUsageFlags in = VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    ScopedBuffer vb(gpu, v.size() * 4, in, Gpu::Local), ib(gpu, ix.size() * 4, in, Gpu::Local), inst(gpu, sizeof(VkAccelerationStructureInstanceKHR), in, Gpu::Local);
    ScopedBuffer result(gpu, 16, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, Gpu::Local);
    Freed f(c);
    gpu.upload(vb.b, v.data(), v.size() * 4);
    gpu.upload(ib.b, ix.data(), ix.size() * 4);
    VkAccelerationStructureGeometryKHR g{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
    g.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
    g.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
    auto& t = g.geometry.triangles;
    t.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
    t.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
    t.vertexData.deviceAddress = vb.b.addr;
    t.vertexStride = 12;
    t.maxVertex = (uint32_t)v.size() / 3 - 1;
    t.indexType = VK_INDEX_TYPE_UINT32;
    t.indexData.deviceAddress = ib.b.addr;
    f.blas = c.buildAs(VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, g, (uint32_t)ix.size() / 3);
    VkAccelerationStructureInstanceKHR is{};
    is.transform.matrix[0][0] = is.transform.matrix[1][1] = is.transform.matrix[2][2] = 1;
    is.mask = 0xff;
    is.accelerationStructureReference = f.blas.addr;
    gpu.upload(inst.b, &is, sizeof(is));
    VkAccelerationStructureGeometryKHR tg{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
    tg.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
    tg.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
    tg.geometry.instances.data.deviceAddress = inst.b.addr;
    f.tlas = c.buildAs(VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, tg, 1);
    struct {
        uint64_t scene, result;
        uint32_t rays;
    } pc{f.tlas.addr, result.b.addr, 1};
    VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, 20};
    VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.pushConstantRangeCount = 1;
    pl.pPushConstantRanges = &range;
    vkMake(vkCreatePipelineLayout, gpu.dev, pl, c.pipeLayout, "vkCreatePipelineLayout");     // the context frees it
    f.pipe = c.compile(kSpeedShader);
    for (bool warm = false;; warm = true) {
        VkCommandBuffer cmd = gpu.begin();
        vkCmdFillBuffer(cmd, result.b.buf, 0, VK_WHOLE_SIZE, 0);
        VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, f.pipe);
        vkCmdPushConstants(cmd, c.pipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, 20, &pc);
        vkCmdDispatch(cmd, kSide / 8, kSide / 8, 1);
        double t0 = nowMs();
        gpu.submit();
        double ms = std::max(nowMs() - t0, 0.01), rays = (double)kSide * kSide * pc.rays;
        // the first run only wakes the card up
        if (warm && (ms > 60 || pc.rays >= 1u << 15)) {
            uint32_t hits = 0;
            gpu.download(result.b, &hits, 4);
            // about half of the rays point at the ground
            if (hits < rays * 0.25 || hits > rays * 0.75) {
                throw std::runtime_error("the card traces rays wrongly");
            }
            return rays * 1000 / ms;
        }
        // more work for the next run, aiming at 100 ms: a long one makes the desktop stutter
        pc.rays = (uint32_t)std::min({pc.rays * 8.0, std::max(1.0, pc.rays * 100 / ms), 32768.0});
    }
}

// The card to use comes first.
static std::vector<GpuDeviceInfo>& cards() {
    auto& d = Gpu::devices();
    chooseDevice(d, speedTest);
    return d;
}

// ---------------------------------------------------------------- C API

static std::string gCreateError = "No Vulkan GPU with ray tracing support was found";

static RTresult failure(Ctx* c, const char* fn, const std::string& e, RTresult code) {
    errorf("%s: %s", fn, e.c_str());
    if (c) {
        c->error = e;
    } else {
        gCreateError = e;
    }
    return code;
}

// No C++ exception may leave the DLL: Bakery is built with another compiler and could not catch it.
template <class F> static RTresult guard(const char* fn, Ctx* c, F f) {
    try {
        try {
            return f();
        } catch (GpuError& e) {
            return failure(c, fn, e.what(), e.code == VK_ERROR_OUT_OF_DEVICE_MEMORY || e.code == VK_ERROR_OUT_OF_HOST_MEMORY ? RT_ERROR_MEMORY_ALLOCATION_FAILED : RT_ERROR_LAUNCH_FAILED);
        } catch (std::bad_alloc&) {
            return failure(c, fn, "out of system memory", RT_ERROR_MEMORY_ALLOCATION_FAILED);
        } catch (std::exception& e) {
            return failure(c, fn, e.what(), RT_ERROR_INVALID_SOURCE);
        }
    } catch (...) {
        return RT_ERROR_MEMORY_ALLOCATION_FAILED;       // not even enough memory for the message
    }
}

template <class T, class... A> static RTresult create(const char* fn, Ctx* c, T** out, A... a) {
    return guard(fn, c, [&]() {
        *out = c->add(new T(a...));
        return RT_SUCCESS;
    });
}

// Bakery only shows the number 1281 for these, so the log has to say which call it was.
static RTresult rejected(const char* fn, const char* condition) {
    static int count = 0;
    if (count < 20) {
        count++;
        errorf("%s: invalid value, needs %s", fn, condition);
    }
    return RT_ERROR_INVALID_VALUE;
}

static bool trace() {
    static int t = -1;
    if (t < 0) {
        char b[8];
        t = GetEnvironmentVariableA("BAKERYVK_TRACE", b, 8) ? 1 : 0;
    }
    return t == 1;
}
#define TR(...) do { if (trace()) { logf(__VA_ARGS__); } } while (0)

#define API extern "C" __declspec(dllexport) RTresult __cdecl
#define CTX(o) ((o)->ctx)
#define NEED(x) if (!(x)) { return rejected(__func__, #x); }
// Bakery ignores some failed calls and goes on to use the handle, so a failure must leave an empty handle, not a random one.
#define CLEAR(p) if (p) { *(p) = nullptr; }

API rtContextCreate(Ctx** out) {
    CLEAR(out);
    NEED(out);
    return guard("rtContextCreate", nullptr, [&]() {
        double t0 = nowMs();
        auto& d = cards();
        if (d.empty() || !d[0].usable) {
            return failure(nullptr, "rtContextCreate", d.empty() ? "No Vulkan GPU was found. Update your graphics driver." : "GPU \"" + d[0].name + "\": " + d[0].why, RT_ERROR_NO_DEVICE);
        }
        *out = new Ctx(d[0]);
        logf("BakeryVulkan %s on \"%s\" (%llu MB), ready after %.2f s", kVersion, d[0].name.c_str(), (unsigned long long)(d[0].memory >> 20), (nowMs() - t0) / 1000);
        return RT_SUCCESS;
    });
}
API rtContextDestroy(Ctx* c) {
    NEED(c);
    TR("rtContextDestroy after %llu launches", (unsigned long long)c->launches);
    bool used = c->launches;
    if (used) {
        logf("%.2f s: %llu launches (%llu a few samples at a time), %.2f s of GPU work in %llu submissions (longest %.0f ms, %s priority%s), including the scene; %.2f s for the scene and %.2f s for copying buffers; %.2f s preparing shaders", (::nowMs() - c->startMs) / 1000,
             (unsigned long long)c->launches, (unsigned long long)c->paused, c->gpu.gpuMs / 1000, (unsigned long long)c->gpu.submissions, c->gpu.longestMs, c->priority.name, c->gpu.lowPriority ? ", desktop first" : "", c->sceneMs / 1000, c->uploadMs / 1000, c->shaderMs / 1000);
    }
    double t0 = nowMs();
    delete c;
    if (used) {
        logf("closed after %.2f s", (nowMs() - t0) / 1000);
    }
    return RT_SUCCESS;
}
extern "C" __declspec(dllexport) void __cdecl rtContextGetErrorString(Ctx* c, RTresult code, const char** s) {
    static std::string last;
    const char* text = "out of system memory";
    try {
        last = c && !c->error.empty() ? c->error : code == RT_SUCCESS ? "Success" : c ? "Error " + std::to_string((int)code) : gCreateError;
        text = last.c_str();
    } catch (std::exception&) {
    }
    if (s) {
        *s = text;
    }
}
API rtContextGetDeviceCount(Ctx* c, unsigned* n) {
    NEED(c && n);
    *n = 1;
    return RT_SUCCESS;
}
API rtContextGetDevices(Ctx* c, int* d) {
    NEED(c && d);
    d[0] = 0;
    return RT_SUCCESS;
}
API rtContextSetDevices(Ctx*, unsigned, const int*) {
    return RT_SUCCESS;
}
API rtDeviceGetDeviceCount(unsigned* n) {
    NEED(n);
    *n = 0;
    return guard("rtDeviceGetDeviceCount", nullptr, [&]() {
        auto& d = cards();
        *n = !d.empty() && d[0].usable ? 1 : 0;
        return RT_SUCCESS;
    });
}
static RTresult deviceAttribute(int attr, RTsize size, void* p) {
    auto& d = cards();
    if (d.empty() || !d[0].usable) {
        return RT_ERROR_NO_DEVICE;
    }
    TR("rtDeviceGetAttribute %d size %d", attr, (int)size);
    memset(p, 0, size);
    int v = 0;
    switch (attr) {
    case 0: v = 1024; break;                            // threads per block
    case 1: v = 2000000; break;                         // clock in kHz
    case 2: v = 40; break;
    case 4: v = 1048576; break;                         // textures
    case 5:
        if (size) {
            strncpy((char*)p, d[0].name.c_str(), size - 1);
        }
        return RT_SUCCESS;
    case 6: {
        int cc[2] = {7, 5};
        memcpy(p, cc, std::min(size, sizeof(cc)));
        return RT_SUCCESS;
    }
    case 7: {
        RTsize m = d[0].memory;
        memcpy(p, &m, std::min(size, sizeof(m)));
        return RT_SUCCESS;
    }
    case 12: v = 1; break;                              // RT cores present
    }
    memcpy(p, &v, std::min(size, sizeof(v)));
    return RT_SUCCESS;
}
API rtDeviceGetAttribute(int, int attr, RTsize size, void* p) {
    NEED(p);
    return guard("rtDeviceGetAttribute", nullptr, [&]() {
        return deviceAttribute(attr, size, p);
    });
}
API rtContextGetAttribute(Ctx* c, int attr, RTsize size, void* p) {
    NEED(c && p);
    TR("rtContextGetAttribute %x", attr);
    memset(p, 0, size);
    if ((attr & 0x10000000) == 0x10000000) {
        RTsize m = c->gpu.availableMemory();
        memcpy(p, &m, std::min(size, sizeof(m)));
    } else {
        int v = attr == 0 ? 1048576 : attr == 1 ? 4 : 0;
        memcpy(p, &v, std::min(size, sizeof(v)));
    }
    return RT_SUCCESS;
}
API rtGlobalSetAttribute(int, RTsize, const void*) {
    return RT_SUCCESS;
}
API rtContextSetEntryPointCount(Ctx* c, unsigned n) {
    NEED(c && n <= 256);
    return guard("rtContextSetEntryPointCount", c, [&]() {
        c->raygen.resize(n);
        return RT_SUCCESS;
    });
}
API rtContextSetRayTypeCount(Ctx* c, unsigned n) {
    NEED(c && n <= 16);
    return guard("rtContextSetRayTypeCount", c, [&]() {
        c->miss.resize(n);
        return RT_SUCCESS;
    });
}
API rtContextSetRayGenerationProgram(Ctx* c, unsigned i, Program* p) {
    NEED(c && i < c->raygen.size());
    c->raygen[i] = p;
    return RT_SUCCESS;
}
API rtContextSetMissProgram(Ctx* c, unsigned i, Program* p) {
    NEED(c && i < c->miss.size());
    TR("miss[%u]=%s", i, p ? p->info->mod->file.c_str() : "null");
    c->miss[i] = p;
    return RT_SUCCESS;
}
API rtContextLaunch2D(Ctx* c, unsigned e, RTsize w, RTsize h) {
    NEED(c);
    return guard("rtContextLaunch2D", c, [&]() {
        double t = nowMs();
        c->launch(e, w, h);
        TR("launch %u %s %dx%d %.1f ms", e, c->raygen[e]->info->mod->file.c_str(), (int)w, (int)h, nowMs() - t);
        return RT_SUCCESS;
    });
}

// ---- variables
static RTresult declare(VarMap& m, Ctx* c, const char* n, Variable** v) {
    NEED(n && v);
    return guard("rtDeclareVariable", c, [&]() {
        auto it = m.find(n);
        if (it == m.end()) {
            it = m.emplace(n, c->add(new Variable(c, n))).first;
        }
        *v = it->second;
        return RT_SUCCESS;
    });
}
API rtContextDeclareVariable(Ctx* c, const char* n, Variable** v) {
    CLEAR(v);
    NEED(c);
    return declare(c->vars, c, n, v);
}
API rtGeometryInstanceDeclareVariable(Instance* g, const char* n, Variable** v) {
    CLEAR(v);
    NEED(g);
    return declare(g->vars, CTX(g), n, v);
}
API rtContextRemoveVariable(Ctx* c, Variable* v) {
    NEED(c && v);
    c->vars.erase(v->name);
    return RT_SUCCESS;
}
static RTresult setVar(Variable* v, const void* p, size_t n) {
    NEED(v && p);
    v->obj = nullptr;
    memcpy(v->data, p, n);
    return RT_SUCCESS;
}
API rtVariableSet1f(Variable* v, float a) {
    NEED(v);
    TR("%s=%g", v->name.c_str(), a);
    return setVar(v, &a, 4);
}
API rtVariableSet2f(Variable* v, float a, float b) {
    float f[] = {a, b};
    return setVar(v, f, 8);
}
API rtVariableSet3f(Variable* v, float a, float b, float d) {
    NEED(v);
    TR("%s=%g,%g,%g", v->name.c_str(), a, b, d);
    float f[] = {a, b, d};
    return setVar(v, f, 12);
}
API rtVariableSet4f(Variable* v, float a, float b, float d, float e) {
    float f[] = {a, b, d, e};
    return setVar(v, f, 16);
}
API rtVariableSet4fv(Variable* v, const float* f) {
    return setVar(v, f, 16);
}
API rtVariableSet1i(Variable* v, int a) {
    NEED(v);
    TR("%s=%d", v->name.c_str(), a);
    return setVar(v, &a, 4);
}
API rtVariableSet1ui(Variable* v, unsigned a) {
    return setVar(v, &a, 4);
}
API rtVariableSet4ui(Variable* v, unsigned a, unsigned b, unsigned d, unsigned e) {
    unsigned f[] = {a, b, d, e};
    return setVar(v, f, 16);
}
API rtVariableSetMatrix3x3fv(Variable* v, int transpose, const float* m) {
    NEED(m);
    float f[9];
    for (int i = 0; i < 9; i++) {
        f[i] = transpose ? m[(i % 3) * 3 + i / 3] : m[i];
    }
    return setVar(v, f, 36);
}
API rtVariableSetObject(Variable* v, Obj* o) {
    NEED(v);
    TR("%s=object type %d id %d", v->name.c_str(), o ? o->type : -1, o && o->type == T_BUFFER ? ((Buffer*)o)->id : o && o->type == T_SAMPLER ? ((Sampler*)o)->id : 0);
    v->obj = o;
    return RT_SUCCESS;
}

// ---- programs
// The preview writes a negative number for a sun without a cloud shadow. Bakery only loads a texture if it is above 0, but
// these programs also read one if it is negative. That texture does not exist, and the sun would be missing.
static void ignoreMissingCloudShadow(std::string& text) {
    size_t at = text.find("globalLights;");
    // the third vector of the light that is read holds the number in its last part
    for (int i = 0; i < 3 && at != std::string::npos; i++) {
        at = text.find("ld.v4.f32", at + 1);
    }
    size_t close = at == std::string::npos ? at : text.find('}', at), open = close == std::string::npos ? close : text.rfind('%', close);
    if (open == std::string::npos || open < at) {
        return;
    }
    const std::string test = "setp.neu.f32", rest = ", " + text.substr(open, close - open) + ", 0f00000000;";
    at = text.find(rest, close);
    size_t line = at == std::string::npos ? at : text.rfind('\n', at);
    line = line == std::string::npos ? line : text.find(test, line);
    if (line < at) {
        text.replace(line, test.size(), "setp.gt.f32");
    }
}

// Bakery's height map programs compute the normal in a box of size 1 and never bring it to world size. Slopes then look
// much steeper than they are, which moves sample points away and drops bounced light.
static void scaleHeightmapNormal(std::string& text) {
    if (text.find("heightmapMin[12]") == std::string::npos || text.find("heightmapMax[12]") == std::string::npos || text.find("normal[12]") == std::string::npos) {
        return;
    }
    static const char* const kDeclare = ".reg .f32 %fbvk<16>;\n";
    static const char* const kScale =
        "ld.global.f32 %fbvk0, [heightmapMin];\nld.global.f32 %fbvk1, [heightmapMin+4];\nld.global.f32 %fbvk2, [heightmapMin+8];\n"
        "ld.global.f32 %fbvk3, [heightmapMax];\nld.global.f32 %fbvk4, [heightmapMax+4];\nld.global.f32 %fbvk5, [heightmapMax+8];\n"
        "sub.f32 %fbvk3, %fbvk3, %fbvk0;\nsub.f32 %fbvk4, %fbvk4, %fbvk1;\nsub.f32 %fbvk5, %fbvk5, %fbvk2;\n"
        // slope = height / width, so x is multiplied by height / width of the box, and so is z
        "div.rn.f32 %fbvk3, %fbvk4, %fbvk3;\ndiv.rn.f32 %fbvk5, %fbvk4, %fbvk5;\n"
        "ld.global.f32 %fbvk6, [normal];\nld.global.f32 %fbvk7, [normal+4];\nld.global.f32 %fbvk8, [normal+8];\n"
        "mul.f32 %fbvk6, %fbvk6, %fbvk3;\nmul.f32 %fbvk8, %fbvk8, %fbvk5;\n"
        "mul.f32 %fbvk9, %fbvk6, %fbvk6;\nfma.rn.f32 %fbvk9, %fbvk7, %fbvk7, %fbvk9;\nfma.rn.f32 %fbvk9, %fbvk8, %fbvk8, %fbvk9;\n"
        "sqrt.rn.f32 %fbvk9, %fbvk9;\nrcp.rn.f32 %fbvk9, %fbvk9;\n"
        "mul.f32 %fbvk6, %fbvk6, %fbvk9;\nmul.f32 %fbvk7, %fbvk7, %fbvk9;\nmul.f32 %fbvk8, %fbvk8, %fbvk9;\n"
        "st.global.f32 [normal], %fbvk6;\nst.global.f32 [normal+4], %fbvk7;\nst.global.f32 [normal+8], %fbvk8;\n";
    size_t p = text.find("_rt_report_intersection");
    size_t body = p == std::string::npos ? p : text.rfind("\n{", p);
    if (body == std::string::npos) {
        return;
    }
    while (p != std::string::npos) {
        size_t line = text.rfind('\n', p) + 1;
        text.insert(line, kScale);
        p = text.find("_rt_report_intersection", p + strlen(kScale) + 1);
    }
    text.insert(body + 2, std::string("\n") + kDeclare);
}
API rtProgramCreateFromPTXFile(Ctx* c, const char* file, const char* entry, Program** out) {
    CLEAR(out);
    NEED(c && file && entry && out);
    return guard("rtProgramCreateFromPTXFile", c, [&]() {
        std::string key = std::string(file) + "|" + entry;
        auto& info = c->programs[key];
        if (!info) {
            auto& mod = c->modules[file];
            if (!mod) {
                std::ifstream f(file, std::ios::binary);
                if (!f) {
                    return failure(c, "rtProgramCreateFromPTXFile", std::string("cannot open ") + file, RT_ERROR_FILE_NOT_FOUND);
                }
                f.seekg(0, std::ios::end);
                if (!f || f.tellg() > 16 * 1024 * 1024) {
                    return failure(c, "rtProgramCreateFromPTXFile", std::string("not a program file: ") + file, RT_ERROR_INVALID_SOURCE);
                }
                std::string text((size_t)f.tellg(), 0);
                f.seekg(0);
                if (!f.read(&text[0], (std::streamsize)text.size())) {
                    return failure(c, "rtProgramCreateFromPTXFile", std::string("cannot read ") + file, RT_ERROR_FILE_NOT_FOUND);
                }
                if (!strncmp(file, "heightfield", 11)) {
                    scaleHeightmapNormal(text);
                } else if (!strncmp(file, "lmPreview", 9)) {
                    ignoreMissingCloudShadow(text);
                }
                mod = PtxModule::parse(file, text);
            }
            info = ProgramInfo::create(mod, entry);
            if (!info) {
                return failure(c, "rtProgramCreateFromPTXFile", std::string(file) + " has no program " + entry, RT_ERROR_INVALID_SOURCE);
            }
        }
        Program* p = c->add(new Program(c));
        p->info = info;
        *out = p;
        return RT_SUCCESS;
    });
}
API rtProgramValidate(Program*) {
    return RT_SUCCESS;
}

// ---- buffers
API rtBufferCreate(Ctx* c, unsigned desc, Buffer** b) {
    CLEAR(b);
    NEED(c && b);
    return guard("rtBufferCreate", c, [&]() {
        *b = c->add(new Buffer(c));
        (*b)->desc = desc;
        return RT_SUCCESS;
    });
}
static void resized(Buffer* b) {
    if (b->gpu.buf) {
        b->ctx->gpu.destroy(b->gpu);
    }
    b->ctx->freeHost(b);
    b->gpuValid = false;
    b->touch();
}
API rtBufferSetFormat(Buffer* b, unsigned f) {
    NEED(b && !b->mapCount);        // a change of size frees the memory that the caller still has mapped
    b->format = f;
    resized(b);
    return RT_SUCCESS;
}
API rtBufferSetElementSize(Buffer* b, RTsize s) {
    NEED(b && !b->mapCount && s <= 65536);
    b->userSize = s;
    resized(b);
    return RT_SUCCESS;
}
static RTresult setSize(Buffer* b, uint32_t dims, size_t w, size_t h, size_t d) {
    // Bakery's largest buffers are a few GB; the limits also keep the size calculations from overflowing
    NEED(b && !b->mapCount && w <= (1ull << 32) && h <= 65536 && d <= 65536 && w * h <= (1ull << 34) && w * h * d <= (1ull << 34));
    b->dims = dims;
    if (b->w != w || b->h != h || b->d != d) {
        b->w = w;
        b->h = h;
        b->d = d;
        resized(b);
    }
    return RT_SUCCESS;
}
API rtBufferSetSize1D(Buffer* b, RTsize w) {
    return setSize(b, 1, w, 1, 1);
}
API rtBufferSetSize2D(Buffer* b, RTsize w, RTsize h) {
    return setSize(b, 2, w, h, 1);
}
API rtBufferSetSize3D(Buffer* b, RTsize w, RTsize h, RTsize d) {
    return setSize(b, 3, w, h, d);
}
API rtBufferSetMipLevelCount(Buffer* b, unsigned n) {
    NEED(b && n && n <= 32 && !b->mapCount);
    b->levels = n;
    resized(b);
    return RT_SUCCESS;
}
API rtBufferMapEx(Buffer* b, unsigned flags, unsigned level, void*, void** out) {
    CLEAR(out);
    NEED(b && out && level < b->levels);
    return guard("rtBufferMap", b->ctx, [&]() {
        b->ctx->toHost(b);
        b->mapCount++;
        b->mapWrites |= flags != 1;
        *out = b->data() + b->levelOffset(level);
        return RT_SUCCESS;
    });
}
API rtBufferMap(Buffer* b, void** out) {
    CLEAR(out);
    NEED(b);
    // OUTPUT-only buffers are mapped for reading, but writing to them is allowed too
    return rtBufferMapEx(b, 2, 0, nullptr, out);
}
API rtBufferUnmapEx(Buffer* b, unsigned) {
    NEED(b && b->mapCount);
    if (--b->mapCount == 0 && b->mapWrites) {
        b->mapWrites = false;
        b->gpuValid = false;
        b->touch();
    }
    return RT_SUCCESS;
}
API rtBufferUnmap(Buffer* b) {
    return rtBufferUnmapEx(b, 0);
}
API rtBufferGetId(Buffer* b, int* id) {
    NEED(b && id);
    return guard("rtBufferGetId", b->ctx, [&]() {
        if (!b->id) {
            b->ctx->buffers.push_back(b);
            b->id = (int)b->ctx->buffers.size() - 1;
        }
        *id = b->id;
        return RT_SUCCESS;
    });
}
// For Bakery's OpenImageDenoise2 denoiser, which reads and writes through it between launches. Here it is ordinary memory.
API rtBufferGetDevicePointer(Buffer* b, int, void** p) {
    CLEAR(p);
    NEED(b && p);
    return guard("rtBufferGetDevicePointer", b->ctx, [&]() {
        b->ctx->toHost(b);
        b->gpuValid = false;
        b->touch();
        *p = b->data();
        return RT_SUCCESS;
    });
}

// ---- for oidn2.cpp, which shares the log, the settings and the choice of the card
extern "C" __declspec(dllexport) void bakeryvkLog(const char* text, int isError) {
    if (isError) {
        errorf("%s", text);
    } else {
        logf("%s", text);
    }
}
// Returns 0 without a card, 1 with one, 2 if its LUID is valid too. cpu: the settings ask for the CPU.
extern "C" __declspec(dllexport) int bakeryvkCard(uint8_t* uuid, uint8_t* luid, char* name, size_t nameSize, int* cpu) {
    try {
        *cpu = settings().cpuDenoiser;
        auto& d = cards();
        if (d.empty() || !d[0].usable) {
            return 0;
        }
        memcpy(uuid, d[0].uuid, VK_UUID_SIZE);
        memcpy(luid, d[0].luid, VK_LUID_SIZE);
        snprintf(name, nameSize, "%s", d[0].name.c_str());
        return d[0].hasLuid ? 2 : 1;
    } catch (...) {
        return 0;
    }
}
static void erase(Ctx* c, Obj* o) {
    for (auto& p : c->objs) {
        if (p.get() == o) {
            std::swap(p, c->objs.back());
            c->objs.pop_back();
            return;
        }
    }
}
API rtBufferDestroy(Buffer* b) {
    NEED(b);
    Ctx* c = b->ctx;
    c->gpu.destroy(b->gpu);
    c->freeHost(b);
    if (b->id) {
        c->buffers[b->id] = nullptr;
    }
    for (auto& o : c->objs) {
        if (o->type == T_VARIABLE && ((Variable*)o.get())->obj == b) {
            ((Variable*)o.get())->obj = nullptr;
        } else if (o->type == T_SAMPLER && ((Sampler*)o.get())->buffer == b) {
            ((Sampler*)o.get())->buffer = nullptr;
        } else if (o->type == T_TRIANGLES || o->type == T_GEOMETRY) {
            GeometryBase* g = (GeometryBase*)o.get();
            g->vb = g->vb == b ? nullptr : g->vb;
            g->ib = g->ib == b ? nullptr : g->ib;
        }
    }
    erase(c, b);
    return RT_SUCCESS;
}

// ---- textures
API rtTextureSamplerCreate(Ctx* c, Sampler** s) {
    CLEAR(s);
    NEED(c && s);
    return guard("rtTextureSamplerCreate", c, [&]() {
        c->samplers.reserve(c->samplers.size() + 1);
        Sampler* n = c->add(new Sampler(c));
        n->id = (int)c->samplers.size();
        c->samplers.push_back(n);
        *s = n;
        return RT_SUCCESS;
    });
}
API rtTextureSamplerDestroy(Sampler* s) {
    NEED(s);
    Ctx* c = s->ctx;
    c->freeGpu(s);
    c->samplers[s->id] = nullptr;
    for (auto& o : c->objs) {
        if (o->type == T_VARIABLE && ((Variable*)o.get())->obj == s) {
            ((Variable*)o.get())->obj = nullptr;
        }
    }
    erase(c, s);
    return RT_SUCCESS;
}
API rtTextureSamplerGetId(Sampler* s, int* id) {
    NEED(s && id);
    *id = s->id;
    return RT_SUCCESS;
}
API rtTextureSamplerSetArraySize(Sampler*, unsigned) {
    return RT_SUCCESS;
}
API rtTextureSamplerSetMipLevelCount(Sampler*, unsigned) {
    return RT_SUCCESS;
}
API rtTextureSamplerSetMaxAnisotropy(Sampler*, float) {
    return RT_SUCCESS;
}
API rtTextureSamplerSetWrapMode(Sampler* s, unsigned d, int m) {
    NEED(s && d < 3);
    s->wrap[d] = m;
    s->dirty = true;
    return RT_SUCCESS;
}
API rtTextureSamplerSetFilteringModes(Sampler* s, int mn, int mg, int mp) {
    NEED(s);
    s->minF = mn;
    s->magF = mg;
    s->mipF = mp;
    s->dirty = true;
    return RT_SUCCESS;
}
API rtTextureSamplerSetReadMode(Sampler* s, int m) {
    NEED(s);
    s->readMode = m;
    s->dirty = true;
    return RT_SUCCESS;
}
API rtTextureSamplerSetIndexingMode(Sampler* s, int m) {
    NEED(s);
    s->indexMode = m;
    s->dirty = true;
    return RT_SUCCESS;
}
API rtTextureSamplerSetBuffer(Sampler* s, unsigned, unsigned, Buffer* b) {
    NEED(s);
    s->buffer = b;
    s->dirty = true;
    return RT_SUCCESS;
}

// ---- scene
API rtAccelerationCreate(Ctx* c, Accel** a) {
    CLEAR(a);
    NEED(c && a);
    return create("rtAccelerationCreate", c, a, c);
}
API rtAccelerationMarkDirty(Accel* a) {
    NEED(a);
    a->dirty = true;
    return RT_SUCCESS;
}
API rtAccelerationSetProperty(Accel*, const char*, const char*) {
    return RT_SUCCESS;
}
API rtGeometryDeclareVariable(GeometryBase* g, const char* n, Variable** v) {
    CLEAR(v);
    NEED(g);
    return declare(g->vars, CTX(g), n, v);
}
API rtAccelerationSetBuilder(Accel*, const char*) {
    return RT_SUCCESS;
}
API rtAccelerationSetTraverser(Accel*, const char*) {
    return RT_SUCCESS;
}
API rtGroupCreate(Ctx* c, Group** g) {
    CLEAR(g);
    NEED(c && g);
    return create("rtGroupCreate", c, g, T_GROUP, c);
}
API rtGeometryGroupCreate(Ctx* c, Group** g) {
    CLEAR(g);
    NEED(c && g);
    return create("rtGeometryGroupCreate", c, g, T_GGROUP, c);
}
API rtGroupSetAcceleration(Group* g, Accel* a) {
    NEED(g);
    g->accel = a;
    return RT_SUCCESS;
}
API rtGeometryGroupSetAcceleration(Group* g, Accel* a) {
    return rtGroupSetAcceleration(g, a);
}
API rtGroupSetChildCount(Group* g, unsigned n) {
    NEED(g && n <= (1u << 24));
    return guard("rtGroupSetChildCount", g->ctx, [&]() {
        g->kids.resize(n);
        return RT_SUCCESS;
    });
}
API rtGeometryGroupSetChildCount(Group* g, unsigned n) {
    return rtGroupSetChildCount(g, n);
}
API rtGroupSetChild(Group* g, unsigned i, Obj* o) {
    NEED(g && i < g->kids.size());
    g->kids[i] = o;
    return RT_SUCCESS;
}
API rtGeometryGroupSetChild(Group* g, unsigned i, Obj* o) {
    return rtGroupSetChild(g, i, o);
}
API rtGeometryInstanceCreate(Ctx* c, Instance** g) {
    CLEAR(g);
    NEED(c && g);
    return create("rtGeometryInstanceCreate", c, g, c);
}
API rtGeometryInstanceSetGeometry(Instance* i, GeometryBase* g) {
    NEED(i);
    i->geom = g;
    return RT_SUCCESS;
}
API rtGeometryInstanceSetGeometryTriangles(Instance* i, GeometryBase* g) {
    NEED(i);
    i->geom = g;
    return RT_SUCCESS;
}
API rtGeometryInstanceSetMaterialCount(Instance* i, unsigned n) {
    NEED(i && n <= (1u << 24));
    return guard("rtGeometryInstanceSetMaterialCount", i->ctx, [&]() {
        i->mats.resize(n);
        return RT_SUCCESS;
    });
}
API rtGeometryInstanceSetMaterial(Instance* i, unsigned k, Material* m) {
    NEED(i && k < i->mats.size());
    i->mats[k] = m;
    return RT_SUCCESS;
}
API rtMaterialCreate(Ctx* c, Material** m) {
    CLEAR(m);
    NEED(c && m);
    return create("rtMaterialCreate", c, m, c);
}
API rtMaterialSetClosestHitProgram(Material* m, unsigned r, Program* p) {
    NEED(m && r < 16);
    TR("closesthit[%u]=%s", r, p ? p->info->mod->file.c_str() : "null");
    return guard("rtMaterialSetClosestHitProgram", m->ctx, [&]() {
        m->ch[r] = p;
        return RT_SUCCESS;
    });
}
API rtMaterialSetAnyHitProgram(Material* m, unsigned r, Program* p) {
    NEED(m && r < 16);
    TR("anyhit[%u]=%s", r, p ? p->info->mod->file.c_str() : "null");
    return guard("rtMaterialSetAnyHitProgram", m->ctx, [&]() {
        m->ah[r] = p;
        return RT_SUCCESS;
    });
}
API rtGeometryCreate(Ctx* c, GeometryBase** g) {
    CLEAR(g);
    NEED(c && g);
    return create("rtGeometryCreate", c, g, T_GEOMETRY, c);
}
API rtGeometryTrianglesCreate(Ctx* c, GeometryBase** g) {
    CLEAR(g);
    NEED(c && g);
    return create("rtGeometryTrianglesCreate", c, g, T_TRIANGLES, c);
}
API rtGeometrySetPrimitiveCount(GeometryBase* g, unsigned n) {
    NEED(g);
    TR("primitives %u", n);
    g->prims = n;
    return RT_SUCCESS;
}
API rtGeometryTrianglesSetPrimitiveCount(GeometryBase* g, unsigned n) {
    return rtGeometrySetPrimitiveCount(g, n);
}
API rtGeometrySetBoundingBoxProgram(GeometryBase* g, Program* p) {
    NEED(g);
    g->bbox = p;
    return RT_SUCCESS;
}
API rtGeometrySetIntersectionProgram(GeometryBase* g, Program* p) {
    NEED(g);
    TR("intersection=%s", !p ? "null" : p->info->mod->file.c_str());
    if (g->isect != p) {
        g->isect = p;
        for (auto& s : g->ctx->scenes) {
            s.second.valid = false;
        }
    }
    return RT_SUCCESS;
}
API rtGeometryTrianglesSetAttributeProgram(GeometryBase* g, Program* p) {
    NEED(g);
    TR("attribute=%s", !p ? "null" : p->info->mod->file.c_str());
    g->attrib = p;
    return RT_SUCCESS;
}
API rtGeometryTrianglesSetVertices(GeometryBase* g, unsigned n, Buffer* b, RTsize off, RTsize stride, unsigned fmt) {
    NEED(g);
    if (fmt != FMT_FLOAT + 2) {
        return failure(g->ctx, "rtGeometryTrianglesSetVertices", "vertex format", RT_ERROR_NOT_SUPPORTED);
    }
    g->vb = b;
    g->vcount = n;
    g->voff = off;
    g->vstride = stride;
    return RT_SUCCESS;
}
API rtGeometryTrianglesSetTriangleIndices(GeometryBase* g, Buffer* b, RTsize off, RTsize stride, unsigned fmt) {
    NEED(g);
    if ((fmt != FMT_UINT + 2 && fmt != FMT_INT + 2) || (stride && stride != 12)) {
        return failure(g->ctx, "rtGeometryTrianglesSetTriangleIndices", "index format", RT_ERROR_NOT_SUPPORTED);
    }
    g->ib = b;
    g->ioff = off;
    return RT_SUCCESS;
}

// ---- NVIDIA's AI denoiser cannot be replaced; report it as missing so that Bakery falls back to OpenImageDenoise
API rtPostProcessingStageCreateBuiltin(Ctx* c, const char*, void**) {
    return failure(c, "rtPostProcessingStageCreateBuiltin", "The OptiX denoiser needs an NVIDIA GPU. Choose OpenImageDenoise instead.", RT_ERROR_NOT_SUPPORTED);
}
API rtPostProcessingStageDeclareVariable(void*, const char*, void**) {
    return RT_ERROR_NOT_SUPPORTED;
}
API rtCommandListCreate(Ctx*, void**) {
    return RT_ERROR_NOT_SUPPORTED;
}
API rtCommandListAppendPostprocessingStage(void*, void*, RTsize, RTsize) {
    return RT_ERROR_NOT_SUPPORTED;
}
API rtCommandListFinalize(void*) {
    return RT_ERROR_NOT_SUPPORTED;
}
API rtCommandListExecute(void*) {
    return RT_ERROR_NOT_SUPPORTED;
}
