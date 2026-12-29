// For testing only. Linked into the DLL, this places C++ allocations so that memory errors crash at once:
// the block ends at an unreadable page, freed blocks are never readable again, and new memory is filled with 0xCD.
// Blocks under 64 bytes would need too many pages; they get check bytes instead, and are never reused.
#include <windows.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>

static const size_t kPage = 4096, kSmall = 64;
static const uint64_t kLive = 0x4556494c4556494cull, kDead = 0x4441454444414544ull;
struct Head {
    uint64_t state, size;
};
static volatile LONG64 gLive, gBytes, gCount;

static void fail(const char* what, void* p) {
    char b[200];
    snprintf(b, sizeof(b), "GUARD: %s at %p\n", what, p);
    HANDLE h = CreateFileA("GUARD.txt", FILE_APPEND_DATA, 7, nullptr, OPEN_ALWAYS, 0, nullptr);
    DWORD w;
    WriteFile(h, b, (DWORD)strlen(b), &w, nullptr);
    CloseHandle(h);
    TerminateProcess(GetCurrentProcess(), 99);
}

static uint8_t* tail(uint8_t* page, size_t n) {
    size_t total = (n + sizeof(Head) + 15) / 16 * 16, pages = (total + kPage - 1) / kPage;
    return page + pages * kPage - (n + 15) / 16 * 16;
}

void* operator new(size_t n) {
    InterlockedIncrement64(&gLive);
    InterlockedIncrement64(&gCount);
    InterlockedAdd64(&gBytes, (LONG64)n);
    uint8_t* p;
    if (n < kSmall) {
        uint8_t* raw = (uint8_t*)malloc(sizeof(Head) + n + 16);
        if (!raw) {
            throw std::bad_alloc();
        }
        p = raw + sizeof(Head);
        memset(p + n, 0xFB, 16);
    } else {
        size_t pages = (((n + sizeof(Head) + 15) / 16 * 16) + kPage - 1) / kPage;
        uint8_t* raw = (uint8_t*)VirtualAlloc(nullptr, (pages + 1) * kPage, MEM_RESERVE, PAGE_NOACCESS);
        if (!raw || !VirtualAlloc(raw, pages * kPage, MEM_COMMIT, PAGE_READWRITE)) {
            throw std::bad_alloc();
        }
        p = tail(raw, n);
        memset(p + n, 0xFB, (n + 15) / 16 * 16 - n);
    }
    Head* h = (Head*)(p - sizeof(Head));
    h->state = kLive;
    h->size = n;
    memset(p, 0xCD, n);
    return p;
}

void operator delete(void* q) noexcept {
    if (!q) {
        return;
    }
    uint8_t* p = (uint8_t*)q;
    Head* h = (Head*)(p - sizeof(Head));
    if (h->state != kLive) {
        fail(h->state == kDead ? "freed twice" : "freed but never allocated, or its header was overwritten", p);
    }
    size_t n = (size_t)h->size, pad = n < kSmall ? 16 : (n + 15) / 16 * 16 - n;
    for (size_t i = 0; i < pad; i++) {
        if (p[n + i] != 0xFB) {
            fail("written past the end", p);
        }
    }
    InterlockedDecrement64(&gLive);
    InterlockedAdd64(&gBytes, -(LONG64)n);
    if (n < kSmall) {
        h->state = kDead;
        memset(p, 0xDD, n);             // kept, so that a second free or a late use is noticed
    } else {
        VirtualFree((void*)((uintptr_t)h & ~(kPage - 1)), 0, MEM_DECOMMIT);
    }
}
void operator delete(void* p, size_t) noexcept {
    operator delete(p);
}
void* operator new[](size_t n) {
    return operator new(n);
}
void operator delete[](void* p) noexcept {
    operator delete(p);
}
void operator delete[](void* p, size_t) noexcept {
    operator delete(p);
}

extern "C" void guardReport(const char* when) {
    char b[200];
    snprintf(b, sizeof(b), "%s: %lld allocations made, %lld alive, %lld bytes\n", when, (long long)gCount, (long long)gLive, (long long)gBytes);
    HANDLE h = CreateFileA("GUARDSTAT.txt", FILE_APPEND_DATA, 7, nullptr, OPEN_ALWAYS, 0, nullptr);
    DWORD w;
    WriteFile(h, b, (DWORD)strlen(b), &w, nullptr);
    CloseHandle(h);
}
