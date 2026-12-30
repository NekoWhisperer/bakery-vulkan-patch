// Lets Bakery's OpenImageDenoise and OpenImageDenoise2 denoisers run without CUDA. The same DLL replaces OIDN2.dll and
// cudart64_91.dll, and nvcuda.dll of Nvidia's driver, which the denoisers of Bakery 1.98 and newer need to start:
// Bakery's "CUDA memory" is ordinary memory here, and images are copied to and from the GPU around each run.
// The work itself is done by an official Open Image Denoise build in a folder next to this DLL.
#include <windows.h>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <type_traits>
#include <vector>

#define API extern "C" __declspec(dllexport)
typedef void* Handle;

namespace {
enum { TypeCpu = 1, TypeSycl = 2, TypeCuda = 3, TypeHip = 4 };

struct Library {
    int (*numDevices)();
    int (*deviceInt)(int, const char*);
    bool (*deviceBool)(int, const char*);
    const void* (*deviceData)(int, const char*, size_t*);
    const char* (*deviceString)(int, const char*);
    Handle (*newDevice)(int);
    void (*commitDevice)(Handle);
    int (*getError)(Handle, const char**);
    void (*releaseDevice)(Handle);
    Handle (*newBuffer)(Handle, size_t);
    void (*readBuffer)(Handle, size_t, size_t, void*);
    void (*writeBuffer)(Handle, size_t, size_t, const void*);
    void (*releaseBuffer)(Handle);
    Handle (*newFilter)(Handle, const char*);
    void (*setImage)(Handle, const char*, Handle, int, size_t, size_t, size_t, size_t, size_t);
    void (*setBool)(Handle, const char*, bool);
    void (*commitFilter)(Handle);
    void (*execute)(Handle);
    void (*releaseFilter)(Handle);
} oidn;

struct Image {
    char* host = nullptr;
    int format = 0;
    size_t width = 0, height = 0, pixel = 0, row = 0, bytes = 0;
    Handle buffer = nullptr;
};

struct Filter {
    std::string type;
    std::map<std::string, Image> images;
    std::map<std::string, bool> bools;
    Handle handle = nullptr;
    bool changed = true;
};

HMODULE self;
Handle device;
bool onCpu;
std::string failure;
std::string usedOn, whyCpu;            // for "Test the denoisers"
const char* runtime = "not found";     // the file of AMD's driver

std::wstring ownFolder() {
    std::wstring path(32768, 0);
    path.resize(GetModuleFileNameW(self, &path[0], (DWORD)path.size()));
    return path.substr(0, path.find_last_of(L'\\') + 1);
}

// The log, the settings and the choice of the card belong to optix.6.0.0.dll of BakeryVulkan. Bakery's denoiser loads it
// up to version 1.97 only.
FARPROC shared(const char* name) {
    static HMODULE m = GetModuleHandleW(L"optix.6.0.0.dll");
    static bool tried;
    if (!m && !tried) {
        tried = true;
        m = LoadLibraryExW((ownFolder() + L"optix.6.0.0.dll").c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    }
    return m ? GetProcAddress(m, name) : nullptr;
}

void note(bool isError, const char* fmt, ...) {
    char b[1024];
    va_list va;
    va_start(va, fmt);
    vsnprintf(b, sizeof(b), fmt, va);
    va_end(va);
    if (auto log = (void (*)(const char*, int))(void*)shared("bakeryvkLog")) {
        log(b, isError);
    }
}

void because(const std::string& reason) {
    whyCpu += (whyCpu.empty() ? "" : "; ") + reason;
}

// "Test the denoisers" in the settings window names a file here, and shows the line that is written to it.
void report() {
    static bool done;
    wchar_t path[1024];
    DWORD n = GetEnvironmentVariableW(L"BAKERYVK_DENOISER_REPORT", path, 1024);
    if (done || !n || n >= 1024) {
        return;
    }
    done = true;
    if (FILE* f = _wfopen(path, L"wb")) {
        fprintf(f, "%s%s%s", usedOn.c_str(), onCpu && !whyCpu.empty() ? ", because " : "", onCpu ? whyCpu.c_str() : "");
        fclose(f);
    }
}

double nowMs() {
    LARGE_INTEGER f, t;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return t.QuadPart * 1000.0 / f.QuadPart;
}

bool load() {
    static bool tried, ok;
    if (tried) {
        return ok;
    }
    tried = true;
    // AMD's driver installs one of these, depending on its age, and each build of Open Image Denoise needs its own.
    bool hip7 = LoadLibraryExW(L"amdhip64_7.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    bool hip6 = !hip7 && LoadLibraryExW(L"amdhip64_6.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    runtime = hip7 ? "amdhip64_7.dll" : hip6 ? "amdhip64_6.dll" : runtime;
    const wchar_t* folder = hip6 ? L"oidn-2.4.1" : L"oidn-2.5.1";
    std::wstring path = ownFolder() + folder + L"\\";
    // With our nvcuda.dll in the process, its CUDA part would get ours instead of the one from Nvidia's driver.
    if (GetModuleHandleW(L"nvcuda.dll") && GetProcAddress(GetModuleHandleW(L"nvcuda.dll"), "bakeryvkMarker")) {
        HMODULE crt = GetModuleHandleW(L"ucrtbase.dll");
        auto put = crt ? (int (*)(const char*, const char*))(void*)GetProcAddress(crt, "_putenv_s") : nullptr;
        if (put) {
            put("OIDN_DEVICE_CUDA", "0");
        }
    }
    // Open Image Denoise's CPU part finds this one only if it is loaded already: Windows looks for it next to the .exe.
    LoadLibraryExW((path + L"tbb12.dll").c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    path += L"OpenImageDenoise.dll";
    HMODULE m = LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!m) {
        failure = "cannot load OpenImageDenoise.dll, error " + std::to_string(GetLastError());
        // not the full path, because that can contain the user's name
        note(true, "Denoiser: %s (Assets/Editor/x64/Bakery/%ls/OpenImageDenoise.dll)", failure.c_str(), folder);
        return false;
    }
    ok = true;
    auto get = [&](auto& f, const char* name) {
        f = (std::remove_reference_t<decltype(f)>)(void*)GetProcAddress(m, name);
        ok = ok && f;
    };
    get(oidn.numDevices, "oidnGetNumPhysicalDevices");
    get(oidn.deviceInt, "oidnGetPhysicalDeviceInt");
    get(oidn.deviceBool, "oidnGetPhysicalDeviceBool");
    get(oidn.deviceData, "oidnGetPhysicalDeviceData");
    get(oidn.deviceString, "oidnGetPhysicalDeviceString");
    get(oidn.newDevice, "oidnNewDeviceByID");
    get(oidn.commitDevice, "oidnCommitDevice");
    get(oidn.getError, "oidnGetDeviceError");
    get(oidn.releaseDevice, "oidnReleaseDevice");
    get(oidn.newBuffer, "oidnNewBuffer");
    get(oidn.readBuffer, "oidnReadBuffer");
    get(oidn.writeBuffer, "oidnWriteBuffer");
    get(oidn.releaseBuffer, "oidnReleaseBuffer");
    get(oidn.newFilter, "oidnNewFilter");
    get(oidn.setImage, "oidnSetFilterImage");
    get(oidn.setBool, "oidnSetFilterBool");
    get(oidn.commitFilter, "oidnCommitFilter");
    get(oidn.execute, "oidnExecuteFilter");
    get(oidn.releaseFilter, "oidnReleaseFilter");
    if (!ok) {
        failure = "OpenImageDenoise.dll is not the expected version";
    }
    note(false, "Denoiser: %ls, AMD runtime: %s", folder, runtime);
    return ok;
}

struct Card {
    uint8_t uuid[16] = {}, luid[8] = {};
    char name[256] = {};
    int known = 0, cpu = 0;
};

// How sure it is that this is the card that also bakes
int match(int id, const Card& card) {
    auto same = [&](const char* flag, const char* data, const uint8_t* want, size_t size) {
        size_t n = 0;
        const void* p = oidn.deviceBool(id, flag) ? oidn.deviceData(id, data, &n) : nullptr;
        return p && n == size && !memcmp(p, want, size);
    };
    if (!card.known) {
        return 0;
    }
    if (same("uuidSupported", "uuid", card.uuid, 16) || (card.known == 2 && same("luidSupported", "luid", card.luid, 8))) {
        return 2;
    }
    const char* name = oidn.deviceString(id, "name");
    return name && !strcmp(name, card.name) ? 1 : 0;
}

// The card that also bakes comes first, then the others as Open Image Denoise lists them, from fastest to slowest.
bool openDevice(bool cpu, const Card& card) {
    std::vector<int> order;
    int n = oidn.numDevices();
    for (int m = 2; m >= 0; m--) {
        for (int i = 0; i < n; i++) {
            if (match(i, card) == m) {
                order.push_back(i);
            }
        }
    }
    for (int i : order) {
        int type = oidn.deviceInt(i, "type");
        if ((type == TypeCpu) != cpu) {
            continue;
        }
        const char* name = oidn.deviceString(i, "name");
        std::string label = name ? name : "?";
        const char* message = nullptr;
        Handle d = oidn.newDevice(i);
        if (d) {
            oidn.commitDevice(d);
        }
        if (d && !oidn.getError(d, &message)) {
            device = d;
            onCpu = cpu;
            usedOn = cpu ? "the CPU" : "the graphics card (" + label + ")";
            note(false, "Denoiser: runs on %s \"%s\"", cpu ? "the CPU" : type == TypeHip ? "AMD GPU" : type == TypeCuda ? "Nvidia GPU" : "GPU", label.c_str());
            return true;
        }
        if (!d) {
            oidn.getError(nullptr, &message);
        }
        failure = message ? message : "unknown error";
        note(true, "Denoiser: \"%s\" cannot be used: %s", label.c_str(), failure.c_str());
        if (!cpu) {
            because(label + " cannot be used: " + failure);
        }
        if (d) {
            oidn.releaseDevice(d);
        }
    }
    return false;
}

void close(Filter& f) {
    for (auto& i : f.images) {
        if (i.second.buffer) {
            oidn.releaseBuffer(i.second.buffer);
            i.second.buffer = nullptr;
        }
    }
    if (f.handle) {
        oidn.releaseFilter(f.handle);
        f.handle = nullptr;
    }
    f.changed = true;
}

bool run(Filter& f) {
    if (!f.handle) {
        f.handle = oidn.newFilter(device, f.type.c_str());
    }
    for (auto& i : f.images) {
        Image& m = i.second;
        if (!m.buffer) {
            m.buffer = oidn.newBuffer(device, m.bytes);
        }
        if (!f.handle || !m.buffer) {
            break;
        }
        if (f.changed) {
            oidn.setImage(f.handle, i.first.c_str(), m.buffer, m.format, m.width, m.height, 0, m.pixel, m.row);
        }
        if (i.first != "output") {
            oidn.writeBuffer(m.buffer, 0, m.bytes, m.host);
        }
    }
    const char* message = nullptr;
    int e = oidn.getError(device, &message);
    if (!e && f.handle) {
        if (f.changed) {
            for (auto& b : f.bools) {
                oidn.setBool(f.handle, b.first.c_str(), b.second);
            }
            oidn.commitFilter(f.handle);
            f.changed = false;
        }
        oidn.execute(f.handle);
        e = oidn.getError(device, &message);
    }
    // The result reaches Bakery's memory only after a run without errors.
    auto out = f.images.find("output");
    if (!e && out != f.images.end() && out->second.buffer) {
        oidn.readBuffer(out->second.buffer, 0, out->second.bytes, out->second.host);
        e = oidn.getError(device, &message);
    }
    if (e || !f.handle) {
        failure = message ? message : "unknown error";
        return false;
    }
    return true;
}
}

BOOL WINAPI DllMain(HINSTANCE h, DWORD why, void*) {
    if (why == DLL_PROCESS_ATTACH) {
        self = h;
    }
    return TRUE;
}

// ---- the part of Open Image Denoise that Bakery uses. Bakery always asks for CUDA; the best device is used instead.
API Handle oidnNewDevice(int) {
    if (device) {
        return device;
    }
    Card card;
    if (auto get = (int (*)(uint8_t*, uint8_t*, char*, size_t, int*))(void*)shared("bakeryvkCard")) {
        card.known = get(card.uuid, card.luid, card.name, sizeof(card.name), &card.cpu);
    }
    char want[8] = {};
    GetEnvironmentVariableA("BAKERYVK_DENOISER", want, sizeof(want));
    bool cpu = card.cpu || !_stricmp(want, "cpu");
    if (cpu) {
        because("the setting \"OpenImageDenoise2 runs on\" is \"CPU only\"");
    }
    if (load() && (cpu || !openDevice(false, card))) {
        if (!cpu) {
            if (whyCpu.empty()) {
                because(strcmp(runtime, "not found") ? std::string(runtime) + " of AMD's driver found no card that Open Image Denoise supports"
                                                     : "neither amdhip64_7.dll nor amdhip64_6.dll of AMD's driver was found");
            }
            note(true, "Denoiser: found no GPU that it can use, so it runs on the CPU (AMD runtime: %s)", runtime);
        }
        openDevice(true, card);
    }
    if (!device) {
        failure = failure.empty() ? "no usable device" : failure;
        note(true, "Denoiser: %s", failure.c_str());
    }
    if (device) {
        failure.clear();
    }
    return device;
}

API void oidnCommitDevice(Handle) {
}

API int oidnGetDeviceError(Handle, const char** message) {
    if (message) {
        *message = failure.empty() ? nullptr : failure.c_str();
    }
    if (device && failure.empty()) {
        return 0;
    }
    static std::string shown;
    shown = failure.empty() ? "no device" : failure;
    if (message) {
        *message = shown.c_str();
    }
    if (device) {
        failure.clear();
    }
    return 1;
}

API Filter* oidnNewFilter(Handle d, const char* type) {
    if (!d || !type) {
        return nullptr;
    }
    Filter* f = new Filter;
    f->type = type;
    return f;
}

API void oidnSetSharedFilterImage(Filter* f, const char* name, void* p, int format, size_t w, size_t h, size_t offset, size_t pixel, size_t row) {
    if (!f || !name) {
        return;
    }
    if (!p || format < 1 || format > 4) {       // FLOAT to FLOAT4
        failure = "unexpected image from Bakery";
        return;
    }
    Image& i = f->images[name];
    Image n = i;
    n.host = (char*)p + offset;
    n.format = format;
    n.width = w;
    n.height = h;
    n.pixel = pixel ? pixel : (size_t)format * 4;
    n.row = row ? row : n.pixel * w;
    n.bytes = n.row * h;
    if (n.bytes != i.bytes && i.buffer) {
        oidn.releaseBuffer(i.buffer);
        n.buffer = nullptr;
    }
    f->changed = f->changed || !n.buffer || n.format != i.format || i.width != w || i.height != h || i.pixel != n.pixel || i.row != n.row;
    i = n;
}

API void oidnSetFilterBool(Filter* f, const char* name, bool v) {
    if (f && name) {
        auto b = f->bools.find(name);
        if (b == f->bools.end() || b->second != v) {
            f->bools[name] = v;
            f->changed = true;
        }
    }
}

API void oidnCommitFilter(Filter*) {
}

API void oidnExecuteFilter(Filter* f) {
    if (!f || !device || !failure.empty()) {
        return;
    }
    double t = nowMs();
    bool ok = run(*f);
    if (!ok && !onCpu) {
        note(true, "Denoiser: the GPU failed (%s), continuing on the CPU", failure.c_str());
        because("the graphics card failed: " + failure);
        close(*f);
        // The failed device stays open: closing it could wait for work that never ends.
        if (openDevice(true, Card())) {
            failure.clear();
            ok = run(*f);
        }
    }
    static unsigned pieces;
    static double total;
    pieces++;
    total += nowMs() - t;
    if (ok && !(pieces & (pieces - 1))) {       // 1, 2, 4, 8... keeps the log short
        const Image& m = f->images["output"];
        note(false, "Denoiser: %u of %zux%zu done, %.0f ms", pieces, m.width, m.height, total);
    }
    if (ok) {
        report();
    } else {
        note(true, "Denoiser: failed: %s", failure.c_str());
    }
}

// ---- the part of the CUDA runtime that Bakery uses
enum { ErrorMemory = 2, ErrorNoDevice = 100, ErrorUnsupported = 801 };

// The denoisers get one device, which is ordinary memory. Bakery's OptiX 9 lightmapper gets none: it needs Nvidia's
// driver, and says in its own words that it found no card. Bakery then uses the one for OptiX 6, which runs on Vulkan.
static bool isDenoiser() {
    static const bool yes = [] {
        wchar_t path[32768];
        DWORD n = GetModuleFileNameW(nullptr, path, 32768);
        std::wstring name(path, n < 32768 ? n : 0);
        name = name.substr(name.find_last_of(L'\\') + 1);
        return !_wcsnicmp(name.c_str(), L"denoiser", 8);
    }();
    return yes;
}

API int cudaMalloc(void** p, size_t n) {
    // Bakery starts its programs for blocks of 16x16 pixels, so they can go past the end by up to 15 rows.
    *p = malloc(n + 15 * 8192 * 16);
    return *p ? 0 : ErrorMemory;
}

API int cudaFree(void* p) {
    free(p);
    return 0;
}

API int cudaMemcpy(void* d, const void* s, size_t n, int) {
    memcpy(d, s, n);
    return 0;
}

API const char* cudaGetErrorString(int e) {
    return e == ErrorMemory ? "out of memory" : e == ErrorNoDevice ? "BakeryVulkan replaces CUDA, no Nvidia card is used" : e ? "not supported by BakeryVulkan" : "no error";
}

API int cudaGetDeviceCount(int* n) {
    *n = isDenoiser();
    return *n ? 0 : ErrorNoDevice;
}

API int cudaSetDevice(int) {
    return isDenoiser() ? 0 : ErrorNoDevice;
}

// The structure of CUDA 9.1 has 632 bytes and starts with the name and the size of the memory. The rest stays 0.
API int cudaGetDeviceProperties(void* p, int) {
    memset(p, 0, 632);
    strcpy((char*)p, "BakeryVulkan");
    const uint64_t memory = 1ull << 32;
    memcpy((char*)p + 256, &memory, 8);
    return isDenoiser() ? 0 : ErrorNoDevice;
}

// Only the OptiX 9 lightmapper has these, and it stops before it calls them. But Windows does not start it without them.
#define MISSING(name) API int name() { return ErrorUnsupported; }
MISSING(cudaDriverGetVersion)
MISSING(cudaMallocArray)
MISSING(cudaMalloc3DArray)
MISSING(cudaFreeArray)
MISSING(cudaMemcpy2D)
MISSING(cudaMemcpy2DToArray)
MISSING(cudaMemcpy3D)
MISSING(cudaCreateTextureObject)
MISSING(cudaDestroyTextureObject)

struct ChannelDesc {
    int x, y, z, w, kind;
};
API ChannelDesc cudaCreateChannelDesc(int x, int y, int z, int w, int kind) {
    return {x, y, z, w, kind};
}

// ---- the part of nvcuda.dll that Bakery 1.98 and newer use. The denoisers run four small programs, which only convert
// between half floats, floats and bytes. They are done here on the CPU.
namespace {
struct Map {
    uint32_t width, unused;
    char* data;
};
// the variable "params" of the programs
struct Params {
    Map halfIn, halfOut, bytesOut, floats, denoised;
    int bytes;      // SH programs: the image is a direction map with bytes
} params;
static_assert(sizeof(Params) == 88, "layout");

float fromHalf(uint16_t h) {
    uint32_t sign = (uint32_t)(h & 0x8000) << 16, e = h >> 10 & 31, m = h & 1023, bits;
    if (e == 0) {
        float f = m / 16777216.0f;
        return sign ? -f : f;
    }
    bits = sign | (e == 31 ? 255u << 23 : (e + 112) << 23) | m << 13;
    float f;
    memcpy(&f, &bits, 4);
    return f;
}

// rounds to the nearest half float, and to the even one of two equally near
uint16_t toHalf(float f) {
    uint32_t b;
    memcpy(&b, &f, 4);
    uint32_t sign = b >> 16 & 0x8000, a = b & 0x7fffffff;
    if (a >= 0x7f800000) {
        return (uint16_t)(sign | 0x7c00 | (a > 0x7f800000 ? 0x200 : 0));
    }
    if (a >= 0x477ff000) {
        return (uint16_t)(sign | 0x7c00);
    }
    uint32_t m, shift;
    if (a >= 0x38800000) {
        m = a - 0x38000000;
        shift = 13;
    } else {
        if (a < 0x33000000) {
            return (uint16_t)sign;
        }
        m = (a & 0x7fffff) | 0x800000;
        shift = 126 - (a >> 23);
    }
    uint32_t half = 1u << (shift - 1), rest = m & ((1u << shift) - 1), r = m >> shift;
    r += rest > half || (rest == half && (r & 1));
    return (uint16_t)(sign | r);
}

uint8_t toByte(float f) {
    return f > 0 ? (uint8_t)((f < 1 ? f : 1.0f) * 255.0f) : 0;
}

template <class T> T* row(const Map& m, uint32_t y, int channels) {
    return (T*)m.data + (size_t)m.width * y * channels;
}

enum Program { Prepare = 1, PrepareSH, Finish, FinishSH };

void convert(int program, uint32_t w, uint32_t h) {
    const Params p = params;
    bool bytes = p.bytes > 0;
    if (program == PrepareSH && bytes) {
        return;     // the floats are ready
    }
    for (uint32_t y = 0; y < h; y++) {
        if (program == Prepare || program == PrepareSH) {
            const uint16_t* in = row<uint16_t>(p.halfIn, y, 4);
            float* out = row<float>(p.floats, y, 3);
            for (uint32_t x = 0; x < w; x++, in += 4, out += 3) {
                for (int c = 0; c < 3; c++) {
                    out[c] = fromHalf(in[c]);
                }
            }
            continue;
        }
        const float* in = row<float>(p.denoised, y, 3);
        if (program == FinishSH && bytes) {
            uint8_t* out = row<uint8_t>(p.bytesOut, y, 4);
            for (uint32_t x = 0; x < w; x++, in += 3, out += 4) {
                for (int c = 0; c < 3; c++) {
                    out[c] = toByte(in[c]);
                }
                out[3] = 255;
            }
            continue;
        }
        uint16_t* out = row<uint16_t>(p.halfOut, y, 4);
        for (uint32_t x = 0; x < w; x++, in += 3, out += 4) {
            for (int c = 0; c < 3; c++) {
                out[c] = toHalf(in[c]);
            }
            out[3] = 0x3c00;
        }
    }
}

// Knows the programs by a checksum of their text without white space and comments.
int findProgram(const char* text) {
    uint64_t h = 14695981039346656037ull;
    for (const char* c = text; *c; c++) {
        if (c[0] == '/' && c[1] == '/') {
            while (c[1] && c[1] != '\n') {
                c++;
            }
        } else if (!strchr(" \t\r\n", *c)) {
            h = (h ^ (uint8_t)*c) * 1099511628211ull;
        }
    }
    switch (h) {
    case 0x1785a1e7f02416a3ull: return Prepare;
    case 0x530c2878f4efb8cfull: return PrepareSH;
    case 0xd22c3e4760687d15ull: return Finish;
    case 0x7c45b359f5787d20ull: return FinishSH;
    }
    note(true, "Denoiser: this version of Bakery has a denoiser program that BakeryVulkan does not know (%016llx)", (unsigned long long)h);
    return 0;
}
}

API int cuModuleLoadDataEx(void** module, const void* image, unsigned, void*, void*) {
    int program = image ? findProgram((const char*)image) : 0;
    *module = (void*)(intptr_t)program;
    return program ? 0 : ErrorUnsupported;
}

API int cuModuleGetFunction(void** function, void* module, const char*) {
    *function = module;
    return 0;
}

API int cuModuleGetGlobal_v2(void** p, size_t* size, void*, const char* name) {
    if (!name || strcmp(name, "params")) {
        return ErrorUnsupported;
    }
    if (p) {
        *p = &params;
    }
    if (size) {
        *size = sizeof(params);
    }
    return 0;
}

API int cuMemcpyHtoD_v2(void* d, const void* s, size_t n) {
    memcpy(d, s, n);
    return 0;
}

API int cuLaunchKernel(void* function, unsigned gx, unsigned gy, unsigned, unsigned bx, unsigned by, unsigned, unsigned, void*, void**, void**) {
    convert((int)(intptr_t)function, gx * bx, gy * by);
    return 0;
}

API void bakeryvkMarker() {
}

API int cuCtxSynchronize() {
    return 0;
}

API int cuGetErrorString(int e, const char** text) {
    *text = cudaGetErrorString(e);
    return 0;
}
