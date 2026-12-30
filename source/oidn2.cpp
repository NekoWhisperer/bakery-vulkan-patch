// Lets Bakery's OpenImageDenoise2 denoiser run without CUDA. The same DLL replaces OIDN2.dll and cudart64_91.dll:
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
const char* runtime = "not found";     // the file of AMD's driver

// The log, the settings and the choice of the card belong to optix.6.0.0.dll of BakeryVulkan, which is always loaded
// in Bakery's denoiser.
FARPROC shared(const char* name) {
    HMODULE m = GetModuleHandleW(L"optix.6.0.0.dll");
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
    std::wstring path(32768, 0);
    path.resize(GetModuleFileNameW(self, &path[0], (DWORD)path.size()));
    path = path.substr(0, path.find_last_of(L'\\') + 1) + folder + L"\\";
    // Open Image Denoise's CPU part finds this one only if it is loaded already: Windows looks for it next to the .exe.
    LoadLibraryExW((path + L"tbb12.dll").c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    path += L"OpenImageDenoise.dll";
    HMODULE m = LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!m) {
        failure = "cannot load OpenImageDenoise.dll, error " + std::to_string(GetLastError());
        note(true, "Denoiser: %s (%ls)", failure.c_str(), path.c_str());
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
            note(false, "Denoiser: runs on %s \"%s\"", cpu ? "the CPU" : type == TypeHip ? "AMD GPU" : type == TypeCuda ? "Nvidia GPU" : "GPU", label.c_str());
            return true;
        }
        if (!d) {
            oidn.getError(nullptr, &message);
        }
        failure = message ? message : "unknown error";
        note(true, "Denoiser: \"%s\" cannot be used: %s", label.c_str(), failure.c_str());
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
    if (load() && (cpu || !openDevice(false, card))) {
        if (!cpu) {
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
    if (!ok) {
        note(true, "Denoiser: failed: %s", failure.c_str());
    }
}

// ---- the part of the CUDA runtime that Bakery's denoiser uses
API int cudaMalloc(void** p, size_t n) {
    *p = malloc(n);
    return *p ? 0 : 2;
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
    return e ? "out of memory" : "no error";
}
