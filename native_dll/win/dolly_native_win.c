#if !defined(_WIN32) && (defined(__linux__) || defined(__APPLE__) || defined(__unix__))
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#endif

#include "dolly_native_win.h"

#ifdef _WIN32

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <shellapi.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

/* DLYCAM01 ControlHeader offsets from native/include/dolly_protocol.hpp. */
#define DOLLY_CAM01_MAGIC           "DLYCAM01"
#define DOLLY_CAM01_MAGIC_LEN       8u
#define DOLLY_CAM01_HEADER_BYTES    576u
#define DOLLY_CAM01_HEARTBEAT_OFF   32u
#define DOLLY_CFG_PREFIX            "DOLLY_NATIVE_1\n"
#define DOLLY_CFG_TOKEN_LEN         32u
#define DOLLY_MAPPING_PREFIX        "Local\\DeadlockDollyNative_"
#define DOLLY_WORKER_INTERVAL_MS    250u
#define DOLLY_PATH_CAP              32768u
#define DOLLY_CFG_BUF_CAP           1024u

typedef void *(*dolly_factory_fn)(const char *name, int *result);

static HMODULE g_module = NULL;
static LARGE_INTEGER g_qpc_freq = {0};
static INIT_ONCE g_loader_once = INIT_ONCE_STATIC_INIT;
static INIT_ONCE g_worker_once = INIT_ONCE_STATIC_INIT;
static HMODULE g_real_server = NULL;
static dolly_factory_fn g_original_factory = NULL;
static void *g_cvar_interface = NULL;
static volatile LONG g_unlock_count = 0;
static volatile LONG g_stop_worker = 0;
static HANDLE g_stop_event = NULL;

static int get_module_path(HMODULE module, wchar_t *out, DWORD cap) {
    if (out == NULL || cap == 0u) {
        return 0;
    }
    DWORD n = GetModuleFileNameW(module, out, cap);
    return (n > 0u && n < cap) ? 1 : 0;
}

static int beside_module(const wchar_t *name, wchar_t *out, size_t cap) {
    if (name == NULL || out == NULL || cap == 0u) {
        return 0;
    }
    if (!get_module_path(g_module, out, (DWORD)cap)) {
        return 0;
    }
    wchar_t *slash = wcsrchr(out, L'\\');
    wchar_t *fslash = wcsrchr(out, L'/');
    if (fslash != NULL && (slash == NULL || fslash > slash)) {
        slash = fslash;
    }
    if (slash == NULL) {
        return 0;
    }
    size_t dir_len = (size_t)(slash - out) + 1u;
    size_t name_len = wcslen(name);
    if (dir_len + name_len + 1u > cap) {
        return 0;
    }
    wmemcpy(out + dir_len, name, name_len + 1u);
    return 1;
}

/* Record loader failure stage and Win32 error beside the DLL for diagnostics. */
static void report_unlocker(const char *stage, DWORD error) {
    wchar_t *path = (wchar_t *)calloc(DOLLY_PATH_CAP, sizeof(wchar_t));
    if (path == NULL) {
        return;
    }
    if (beside_module(L"dolly_unlocker_load.txt", path, DOLLY_PATH_CAP)) {
        HANDLE file = CreateFileW(
            path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (file != INVALID_HANDLE_VALUE) {
            char buf[160];
            int n = snprintf(
                buf,
                sizeof(buf),
                "DOLLY_UNLOCKER_LOAD_1\nstage %s\nerror %lu\n",
                stage != NULL ? stage : "unknown",
                (unsigned long)error);
            if (n > 0) {
                DWORD written = 0;
                WriteFile(file, buf, (DWORD)n, &written, NULL);
            }
            CloseHandle(file);
        }
    }
    free(path);
}

/* Require both -dev and -insecure so Dolly never attaches to secure sessions. */
static int development_flags(void) {
    int count = 0;
    LPWSTR *args = CommandLineToArgvW(GetCommandLineW(), &count);
    if (args == NULL) {
        return 0;
    }
    int dev = 0;
    int insecure = 0;
    for (int i = 1; i < count; ++i) {
        if (_wcsicmp(args[i], L"-dev") == 0) {
            dev = 1;
        } else if (_wcsicmp(args[i], L"-insecure") == 0) {
            insecure = 1;
        }
    }
    LocalFree(args);
    return (dev && insecure) ? 1 : 0;
}

static int file_exists_non_dir(const wchar_t *path) {
    DWORD attrs = GetFileAttributesW(path);
    return (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0u) ? 1 : 0;
}

/* Walk ancestors from <overlay>/cvar_unlocker/bin/win64/server.dll to locate
 * Deadlock's real citadel\bin\win64\server.dll without ever loading ourselves. */
static int locate_real_server_dll(wchar_t *out, size_t cap) {
    wchar_t *self_path = (wchar_t *)calloc(DOLLY_PATH_CAP, sizeof(wchar_t));
    wchar_t *cursor = (wchar_t *)calloc(DOLLY_PATH_CAP, sizeof(wchar_t));
    if (self_path == NULL || cursor == NULL) {
        free(self_path);
        free(cursor);
        return 0;
    }
    int found = 0;
    const wchar_t *suffix = L"\\citadel\\bin\\win64\\server.dll";
    size_t suffix_len = wcslen(suffix);

    if (get_module_path(g_module, self_path, DOLLY_PATH_CAP)) {
        size_t self_len = wcslen(self_path);
        if (self_len >= DOLLY_PATH_CAP) {
            self_len = DOLLY_PATH_CAP - 1u;
        }
        wmemcpy(cursor, self_path, self_len);
        cursor[self_len] = L'\0';
        for (int depth = 0; depth < 8; ++depth) {
            wchar_t *slash = wcsrchr(cursor, L'\\');
            wchar_t *fslash = wcsrchr(cursor, L'/');
            if (fslash != NULL && (slash == NULL || fslash > slash)) {
                slash = fslash;
            }
            if (slash == NULL) {
                break;
            }
            *slash = L'\0';
            size_t base_len = wcslen(cursor);
            if (base_len + suffix_len + 1u <= cap) {
                wmemcpy(out, cursor, base_len);
                wmemcpy(out + base_len, suffix, suffix_len + 1u);
                if (_wcsicmp(out, self_path) != 0 && file_exists_non_dir(out)) {
                    found = 1;
                    break;
                }
            }
        }
    }

    if (!found && get_module_path(NULL, cursor, DOLLY_PATH_CAP)) {
        /* Fallback from <game>\bin\win64\deadlock.exe to <game>\citadel\bin\win64\server.dll. */
        for (int up = 0; up < 3; ++up) {
            wchar_t *slash = wcsrchr(cursor, L'\\');
            wchar_t *fslash = wcsrchr(cursor, L'/');
            if (fslash != NULL && (slash == NULL || fslash > slash)) {
                slash = fslash;
            }
            if (slash == NULL) {
                break;
            }
            *slash = L'\0';
        }
        size_t base_len = wcslen(cursor);
        if (base_len + suffix_len + 1u <= cap) {
            wmemcpy(out, cursor, base_len);
            wmemcpy(out + base_len, suffix, suffix_len + 1u);
            if (_wcsicmp(out, self_path) != 0 && file_exists_non_dir(out)) {
                found = 1;
            }
        }
    }

    free(self_path);
    free(cursor);
    return found;
}

static int ptr_is_readable(const void *ptr, size_t bytes) {
    if (ptr == NULL || bytes == 0u) {
        return 0;
    }
    MEMORY_BASIC_INFORMATION mbi;
    memset(&mbi, 0, sizeof(mbi));
    if (VirtualQuery(ptr, &mbi, sizeof(mbi)) != sizeof(mbi)) {
        return 0;
    }
    if (mbi.State != MEM_COMMIT) {
        return 0;
    }
    DWORD prot = mbi.Protect & 0xFFu;
    if (prot == PAGE_NOACCESS || (mbi.Protect & PAGE_GUARD) != 0u) {
        return 0;
    }
    uintptr_t start = (uintptr_t)mbi.BaseAddress;
    uintptr_t addr = (uintptr_t)ptr;
    return (addr >= start && (size_t)(addr - start) + bytes <= mbi.RegionSize) ? 1 : 0;
}

/* Safely probe tier0.dll's VEngineCvar007 interface without mutating unverified
 * build-specific ConVar field offsets. Exact flag stripping belongs to the
 * build-verified unlocker phase once tier0 layout signatures are checked. */
static void try_unlock_cvars(void) {
    HMODULE tier0 = GetModuleHandleW(L"tier0.dll");
    if (tier0 == NULL) {
        return;
    }
    FARPROC raw = GetProcAddress(tier0, "CreateInterface");
    if (raw == NULL) {
        return;
    }
    dolly_factory_fn factory = (dolly_factory_fn)(uintptr_t)raw;
    int status = 0;
    void *cvar = factory("VEngineCvar007", &status);
    if (cvar == NULL || status != 0) {
        return;
    }
    if (!ptr_is_readable(cvar, sizeof(void *))) {
        return;
    }
    void *vtable = *(void **)cvar;
    if (!ptr_is_readable(vtable, sizeof(void *))) {
        return;
    }
    g_cvar_interface = cvar;
}

static int is_lower_hex(char c) {
    return ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')) ? 1 : 0;
}

/* Parse DOLLY_NATIVE_1\n<32 lowercase hex>\n<positive decimal pid>. */
static int read_cfg_mapping_name(char *out_name, size_t out_cap) {
    if (out_name == NULL || out_cap <= strlen(DOLLY_MAPPING_PREFIX) + DOLLY_CFG_TOKEN_LEN) {
        return 0;
    }
    wchar_t *path = (wchar_t *)calloc(DOLLY_PATH_CAP, sizeof(wchar_t));
    if (path == NULL) {
        return 0;
    }
    int ok = 0;
    if (beside_module(L"dolly_native.cfg", path, DOLLY_PATH_CAP)) {
        HANDLE file = CreateFileW(
            path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (file != INVALID_HANDLE_VALUE) {
            char data[DOLLY_CFG_BUF_CAP];
            DWORD read = 0;
            if (ReadFile(file, data, (DWORD)(sizeof(data) - 1u), &read, NULL) && read > 0u) {
                data[read] = '\0';
                const char *p = data;
                const char *header = "DOLLY_NATIVE_1";
                size_t hlen = strlen(header);
                if (strncmp(p, header, hlen) == 0) {
                    p += hlen;
                    if (*p == '\r') {
                        ++p;
                    }
                    if (*p == '\n') {
                        ++p;
                        char token[DOLLY_CFG_TOKEN_LEN + 1u];
                        size_t i = 0;
                        while (i < DOLLY_CFG_TOKEN_LEN && is_lower_hex(p[i])) {
                            token[i] = p[i];
                            ++i;
                        }
                        if (i == DOLLY_CFG_TOKEN_LEN) {
                            p += DOLLY_CFG_TOKEN_LEN;
                            if (*p == '\r') {
                                ++p;
                            }
                            if (*p == '\n') {
                                ++p;
                                char *end = NULL;
                                unsigned long pid = strtoul(p, &end, 10);
                                if (end != p && pid > 0ul) {
                                    token[DOLLY_CFG_TOKEN_LEN] = '\0';
                                    int written = snprintf(
                                        out_name,
                                        out_cap,
                                        "%s%s",
                                        DOLLY_MAPPING_PREFIX,
                                        token);
                                    if (written > 0 && (size_t)written < out_cap) {
                                        ok = 1;
                                    }
                                }
                            }
                        }
                    }
                }
            }
            CloseHandle(file);
        }
    }
    free(path);
    return ok;
}

static DWORD WINAPI dolly_heartbeat_worker(LPVOID unused) {
    (void)unused;
    char mapping_name[128];
    if (!read_cfg_mapping_name(mapping_name, sizeof(mapping_name))) {
        return 0;
    }
    HANDLE mapping = OpenFileMappingA(FILE_MAP_ALL_ACCESS, FALSE, mapping_name);
    if (mapping == NULL) {
        return 0;
    }
    unsigned char *view = (unsigned char *)MapViewOfFile(
        mapping, FILE_MAP_ALL_ACCESS, 0, 0, DOLLY_CAM01_HEADER_BYTES);
    if (view == NULL) {
        CloseHandle(mapping);
        return 0;
    }

    while (InterlockedCompareExchange(&g_stop_worker, 0, 0) == 0) {
        if (memcmp(view, DOLLY_CAM01_MAGIC, DOLLY_CAM01_MAGIC_LEN) == 0) {
            uint64_t tick = dolly_native_win_qpc_now();
            InterlockedExchange64(
                (volatile LONG64 *)(view + DOLLY_CAM01_HEARTBEAT_OFF), (LONG64)tick);
        }
        HANDLE ev = (HANDLE)InterlockedCompareExchangePointer(
            (volatile PVOID *)&g_stop_event, NULL, NULL);
        if (ev != NULL) {
            if (WaitForSingleObject(ev, DOLLY_WORKER_INTERVAL_MS) != WAIT_TIMEOUT) {
                break;
            }
        } else {
            Sleep(DOLLY_WORKER_INTERVAL_MS);
        }
    }

    UnmapViewOfFile(view);
    CloseHandle(mapping);
    return 0;
}

static BOOL CALLBACK init_once_callback(PINIT_ONCE once, PVOID param, PVOID *context) {
    (void)once;
    (void)param;
    (void)context;
    if (!development_flags()) {
        report_unlocker("flags", 0);
        return TRUE;
    }
    wchar_t *real_path = (wchar_t *)calloc(DOLLY_PATH_CAP, sizeof(wchar_t));
    if (real_path == NULL) {
        report_unlocker("path", ERROR_OUTOFMEMORY);
        return TRUE;
    }
    if (!locate_real_server_dll(real_path, DOLLY_PATH_CAP)) {
        report_unlocker("path", GetLastError());
        free(real_path);
        return TRUE;
    }
    SetLastError(0);
    HMODULE mod = LoadLibraryExW(real_path, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    free(real_path);
    if (mod == NULL) {
        report_unlocker("load", GetLastError());
        return TRUE;
    }
    g_real_server = mod;
    FARPROC raw = GetProcAddress(mod, "CreateInterface");
    if (raw == NULL) {
        report_unlocker("export", GetLastError());
        return TRUE;
    }
    g_original_factory = (dolly_factory_fn)(uintptr_t)raw;
    try_unlock_cvars();
    return TRUE;
}

static BOOL CALLBACK start_worker_callback(PINIT_ONCE once, PVOID param, PVOID *context) {
    (void)once;
    (void)param;
    (void)context;
    HANDLE ev = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (ev != NULL) {
        InterlockedExchangePointer((volatile PVOID *)&g_stop_event, ev);
    }
    HANDLE thread = CreateThread(NULL, 0, dolly_heartbeat_worker, NULL, 0, NULL);
    if (thread == NULL) {
        if (ev != NULL) {
            HANDLE prev = (HANDLE)InterlockedExchangePointer((volatile PVOID *)&g_stop_event, NULL);
            if (prev != NULL) {
                CloseHandle(prev);
            }
        }
        return TRUE;
    }
    CloseHandle(thread);
    return TRUE;
}

uint32_t dolly_native_win_abi_version(void) {
    return DOLLY_NATIVE_PROTOCOL_ABI;
}

uint64_t dolly_native_win_qpc_now(void) {
    LARGE_INTEGER counter;
    counter.QuadPart = 0;
    if (!QueryPerformanceCounter(&counter)) {
        return 0u;
    }
    return (uint64_t)counter.QuadPart;
}

int32_t dolly_native_win_is_windows(void) {
    return 1;
}

uint32_t dolly_native_win_unlock_count(void) {
    return (uint32_t)InterlockedCompareExchange(&g_unlock_count, 0, 0);
}

__declspec(dllexport) unsigned DollyNativeProtocolVersion(void) {
    return DOLLY_NATIVE_PROTOCOL_ABI;
}

__declspec(dllexport) long DollyAtomicExchange32(volatile long *target, long value) {
    return InterlockedExchange(target, value);
}

__declspec(dllexport) long long DollyAtomicExchange64(
    volatile long long *target,
    long long value) {
    return InterlockedExchange64(target, value);
}

__declspec(dllexport) long DollyAtomicCompareExchange32(
    volatile long *target,
    long value,
    long comparand) {
    return InterlockedCompareExchange(target, value, comparand);
}

__declspec(dllexport) void *CreateInterface(const char *name, int *result) {
    InitOnceExecuteOnce(&g_loader_once, init_once_callback, NULL, NULL);
    if (g_original_factory == NULL) {
        if (result != NULL) {
            *result = 1;
        }
        OutputDebugStringA("Dolly native: development flags or real server.dll missing.\n");
        return NULL;
    }
    void *original = g_original_factory(name, result);
    InitOnceExecuteOnce(&g_worker_once, start_worker_callback, NULL, NULL);
    return original;
}

BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, LPVOID reserved) {
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        g_module = module;
        QueryPerformanceFrequency(&g_qpc_freq);
    } else if (reason == DLL_PROCESS_DETACH) {
        InterlockedExchange(&g_stop_worker, 1);
        HANDLE ev = (HANDLE)InterlockedCompareExchangePointer(
            (volatile PVOID *)&g_stop_event, NULL, NULL);
        if (ev != NULL) {
            SetEvent(ev);
        }
    }
    return TRUE;
}

#else

#include <time.h>

uint32_t dolly_native_win_abi_version(void) {
    return DOLLY_NATIVE_PROTOCOL_ABI;
}

uint64_t dolly_native_win_qpc_now(void) {
#if defined(__linux__) || defined(__APPLE__) || defined(__unix__)
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0u;
    }
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
#else
    struct timespec ts;
    if (timespec_get(&ts, TIME_UTC) != TIME_UTC) {
        return 0u;
    }
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
#endif
}

int32_t dolly_native_win_is_windows(void) {
    return 0;
}

uint32_t dolly_native_win_unlock_count(void) {
    return 0u;
}

#endif /* _WIN32 */
