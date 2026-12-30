// Just enough of the Windows API to build the DLL's sources on Linux, where AddressSanitizer is available.
// Vulkan calls go through memtest.cpp, which counts, checks and fails them on demand.
#pragma once
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

#define __declspec(x) __attribute__((visibility("default")))
#define __cdecl
#define MAX_PATH 260
typedef unsigned long DWORD;
typedef FILE* HANDLE;
typedef void* HMODULE;
struct WIN32_FILE_ATTRIBUTE_DATA { DWORD nFileSizeHigh, nFileSizeLow; };
struct LARGE_INTEGER { long long QuadPart; };
enum { LOAD_LIBRARY_SEARCH_SYSTEM32 = 0x800, ERROR_ALREADY_EXISTS = 183, GetFileExInfoStandard = 0, MOVEFILE_REPLACE_EXISTING = 1,
       FILE_APPEND_DATA = 4, FILE_SHARE_READ = 1, FILE_SHARE_WRITE = 2, FILE_SHARE_DELETE = 4, OPEN_ALWAYS = 4 };
#define INVALID_HANDLE_VALUE ((HANDLE)nullptr)

inline std::string narrow(const wchar_t* w) {
    std::string s;
    for (; *w; w++) {
        s += *w == L'\\' ? '/' : (char)*w;
    }
    return s;
}
inline DWORD GetEnvironmentVariableA(const char* n, char* b, DWORD size) {
    const char* v = getenv(n);
    if (!v || strlen(v) >= size) {
        return v ? (DWORD)strlen(v) + 1 : 0;
    }
    strcpy(b, v);
    return (DWORD)strlen(v);
}
inline DWORD GetEnvironmentVariableW(const wchar_t* n, wchar_t* b, DWORD size) {
    const char* v = getenv(narrow(n).c_str());
    if (!v || strlen(v) >= size) {
        return v ? (DWORD)strlen(v) + 1 : 0;
    }
    for (size_t i = 0; i <= strlen(v); i++) {
        b[i] = (unsigned char)v[i];
    }
    return (DWORD)strlen(v);
}
inline DWORD GetLastError() {
    return errno == EEXIST ? (DWORD)ERROR_ALREADY_EXISTS : (DWORD)errno;
}
inline bool CreateDirectoryW(const wchar_t* p, void*) {
    return mkdir(narrow(p).c_str(), 0700) == 0;
}
inline bool GetFileAttributesExW(const wchar_t* p, int, WIN32_FILE_ATTRIBUTE_DATA* d) {
    struct stat s;
    if (stat(narrow(p).c_str(), &s)) {
        return false;
    }
    d->nFileSizeHigh = (DWORD)((uint64_t)s.st_size >> 32);
    d->nFileSizeLow = (uint32_t)s.st_size;
    return true;
}
inline bool MoveFileExW(const wchar_t* a, const wchar_t* b, int) {
    return rename(narrow(a).c_str(), narrow(b).c_str()) == 0;
}
inline bool DeleteFileW(const wchar_t* p) {
    return unlink(narrow(p).c_str()) == 0;
}
inline HANDLE CreateFileW(const wchar_t* p, int, int, void*, int, int, void*) {
    return fopen(narrow(p).c_str(), "a");
}
inline bool WriteFile(HANDLE h, const void* p, DWORD n, DWORD* w, void*) {
    *w = (DWORD)fwrite(p, 1, n, h);
    fflush(h);
    return *w == n;
}
inline FILE* _wfopen(const wchar_t* p, const wchar_t* m) {
    return fopen(narrow(p).c_str(), narrow(m).c_str());
}
struct SYSTEMTIME {
    unsigned short wYear, wMonth, wDay, wHour, wMinute, wSecond;
};
inline void GetLocalTime(SYSTEMTIME* t) {
    *t = SYSTEMTIME();
}
inline DWORD GetCurrentProcessId() {
    return (DWORD)getpid();
}
inline void QueryPerformanceFrequency(LARGE_INTEGER* t) {
    t->QuadPart = 1000000000;
}
inline void QueryPerformanceCounter(LARGE_INTEGER* t) {
    t->QuadPart = std::chrono::steady_clock::now().time_since_epoch().count();
}
inline const wchar_t* GetCommandLineW() {
    return L"";
}
inline wchar_t** CommandLineToArgvW(const wchar_t*, int*) {
    return nullptr;
}
inline void LocalFree(void*) {
}
HMODULE LoadLibraryExW(const wchar_t* name, void*, DWORD flags);
void* GetProcAddress(HMODULE m, const char* name);
