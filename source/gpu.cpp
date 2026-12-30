#include "gpu.hpp"
#include <windows.h>
#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>

#define X(n) PFN_##n n;
VK_FUNCS(X)
VK_INST_FUNCS(X)
#undef X
static PFN_vkGetInstanceProcAddr vkGetInstanceProcAddrP;
static VkInstance gInstance;

static std::wstring envPath(const wchar_t* name) {
    wchar_t b[MAX_PATH] = {};
    DWORD n = GetEnvironmentVariableW(name, b, MAX_PATH);
    return n && n < MAX_PATH ? std::wstring(b) : std::wstring();
}

// Empty if there is no private folder to use. The caches and the log are skipped then: the current directory
// is Bakery's own folder and must not be used as a replacement.
const std::wstring& cacheDir() {
    static const std::wstring dir = []() {
        std::wstring d = envPath(L"BAKERYVK_CACHE");
        if (d.empty()) {
            d = envPath(L"LOCALAPPDATA");
            if (!d.empty()) {
                d += L"\\BakeryVulkan";
            }
        }
        if (!d.empty() && !CreateDirectoryW(d.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) {
            d.clear();
        }
        return d;
    }();
    return dir;
}

// Small text files that are shared with the window in Unity. They can be missing, damaged or edited by hand.
static std::string readText(const wchar_t* name) {
    std::string s;
    if (cacheDir().empty()) {
        return s;
    }
    if (FILE* f = _wfopen((cacheDir() + L"\\" + name).c_str(), L"rb")) {
        char b[16384];
        s.assign(b, fread(b, 1, sizeof(b), f));
        fclose(f);
    }
    return s;
}

static void writeText(const wchar_t* name, const std::string& s) {
    if (cacheDir().empty() || readText(name) == s) {
        return;
    }
    std::wstring dst = cacheDir() + L"\\" + name, tmp = dst + L"." + std::to_wstring(GetCurrentProcessId());
    FILE* f = _wfopen(tmp.c_str(), L"wb");
    if (!f) {
        return;
    }
    bool ok = fwrite(s.data(), 1, s.size(), f) == s.size();
    ok = fclose(f) == 0 && ok;
    if (!ok || !MoveFileExW(tmp.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(tmp.c_str());
    }
}

static std::vector<std::string> split(const std::string& s, char c) {
    std::vector<std::string> v(1);
    for (char x : s) {
        if (x == c) {
            v.emplace_back();
        } else if (x != '\r') {
            v.back() += x;
        }
    }
    return v;
}

static Settings readSettings() {
    Settings v;
    for (const std::string& line : split(readText(L"settings.txt"), '\n')) {
        size_t eq = line.find('=');
        if (eq == std::string::npos) {
            continue;
        }
        std::string key = line.substr(0, eq), value = line.substr(eq + 1);
        if (key == "gpu") {
            v.gpu = value == "auto" ? "" : value.substr(0, 64);
        } else if (key == "gpuName") {
            v.gpuName = value.substr(0, 256);
        } else if (key == "log") {
            v.debug = value == "debug";
        } else if (key == "denoiser") {
            v.cpuDenoiser = value == "cpu";
        }
    }
    char b[8] = {};
    v.debug = v.debug || GetEnvironmentVariableA("BAKERYVK_TRACE", b, sizeof(b)) || (GetEnvironmentVariableA("BAKERYVK_LOG", b, sizeof(b)) == 5 && !strcmp(b, "debug"));
    return v;
}

const Settings& settings() {
    static const Settings s = readSettings();
    return s;
}

static char gCard[256];         // for the error lines

static void writeLog(const char* start, const char* fmt, va_list va) {
    static const HANDLE h = []() {
        if (cacheDir().empty()) {
            return INVALID_HANDLE_VALUE;
        }
        std::wstring p = cacheDir() + L"\\log.txt";
        WIN32_FILE_ATTRIBUTE_DATA fa;
        if (GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &fa) && (fa.nFileSizeHigh || fa.nFileSizeLow > 4000000)) {
            MoveFileExW(p.c_str(), (cacheDir() + L"\\log.old.txt").c_str(), MOVEFILE_REPLACE_EXISTING);
        }
        return CreateFileW(p.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_ALWAYS, 0, nullptr);
    }();
    if (h == INVALID_HANDLE_VALUE) {
        return;
    }
    char b[4096];
    int n = std::min(snprintf(b, 512, "[%lu] %s", (unsigned long)GetCurrentProcessId(), start), 511);
    int m = vsnprintf(b + n, sizeof(b) - n - 2, fmt, va);
    n = std::min<int>(n + std::max(m, 0), (int)sizeof(b) - 3);
    b[n++] = '\n';
    DWORD w;
    WriteFile(h, b, n, &w, nullptr);
}

void logf(const char* fmt, ...) {
    if (settings().debug) {
        va_list va;
        va_start(va, fmt);
        writeLog("", fmt, va);
        va_end(va);
    }
}

void errorf(const char* fmt, ...) {
    SYSTEMTIME t;
    GetLocalTime(&t);
    char b[400];
    snprintf(b, sizeof(b), "%04d-%02d-%02d %02d:%02d:%02d ERROR, BakeryVulkan %s on %s: ", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, kVersion, gCard[0] ? gCard : "no card yet");
    va_list va;
    va_start(va, fmt);
    writeLog(b, fmt, va);
    va_end(va);
}

// ---- cache files: a header with a checksum, so that a damaged or cut-off file is never handed to the driver
struct CacheHeader {
    char magic[8];
    uint64_t key, size, sum;
};
static const char kMagic[8] = {'B', 'V', 'K', 'C', 'A', 'C', 'H', '2'};
static const size_t kMaxCacheFile = 256u << 20;

uint64_t hash64(const void* p, size_t n, uint64_t h) {
    const uint8_t* b = (const uint8_t*)p;
    for (size_t i = 0; i < n; i++) {
        h = (h ^ b[i]) * 1099511628211ull;
    }
    return h;
}

std::vector<char> readCache(const std::wstring& name, uint64_t key) {
    std::vector<char> out;
    if (cacheDir().empty()) {
        return out;
    }
    FILE* f = _wfopen((cacheDir() + L"\\" + name).c_str(), L"rb");
    if (!f) {
        return out;
    }
    CacheHeader h;
    char extra;
    bool ok = fread(&h, sizeof(h), 1, f) == 1 && !memcmp(h.magic, kMagic, 8) && h.key == key && h.size && h.size <= kMaxCacheFile;
    if (ok) {
        // read in pieces, so that a wrong size in the header cannot reserve much more memory than the file has data
        while (ok && out.size() < h.size) {
            size_t at = out.size(), n = std::min<size_t>(h.size - at, 1 << 20);
            out.resize(at + n);
            ok = fread(out.data() + at, 1, n, f) == n;
        }
        ok = ok && fread(&extra, 1, 1, f) == 0 && hash64(out.data(), out.size()) == h.sum;
    }
    fclose(f);
    if (!ok) {
        logf("ignoring the damaged or outdated cache file %ls", name.c_str());
        out.clear();
    }
    return out;
}

void writeCache(const std::wstring& name, uint64_t key, const void* data, size_t size) {
    if (cacheDir().empty() || !size || size > kMaxCacheFile) {
        return;
    }
    // several bake processes can run at once, so write aside and swap in
    std::wstring dst = cacheDir() + L"\\" + name, tmp = dst + L"." + std::to_wstring(GetCurrentProcessId());
    FILE* f = _wfopen(tmp.c_str(), L"wb");
    if (!f) {
        return;
    }
    CacheHeader h;
    memcpy(h.magic, kMagic, 8);
    h.key = key;
    h.size = size;
    h.sum = hash64(data, size);
    bool ok = fwrite(&h, sizeof(h), 1, f) == 1 && fwrite(data, 1, size, f) == size;
    ok = fclose(f) == 0 && ok;
    if (!ok || !MoveFileExW(tmp.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(tmp.c_str());
    }
}

void vkCheck(VkResult r, const char* what) {
    if (r != VK_SUCCESS) {
        char b[256];
        snprintf(b, sizeof(b), "%s failed (Vulkan error %d%s)", what, (int)r,
                 r == VK_ERROR_DEVICE_LOST ? ", the GPU driver reset" : r == VK_ERROR_OUT_OF_DEVICE_MEMORY ? ", out of video memory" : "");
        throw GpuError(b, r);
    }
}

struct FeatureChain {
    VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    VkPhysicalDeviceVulkan11Features v11{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES};
    VkPhysicalDeviceVulkan12Features v12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceAccelerationStructureFeaturesKHR as{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR};
    VkPhysicalDeviceRayQueryFeaturesKHR rq{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR};
    FeatureChain() {
        f2.pNext = &v11;
        v11.pNext = &v12;
        v12.pNext = &as;
        as.pNext = &rq;
    }
};

#define NEEDED(X) \
    X(f2.features.shaderInt64) X(f2.features.shaderInt16) X(v11.storageBuffer16BitAccess) X(v12.storageBuffer8BitAccess) X(v12.bufferDeviceAddress) \
    X(v12.scalarBlockLayout) X(v12.runtimeDescriptorArray) X(v12.descriptorBindingPartiallyBound) \
    X(v12.shaderSampledImageArrayNonUniformIndexing) X(as.accelerationStructure) X(rq.rayQuery)

std::vector<GpuDeviceInfo>& Gpu::devices() {
    static std::vector<GpuDeviceInfo> list;
    static bool done = false;
    if (done) {
        return list;
    }
    done = true;
    // Only from Windows' own folder. A bare name would also search Bakery's folder and the current directory,
    // where another file with this name could be loaded instead.
    HMODULE lib = LoadLibraryExW(L"vulkan-1.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!lib) {
        errorf("vulkan-1.dll could not be loaded from the Windows system folder (error %lu): the graphics driver has no Vulkan support installed", (unsigned long)GetLastError());
        return list;
    }
    vkGetInstanceProcAddrP = (PFN_vkGetInstanceProcAddr)(void*)GetProcAddress(lib, "vkGetInstanceProcAddr");
    auto create = vkGetInstanceProcAddrP ? (PFN_vkCreateInstance)vkGetInstanceProcAddrP(nullptr, "vkCreateInstance") : nullptr;
    if (!create) {
        errorf("vulkan-1.dll is not a working Vulkan loader");
        return list;
    }
    VkApplicationInfo ai{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    ai.pApplicationName = "BakeryVulkan";
    ai.apiVersion = VK_API_VERSION_1_2;
    VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ci.pApplicationInfo = &ai;
    VkResult r = create(&ci, nullptr, &gInstance);
    if (r != VK_SUCCESS) {
        errorf("vkCreateInstance failed: %d", (int)r);
        return list;
    }
#define X(n) n = (PFN_##n)vkGetInstanceProcAddrP(gInstance, #n); if (!n) { errorf("missing Vulkan function " #n); return list; }
    VK_INST_FUNCS(X)
#undef X
    uint32_t n = 0;
    vkEnumeratePhysicalDevices(gInstance, &n, nullptr);
    std::vector<VkPhysicalDevice> pd(n);
    vkEnumeratePhysicalDevices(gInstance, &n, pd.data());
    pd.resize(n);
    for (VkPhysicalDevice p : pd) {
        GpuDeviceInfo d;
        d.phys = p;
        VkPhysicalDeviceProperties pr;
        vkGetPhysicalDeviceProperties(p, &pr);
        d.name = pr.deviceName;
        d.vendor = pr.vendorID;
        d.type = pr.deviceType;
        d.driver = pr.driverVersion;
        if (pr.apiVersion >= VK_API_VERSION_1_1) {
            VkPhysicalDeviceIDProperties ids{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
            VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
            p2.pNext = &ids;
            vkGetPhysicalDeviceProperties2(p, &p2);
            memcpy(d.uuid, ids.deviceUUID, VK_UUID_SIZE);
            memcpy(d.luid, ids.deviceLUID, VK_LUID_SIZE);
            d.hasLuid = ids.deviceLUIDValid;
        }
        for (uint8_t x : d.uuid) {
            char hex[4];
            snprintf(hex, sizeof(hex), "%02x", x);
            d.id += hex;
        }
        size_t same = std::count_if(list.begin(), list.end(), [&](const GpuDeviceInfo& e) { return !memcmp(e.uuid, d.uuid, VK_UUID_SIZE); });
        if (same) {
            d.id += "-" + std::to_string(same + 1);
        }
        VkPhysicalDeviceMemoryProperties mp;
        vkGetPhysicalDeviceMemoryProperties(p, &mp);
        for (uint32_t i = 0; i < mp.memoryHeapCount; i++) {
            if (mp.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) {
                d.memory = std::max<uint64_t>(d.memory, mp.memoryHeaps[i].size);
            }
        }
        uint32_t en = 0;
        vkEnumerateDeviceExtensionProperties(p, nullptr, &en, nullptr);
        std::vector<VkExtensionProperties> ex(en);
        vkEnumerateDeviceExtensionProperties(p, nullptr, &en, ex.data());
        ex.resize(en);
        auto has = [&](const char* e) {
            return std::any_of(ex.begin(), ex.end(), [&](const VkExtensionProperties& x) { return !strcmp(x.extensionName, e); });
        };
        if (pr.apiVersion < VK_API_VERSION_1_2) {
            d.why = "driver only supports an old Vulkan version";
        } else if (!has("VK_KHR_ray_query") || !has("VK_KHR_acceleration_structure")) {
            d.why = "no hardware ray tracing (needs AMD RX 6000 or newer, NVIDIA RTX, or Intel Arc)";
        } else {
            FeatureChain f;
            vkGetPhysicalDeviceFeatures2(p, &f.f2);
#define X(n) if (!f.n) { d.why = "missing feature " #n; }
            NEEDED(X)
#undef X
        }
        d.usable = d.why.empty();
        list.push_back(d);
    }
    auto rank = [](const GpuDeviceInfo& d) {
        int t = d.type == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 0 : d.type == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 1 : d.type == VK_PHYSICAL_DEVICE_TYPE_CPU ? 3 : 2;
        return (d.usable ? 0 : 10) + t;
    };
    std::stable_sort(list.begin(), list.end(), [&](const GpuDeviceInfo& a, const GpuDeviceInfo& b) {
        return rank(a) != rank(b) ? rank(a) < rank(b) : a.memory > b.memory;
    });
    for (auto& d : list) {
        if (!d.usable) {
            logf("GPU \"%s\" cannot be used: %s", d.name.c_str(), d.why.c_str());
        }
    }
    return list;
}

static void saveSpeeds(const std::vector<GpuDeviceInfo>& list) {
    std::string s;
    for (const GpuDeviceInfo& d : list) {
        if (d.speed) {
            s += d.id + " " + std::to_string(d.driver) + " " + std::to_string((long long)d.speed) + "\n";
        }
    }
    writeText(L"speed.txt", s);
}

// The window in Unity shows this list. The first card is the one in use.
static void saveList(const std::vector<GpuDeviceInfo>& list) {
    std::string s = std::string("version\t") + kVersion + "\n";
    for (size_t i = 0; i < list.size(); i++) {
        const GpuDeviceInfo& d = list[i];
        s += "gpu\t" + d.id + "\t" + (d.usable ? "1" : "0") + "\t" + (i == 0 && d.usable ? "1" : "0") + "\t" + std::to_string(d.memory >> 20) + "\t" + std::to_string((long long)d.speed) + "\t" + d.name + "\t" + d.why + "\n";
    }
    writeText(L"gpus.txt", s);
}

void chooseDevice(std::vector<GpuDeviceInfo>& list, double (*test)(const GpuDeviceInfo&)) {
    static bool done;
    if (done) {
        return;
    }
    done = true;
    for (const std::string& line : split(readText(L"speed.txt"), '\n')) {
        std::vector<std::string> v = split(line, ' ');
        for (GpuDeviceInfo& d : list) {
            if (v.size() == 3 && v[0] == d.id && v[1] == std::to_string(d.driver)) {
                d.speed = atof(v[2].c_str());
            }
        }
    }
    auto first = [&](auto wanted) {
        auto it = std::find_if(list.begin(), list.end(), [&](const GpuDeviceInfo& d) { return d.usable && wanted(d); });
        if (it == list.end()) {
            return false;
        }
        std::rotate(list.begin(), it, it + 1);
        return true;
    };
    char want[128] = {};
    DWORD wn = GetEnvironmentVariableA("BAKERYVK_DEVICE", want, sizeof(want));
    bool chosen = wn && wn < sizeof(want) && first([&](const GpuDeviceInfo& d) { return strstr(d.name.c_str(), want) != nullptr; });
    if (!chosen && !settings().gpu.empty()) {
        chosen = first([&](const GpuDeviceInfo& d) { return d.id == settings().gpu; });
        if (!chosen) {
            errorf("the chosen card \"%s\" is not there or cannot be used, so the card is chosen automatically", settings().gpuName.c_str());
        }
    }
    // A software device only counts if there is nothing else.
    auto counts = [](const GpuDeviceInfo& d) { return d.usable && d.type != VK_PHYSICAL_DEVICE_TYPE_CPU; };
    char b[4];
    bool all = GetEnvironmentVariableA("BAKERYVK_TESTCARDS", b, sizeof(b));     // from the button in the window
    if (all || (!chosen && std::count_if(list.begin(), list.end(), counts) > 1)) {
        for (GpuDeviceInfo& d : list) {
            if (!counts(d) || d.speed) {
                continue;
            }
            // Saved as failed before the test starts: if the driver crashes, the next start does not try it again.
            d.speed = -1;
            saveSpeeds(list);
            try {
                d.speed = std::max(1.0, test(d));
                logf("speed test: \"%s\" traces %.1f million rays per second", d.name.c_str(), d.speed / 1e6);
            } catch (std::exception& e) {
                errorf("the speed test on \"%s\" failed: %s", d.name.c_str(), e.what());
            }
            saveSpeeds(list);
        }
    }
    if (!chosen) {
        std::stable_sort(list.begin(), list.end(), [&](const GpuDeviceInfo& a, const GpuDeviceInfo& b) {
            return (counts(a) ? a.speed : -2) > (counts(b) ? b.speed : -2);
        });
    }
    if (!list.empty() && list[0].usable) {
        snprintf(gCard, sizeof(gCard), "\"%s\"", list[0].name.c_str());
    }
    saveList(list);
}

// Goes through the empty constructor, so that the destructor also runs when an error ends this one early.
Gpu::Gpu(const GpuDeviceInfo& d, bool wantLowPriority) : Gpu() {
    info = d;
    uint32_t qn = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(d.phys, &qn, nullptr);
    std::vector<VkQueueFamilyProperties> q(qn);
    vkGetPhysicalDeviceQueueFamilyProperties(d.phys, &qn, q.data());
    // A compute-only queue keeps the desktop responsive and is not subject to the graphics queue's scheduling.
    int fam = -1;
    for (uint32_t i = 0; i < qn; i++) {
        if ((q[i].queueFlags & VK_QUEUE_COMPUTE_BIT) && (fam < 0 || !(q[i].queueFlags & VK_QUEUE_GRAPHICS_BIT))) {
            fam = (int)i;
            if (!(q[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)) {
                break;
            }
        }
    }
    if (fam < 0) {
        throw std::runtime_error("no compute queue");
    }
    float prio = 0.5f;
    VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qi.queueFamilyIndex = fam;
    qi.queueCount = 1;
    qi.pQueuePriorities = &prio;
    FeatureChain f;
#define X(n) f.n = VK_TRUE;
    NEEDED(X)
#undef X
    std::vector<const char*> ext = {"VK_KHR_ray_query", "VK_KHR_acceleration_structure", "VK_KHR_deferred_host_operations"};
    uint32_t en = 0;
    vkEnumerateDeviceExtensionProperties(d.phys, nullptr, &en, nullptr);
    std::vector<VkExtensionProperties> ex(en);
    vkEnumerateDeviceExtensionProperties(d.phys, nullptr, &en, ex.data());
    ex.resize(en);
    for (auto& e : ex) {
        if (!strcmp(e.extensionName, "VK_EXT_memory_budget")) {
            memoryBudget = true;
            ext.push_back("VK_EXT_memory_budget");
        }
        if (wantLowPriority && !strcmp(e.extensionName, "VK_EXT_global_priority")) {
            lowPriority = true;
        }
    }
    VkDeviceCreateInfo ci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    ci.pNext = &f.f2;
    ci.queueCreateInfoCount = 1;
    ci.pQueueCreateInfos = &qi;
    ci.enabledExtensionCount = (uint32_t)ext.size();
    ci.ppEnabledExtensionNames = ext.data();
    if (lowPriority) {
        // let the desktop go first; not every driver allows this, and baking works without it
        VkDeviceQueueGlobalPriorityCreateInfoKHR gp{VK_STRUCTURE_TYPE_DEVICE_QUEUE_GLOBAL_PRIORITY_CREATE_INFO_KHR};
        gp.globalPriority = VK_QUEUE_GLOBAL_PRIORITY_LOW_KHR;
        std::vector<const char*> more = ext;
        more.push_back("VK_EXT_global_priority");
        ci.enabledExtensionCount = (uint32_t)more.size();
        ci.ppEnabledExtensionNames = more.data();
        qi.pNext = &gp;
        VkDevice h = VK_NULL_HANDLE;
        lowPriority = vkCreateDevice(d.phys, &ci, nullptr, &h) == VK_SUCCESS;
        if (lowPriority) {
            dev = h;
        }
        qi.pNext = nullptr;
        ci.enabledExtensionCount = (uint32_t)ext.size();
        ci.ppEnabledExtensionNames = ext.data();
    }
    if (!dev) {
        vkMake(vkCreateDevice, d.phys, ci, dev, "vkCreateDevice");
    }
#define X(n) n = (PFN_##n)vkGetDeviceProcAddr(dev, #n); if (!n) { throw std::runtime_error("missing Vulkan function " #n); }
    VK_FUNCS(X)
#undef X
    loaded = true;
    vkGetDeviceQueue(dev, fam, 0, &queue);
    vkGetPhysicalDeviceMemoryProperties(d.phys, &memProps);
    VkPhysicalDeviceVulkan12Properties p12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES};
    VkPhysicalDeviceAccelerationStructurePropertiesKHR ap{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR};
    ap.pNext = &p12;
    VkPhysicalDeviceMaintenance3Properties p3{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_3_PROPERTIES};
    p12.pNext = &p3;
    VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    p2.pNext = &ap;
    vkGetPhysicalDeviceProperties2(d.phys, &p2);
    maxAllocation = p3.maxMemoryAllocationSize;
    maxImage2D = p2.properties.limits.maxImageDimension2D;
    maxImageCube = p2.properties.limits.maxImageDimensionCube;
    scratchAlign = std::max(1u, ap.minAccelerationStructureScratchOffsetAlignment);
    floatControls = p12.shaderSignedZeroInfNanPreserveFloat32;
    VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pi.queueFamilyIndex = fam;
    vkMake(vkCreateCommandPool, dev, pi, pool, "vkCreateCommandPool");
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ai.commandPool = pool;
    ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ai.commandBufferCount = kSlots;
    VkCommandBuffer cmds[kSlots];
    vkCheck(vkAllocateCommandBuffers(dev, &ai, cmds), "vkAllocateCommandBuffers");
    VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    for (int i = 0; i < kSlots; i++) {
        slots[i].cmd = cmds[i];
        vkMake(vkCreateFence, dev, fi, slots[i].fence, "vkCreateFence");
    }
    pcacheKey = hash64(p2.properties.pipelineCacheUUID, VK_UUID_SIZE, hash64(&p2.properties.driverVersion, 4));
    std::vector<char> blob = readCache(L"pipelines2.bin", pcacheKey);
    VkPipelineCacheCreateInfo pc{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    pc.initialDataSize = blob.size();
    pc.pInitialData = blob.data();
    if (vkCreatePipelineCache(dev, &pc, nullptr, &pcache) != VK_SUCCESS) {
        pcache = VK_NULL_HANDLE;
        pc.initialDataSize = 0;
        vkMake(vkCreatePipelineCache, dev, pc, pcache, "vkCreatePipelineCache");
    }
    const VkDeviceSize kStage = 32 << 20;
    upBuf = createBuffer(kStage, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, Upload);
    downBuf = createBuffer(kStage, VK_BUFFER_USAGE_TRANSFER_DST_BIT, Readback);
}

void Gpu::savePipelineCache() {
    if (!pcacheDirty) {
        return;
    }
    pcacheDirty = false;
    size_t n = 0;
    if (vkGetPipelineCacheData(dev, pcache, &n, nullptr) != VK_SUCCESS || !n) {
        return;
    }
    try {
        std::vector<char> b(n);
        if (vkGetPipelineCacheData(dev, pcache, &n, b.data()) == VK_SUCCESS) {
            writeCache(L"pipelines2.bin", pcacheKey, b.data(), n);
        }
    } catch (std::exception&) {
        // only a cache; this runs while the context is being closed, where an exception would end the program
    }
}

Gpu::~Gpu() {
    if (!dev) {
        return;
    }
    if (!loaded) {
        auto f = (PFN_vkDestroyDevice)vkGetDeviceProcAddr(dev, "vkDestroyDevice");
        if (f) {
            f(dev, nullptr);
        }
        return;
    }
    vkDeviceWaitIdle(dev);
    destroy(upBuf);
    destroy(downBuf);
    vkDestroyPipelineCache(dev, pcache, nullptr);
    for (Slot& s : slots) {
        vkDestroyFence(dev, s.fence, nullptr);
    }
    vkDestroyCommandPool(dev, pool, nullptr);
    for (auto& kv : blocks) {
        for (auto& b : kv.second) {
            vkFreeMemory(dev, b->mem, nullptr);
        }
    }
    vkDestroyDevice(dev, nullptr);
}

uint32_t Gpu::memType(uint32_t bits, VkMemoryPropertyFlags want, VkMemoryPropertyFlags prefer) {
    for (int pass = 0; pass < 2; pass++) {
        VkMemoryPropertyFlags w = pass == 0 ? want | prefer : want;
        for (uint32_t i = 0; i < memProps.memoryTypeCount; i++) {
            VkMemoryPropertyFlags f = memProps.memoryTypes[i].propertyFlags;
            // AMD exposes "device coherent" debugging types that must not be used without their feature
            if (f & (VK_MEMORY_PROPERTY_DEVICE_COHERENT_BIT_AMD | VK_MEMORY_PROPERTY_PROTECTED_BIT)) {
                continue;
            }
            if ((bits & (1u << i)) && (f & w) == w) {
                return i;
            }
        }
    }
    throw std::runtime_error("no suitable memory type");
}

void Gpu::allocateMemory(const VkMemoryAllocateInfo& info, VkDeviceMemory& mem) {
    VkDeviceMemory m = VK_NULL_HANDLE;
    VkResult r = vkAllocateMemory(dev, &info, nullptr, &m);
    if (r != VK_SUCCESS) {
        char b[256];
        snprintf(b, sizeof(b), "out of GPU memory: a block of %llu MB was refused (Vulkan error %d). Baking uses %llu MB now, %llu MB are free, one block can have %llu MB",
                 (unsigned long long)(info.allocationSize >> 20), (int)r, (unsigned long long)(used >> 20), (unsigned long long)(availableMemory() >> 20), (unsigned long long)(maxAllocation >> 20));
        throw GpuError(b, r);
    }
    if (memProps.memoryTypes[info.memoryTypeIndex].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) {
        used += info.allocationSize;
    }
    mem = m;
}

Allocation Gpu::alloc(const VkMemoryRequirements& r, uint32_t type, bool image) {
    const VkDeviceSize kBlock = 64 << 20;
    VkMemoryAllocateFlagsInfo fl{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO};
    fl.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.pNext = &fl;
    ai.memoryTypeIndex = type;
    Allocation a;
    a.size = r.size;
    a.video = memProps.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    bool mappable = memProps.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
    if (r.size > kBlock / 4 || mappable) {
        ai.allocationSize = r.size;
        allocateMemory(ai, a.mem);
        return a;
    }
    auto& list = blocks[type * 2 + (image ? 1 : 0)];
    for (int attempt = 0; attempt < 2; attempt++) {
        for (auto& b : list) {
            for (auto it = b->freeRanges.begin(); it != b->freeRanges.end(); ++it) {
                VkDeviceSize s = it->first, e = s + it->second;
                VkDeviceSize o = (s + r.alignment - 1) / r.alignment * r.alignment;
                if (o + r.size > e) {
                    continue;
                }
                if (e > o + r.size) {
                    b->freeRanges[o + r.size] = e - o - r.size;     // first, because this can run out of memory
                }
                if (o > s) {
                    it->second = o - s;
                } else {
                    b->freeRanges.erase(it);
                }
                a.mem = b->mem;
                a.offset = o;
                a.block = b.get();
                return a;
            }
        }
        // the list owns the block before it gets GPU memory, so that nothing is lost on an error
        list.push_back(std::unique_ptr<MemBlock>(new MemBlock));
        try {
            MemBlock& nb = *list.back();
            nb.size = kBlock;
            nb.freeRanges[0] = kBlock;
            ai.allocationSize = kBlock;
            allocateMemory(ai, nb.mem);
        } catch (...) {
            list.pop_back();
            throw;
        }
    }
    throw std::runtime_error("allocator");
}

void Gpu::release(Allocation& a) {
    if (!a.mem) {
        return;
    }
    if (!a.block) {
        vkFreeMemory(dev, a.mem, nullptr);
        used -= a.video ? a.size : 0;
    } else {
        auto& f = a.block->freeRanges;
        std::map<VkDeviceSize, VkDeviceSize>::iterator it;
        try {
            it = f.emplace(a.offset, a.size).first;
        } catch (std::bad_alloc&) {
            a = Allocation();       // this also runs in destructors; the space is freed with the whole block
            return;
        }
        auto nx = std::next(it);
        if (nx != f.end() && it->first + it->second == nx->first) {
            it->second += nx->second;
            f.erase(nx);
        }
        if (it != f.begin()) {
            auto pv = std::prev(it);
            if (pv->first + pv->second == it->first) {
                pv->second += it->second;
                f.erase(it);
            }
        }
    }
    a = Allocation();
}

GpuBuffer Gpu::createBuffer(VkDeviceSize size, VkBufferUsageFlags usage, Kind kind) {
    GpuBuffer b;
    b.size = std::max<VkDeviceSize>(size, 16);
    VkBufferCreateInfo ci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    ci.size = b.size;
    ci.usage = usage | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    vkMake(vkCreateBuffer, dev, ci, b.buf, "vkCreateBuffer");
    // dedicated allocations for host visible memory keep mapping trivial
    try {
        VkMemoryRequirements r;
        vkGetBufferMemoryRequirements(dev, b.buf, &r);
        uint32_t t = kind == Local ? memType(r.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0)
                     : kind == Upload ? memType(r.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0)
                     : memType(r.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
        b.mem = alloc(r, t, false);
        vkCheck(vkBindBufferMemory(dev, b.buf, b.mem.mem, b.mem.offset), "vkBindBufferMemory");
        if (kind != Local) {
            vkCheck(vkMapMemory(dev, b.mem.mem, b.mem.offset, VK_WHOLE_SIZE, 0, &b.mapped), "vkMapMemory");
        }
    } catch (...) {
        destroy(b);
        throw;
    }
    VkBufferDeviceAddressInfo ai{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
    ai.buffer = b.buf;
    b.addr = vkGetBufferDeviceAddress(dev, &ai);
    return b;
}

void Gpu::destroy(GpuBuffer& b) {
    if (b.buf) {
        pending.erase(std::remove_if(pending.begin(), pending.end(), [&](const Pending& p) { return p.buf == b.buf; }), pending.end());
        vkDestroyBuffer(dev, b.buf, nullptr);
        release(b.mem);
    }
    b = GpuBuffer();
}

VkCommandBuffer Gpu::begin() {
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (slots[current].busy) {
        wait(current);
    }
    VkCommandBuffer cmd = slots[current].cmd;
    vkCheck(vkResetCommandBuffer(cmd, 0), "vkResetCommandBuffer");
    vkCheck(vkBeginCommandBuffer(cmd, &bi), "vkBeginCommandBuffer");
    if (!pending.empty()) {
        for (const Pending& p : pending) {
            vkCmdUpdateBuffer(cmd, p.buf, 0, p.data.size() * 4, p.data.data());
        }
        VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        mb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    }
    return cmd;
}

void Gpu::update(const GpuBuffer& dst, const std::vector<uint32_t>& data) {
    pending.erase(std::remove_if(pending.begin(), pending.end(), [&](const Pending& p) { return p.buf == dst.buf; }), pending.end());
    if (data.size() * 4 > 65536) {
        upload(dst, data.data(), data.size() * 4);      // the limit of vkCmdUpdateBuffer
    } else if (!data.empty()) {
        pending.push_back({dst.buf, data});
    }
}

double nowMs() {
    LARGE_INTEGER f, t;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return 1000.0 * (double)t.QuadPart / (double)f.QuadPart;
}

void Gpu::send() {
    Slot& s = slots[current];
    // one full barrier at the end covers the order of submissions and what the CPU reads later
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(s.cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    vkCheck(vkEndCommandBuffer(s.cmd), "vkEndCommandBuffer");
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &s.cmd;
    vkCheck(vkResetFences(dev, 1, &s.fence), "vkResetFences");
    s.t0 = nowMs();
    vkCheck(vkQueueSubmit(queue, 1, &si, s.fence), "submitting GPU work");
    s.busy = true;
    pending.clear();
    submissions++;
    current = (current + 1) % kSlots;
}

double Gpu::wait(int slot) {
    Slot& s = slots[slot];
    if (!s.busy) {
        return 0;
    }
    s.busy = false;
    vkCheck(vkWaitForFences(dev, 1, &s.fence, VK_TRUE, UINT64_MAX), "waiting for the GPU");
    double now = nowMs(), ms = now - std::max(s.t0, lastDone);      // it starts after the one before it
    lastDone = now;
    gpuMs += ms;
    longestMs = std::max(longestMs, ms);
    return ms;
}

void Gpu::waitAll() {
    for (int i = 0; i < kSlots; i++) {
        wait((current + i) % kSlots);       // oldest first
    }
}

void Gpu::submit() {
    send();
    waitAll();
}

const Priority& bakeryPriority() {
    static const Priority levels[] = {{"very low", true, 8, 1}, {"low", true, 16, 1}, {"high", false, 40, 2}, {"very high", false, 120, 3}};
    char b[8];
    DWORD n = GetEnvironmentVariableA("BAKERYVK_PRIORITY", b, sizeof(b));       // 0 to 3, for tests
    if (n == 1 && b[0] >= '0' && b[0] <= '3') {
        return levels[b[0] - '0'];
    }
    // Bakery turns its setting into a tile size, the first number in settings.bin in the scene folder. The folder
    // is the lightmapper's second argument. The limits are the ones that Bakery's own window uses.
    int32_t tile = 0;
    int argc = 0;
    if (wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc)) {
        if (argc > 2) {
            try {
                if (FILE* f = _wfopen((std::wstring(argv[2]) + L"\\settings.bin").c_str(), L"rb")) {
                    if (fread(&tile, 4, 1, f) != 1) {
                        tile = 0;
                    }
                    fclose(f);
                }
            } catch (std::exception&) {
            }
        }
        LocalFree(argv);
    }
    return levels[tile > 512 ? 3 : tile > 256 ? 2 : tile > 64 || tile <= 0 ? 1 : 0];
}

void Gpu::upload(const GpuBuffer& dst, const void* src, VkDeviceSize size, VkDeviceSize offset) {
    for (VkDeviceSize o = 0; o < size; o += upBuf.size) {
        VkBufferCopy c{0, offset + o, std::min(upBuf.size, size - o)};
        memcpy(upBuf.mapped, (const char*)src + o, c.size);
        vkCmdCopyBuffer(begin(), upBuf.buf, dst.buf, 1, &c);
        submit();
    }
}

void Gpu::download(const GpuBuffer& src, void* dst, VkDeviceSize size, VkDeviceSize offset) {
    for (VkDeviceSize o = 0; o < size; o += downBuf.size) {
        VkBufferCopy c{offset + o, 0, std::min(downBuf.size, size - o)};
        vkCmdCopyBuffer(begin(), src.buf, downBuf.buf, 1, &c);
        submit();
        memcpy((char*)dst + o, downBuf.mapped, c.size);
    }
}

void Gpu::copy(const GpuBuffer& src, const GpuBuffer& dst, VkDeviceSize size) {
    const VkDeviceSize kPiece = 64 << 20;       // a few ms, so that other programs get their turn
    for (VkDeviceSize o = 0; o < size; o += kPiece) {
        VkBufferCopy c{o, o, std::min(kPiece, size - o)};
        vkCmdCopyBuffer(begin(), src.buf, dst.buf, 1, &c);
        submit();
    }
}

uint64_t Gpu::availableMemory() {
    uint64_t best = info.memory;
    if (memoryBudget) {
        VkPhysicalDeviceMemoryBudgetPropertiesEXT bp{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
        VkPhysicalDeviceMemoryProperties2 mp{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2};
        mp.pNext = &bp;
        vkGetPhysicalDeviceMemoryProperties2(info.phys, &mp);
        best = 0;
        for (uint32_t i = 0; i < mp.memoryProperties.memoryHeapCount; i++) {
            if (mp.memoryProperties.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) {
                best = std::max<uint64_t>(best, bp.heapBudget[i] > bp.heapUsage[i] ? bp.heapBudget[i] - bp.heapUsage[i] : 0);
            }
        }
    }
    return best;
}
