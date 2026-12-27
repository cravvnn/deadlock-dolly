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
#include <bcrypt.h>
#include <d3d11.h>
#include <dxgi.h>
#include <shellapi.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

/* DLYCAM01 and DLYSTAT1 offsets verified against native/include/dolly_protocol.hpp. */
#define DOLLY_CAM01_MAGIC              "DLYCAM01"
#define DOLLY_CAM01_MAGIC_LEN          8u
#define DOLLY_CAM01_HEADER_BYTES       576u
#define DOLLY_CAM01_HEARTBEAT_OFF      32u
#define DOLLY_STAT1_MAGIC              "DLYSTAT1"
#define DOLLY_STAT1_MAGIC_LEN          8u
#define DOLLY_STAT1_OFFSET             2097152u
#define DOLLY_STAT1_BYTES              1016u
#define DOLLY_STAT1_SEQ_OFF            8u
#define DOLLY_STAT1_ABI_OFF            12u
#define DOLLY_STAT1_GAME_PID_OFF       20u
#define DOLLY_STAT1_FRAME_COUNT_OFF    32u
#define DOLLY_STAT1_REAL_TIME_OFF      40u
#define DOLLY_STAT1_MESSAGE_OFF        208u
#define DOLLY_STAT1_MESSAGE_BYTES      256u

/* Reviewed Deadlock build 6965 module SHA-256 digests. */
#define DOLLY_BUILD_6965_SERVER_SHA256 "ca17da04420939b6a752098b6c7ec4cffda152d620c510a1ba6cc426d82b6bbd"
#define DOLLY_BUILD_6965_TIER0_SHA256  "f5567818eacdbf9643a76f3e15ea7acb345b3f4593f95971e5261e146643e0f0"
#define DOLLY_SHA256_BYTES             32u
#define DOLLY_SHA256_HEX_LEN           64u
#define DOLLY_HASH_BUF_BYTES           65536u

/* Hook capability bit positions matching dolly_native.hooks.HookId. */
#define DOLLY_HOOK_BIT_CVAR_UNLOCK     (1u << 0)
#define DOLLY_HOOK_BIT_CAMERA_OVERRIDE (1u << 1)
#define DOLLY_HOOK_BIT_PRESENT_DX11    (1u << 2)
#define DOLLY_HOOK_BIT_ENTITY_LIST     (1u << 3)
#define DOLLY_HOOK_BIT_REPLAY_CLOCK    (1u << 4)
#define DOLLY_HOOK_BIT_STAGE_FX        (1u << 5)
#define DOLLY_HOOK_BIT_INPUT_WNDPROC   (1u << 6)

#define DOLLY_CFG_TOKEN_LEN            32u
#define DOLLY_MAPPING_PREFIX           "Local\\DeadlockDollyNative_"
#define DOLLY_WORKER_INTERVAL_MS       250u
#define DOLLY_PATH_CAP                 32768u
#define DOLLY_CFG_BUF_CAP              1024u

typedef void *(*dolly_factory_fn)(const char *name, int *result);
typedef HRESULT(WINAPI *dolly_d3d11_create_fn)(
    IDXGIAdapter *adapter,
    D3D_DRIVER_TYPE driver_type,
    HMODULE software,
    UINT flags,
    const D3D_FEATURE_LEVEL *feature_levels,
    UINT feature_levels_count,
    UINT sdk_version,
    const DXGI_SWAP_CHAIN_DESC *swap_chain_desc,
    IDXGISwapChain **swap_chain,
    ID3D11Device **device,
    D3D_FEATURE_LEVEL *feature_level,
    ID3D11DeviceContext **immediate_context);

static HMODULE g_module = NULL;
static LARGE_INTEGER g_qpc_freq = {0};
static INIT_ONCE g_loader_once = INIT_ONCE_STATIC_INIT;
static INIT_ONCE g_worker_once = INIT_ONCE_STATIC_INIT;
static INIT_ONCE g_dx11_probe_once = INIT_ONCE_STATIC_INIT;
static HMODULE g_real_server = NULL;
static dolly_factory_fn g_original_factory = NULL;
static void *g_cvar_interface = NULL;
static volatile LONG g_unlock_count = 0;
static volatile LONG g_build_verified = 0;
static volatile LONG g_hook_mask = 0;
static volatile LONG g_dx11_status = 0;
static volatile LONG64 g_present_count = 0;
static volatile LONG g_viewport_w = 0;
static volatile LONG g_viewport_h = 0;
static void *volatile g_dxgi_present_addr = NULL;
static void *volatile g_dxgi_resize_addr = NULL;
static volatile LONG g_shm_connected = 0;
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

/* Record loader stage and Win32 error beside the DLL for diagnostics. */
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

/* Stream a file through Windows CNG SHA-256 and emit 64 lowercase hex characters. */
static int sha256_file_hex(const wchar_t *path, char out_hex[DOLLY_SHA256_HEX_LEN + 1u]) {
    if (path == NULL || out_hex == NULL) {
        return 0;
    }
    out_hex[0] = '\0';

    HANDLE file = CreateFileW(
        path,
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        NULL,
        OPEN_EXISTING,
        FILE_FLAG_SEQUENTIAL_SCAN,
        NULL);
    if (file == INVALID_HANDLE_VALUE) {
        return 0;
    }

    int ok = 0;
    BCRYPT_ALG_HANDLE alg = NULL;
    BCRYPT_HASH_HANDLE hash = NULL;
    unsigned char *hash_obj = NULL;
    unsigned char *buf = NULL;
    DWORD hash_obj_len = 0;
    DWORD hash_len = 0;
    DWORD cb_data = 0;

    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, 0) < 0) {
        goto cleanup;
    }
    if (BCryptGetProperty(
            alg,
            BCRYPT_OBJECT_LENGTH,
            (PUCHAR)&hash_obj_len,
            sizeof(hash_obj_len),
            &cb_data,
            0) < 0 ||
        hash_obj_len == 0u) {
        goto cleanup;
    }
    if (BCryptGetProperty(
            alg,
            BCRYPT_HASH_LENGTH,
            (PUCHAR)&hash_len,
            sizeof(hash_len),
            &cb_data,
            0) < 0 ||
        hash_len != DOLLY_SHA256_BYTES) {
        goto cleanup;
    }

    hash_obj = (unsigned char *)malloc(hash_obj_len);
    buf = (unsigned char *)malloc(DOLLY_HASH_BUF_BYTES);
    if (hash_obj == NULL || buf == NULL) {
        goto cleanup;
    }
    if (BCryptCreateHash(alg, &hash, hash_obj, hash_obj_len, NULL, 0, 0) < 0) {
        goto cleanup;
    }

    for (;;) {
        DWORD read = 0;
        if (!ReadFile(file, buf, DOLLY_HASH_BUF_BYTES, &read, NULL)) {
            goto cleanup;
        }
        if (read == 0u) {
            break;
        }
        if (BCryptHashData(hash, buf, read, 0) < 0) {
            goto cleanup;
        }
    }

    unsigned char digest[DOLLY_SHA256_BYTES];
    if (BCryptFinishHash(hash, digest, DOLLY_SHA256_BYTES, 0) < 0) {
        goto cleanup;
    }

    static const char hex_digits[] = "0123456789abcdef";
    for (size_t i = 0; i < DOLLY_SHA256_BYTES; ++i) {
        out_hex[i * 2u] = hex_digits[(digest[i] >> 4) & 0x0fu];
        out_hex[i * 2u + 1u] = hex_digits[digest[i] & 0x0fu];
    }
    out_hex[DOLLY_SHA256_HEX_LEN] = '\0';
    ok = 1;

cleanup:
    if (hash != NULL) {
        BCryptDestroyHash(hash);
    }
    if (alg != NULL) {
        BCryptCloseAlgorithmProvider(alg, 0);
    }
    free(buf);
    free(hash_obj);
    CloseHandle(file);
    return ok;
}

/* Verify Deadlock's real server.dll and tier0.dll pair against reviewed build 6965.
 * Newer or unknown builds are logged cleanly and allowed to forward CreateInterface. */
static int verify_build_pair(const wchar_t *server_path) {
    char server_hex[DOLLY_SHA256_HEX_LEN + 1u];
    char tier0_hex[DOLLY_SHA256_HEX_LEN + 1u];
    int server_ok = sha256_file_hex(server_path, server_hex);

    int tier0_ok = 0;
    HMODULE tier0 = GetModuleHandleW(L"tier0.dll");
    if (tier0 != NULL) {
        wchar_t *tier0_path = (wchar_t *)calloc(DOLLY_PATH_CAP, sizeof(wchar_t));
        if (tier0_path != NULL) {
            if (get_module_path(tier0, tier0_path, DOLLY_PATH_CAP)) {
                tier0_ok = sha256_file_hex(tier0_path, tier0_hex);
            }
            free(tier0_path);
        }
    }

    if (server_ok && tier0_ok &&
        strcmp(server_hex, DOLLY_BUILD_6965_SERVER_SHA256) == 0 &&
        strcmp(tier0_hex, DOLLY_BUILD_6965_TIER0_SHA256) == 0) {
        InterlockedExchange(&g_build_verified, 1);
        OutputDebugStringA("Dolly native: verified Deadlock build 6965 server.dll and tier0.dll.\n");
        return 1;
    }

    InterlockedExchange(&g_build_verified, 0);
    if (!server_ok || !tier0_ok) {
        OutputDebugStringA("Dolly native: unable to hash server.dll or tier0.dll; continuing unverified.\n");
        report_unlocker("hash_unavailable", GetLastError());
    } else {
        OutputDebugStringA("Dolly native: unverified Deadlock build pair; continuing without 6965 hooks.\n");
        report_unlocker("build_unverified", 0);
    }
    return 0;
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
 * build-specific ConVar field offsets. Record the CvarUnlock hook bit only when
 * the server.dll and tier0.dll SHA-256 pair matches reviewed build 6965. */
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
    if (InterlockedCompareExchange(&g_build_verified, 0, 0) != 0) {
        InterlockedOr(&g_hook_mask, (LONG)DOLLY_HOOK_BIT_CVAR_UNLOCK);
    }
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

static int is_zero_bytes(const unsigned char *buf, size_t len) {
    for (size_t i = 0; i < len; ++i) {
        if (buf[i] != 0u) {
            return 0;
        }
    }
    return 1;
}

/* Dynamically load d3d11.dll on the worker thread and inspect IDXGISwapChain
 * vtable slots 8 (Present) and 13 (ResizeBuffers) via a hidden 2x2 swapchain.
 * Failures leave the corresponding status bits unset without aborting the game. */
static BOOL CALLBACK probe_dx11_once_callback(PINIT_ONCE once, PVOID param, PVOID *context) {
    (void)once;
    (void)param;
    (void)context;

    InterlockedOr(&g_dx11_status, (LONG)DOLLY_DX11_PROBED);

    /* Keep d3d11.dll loaded after lookup to avoid driver teardown races. */
    HMODULE d3d11 = GetModuleHandleA("d3d11.dll");
    if (d3d11 == NULL) {
        d3d11 = LoadLibraryA("d3d11.dll");
    }
    if (d3d11 == NULL) {
        return TRUE;
    }

    FARPROC raw = GetProcAddress(d3d11, "D3D11CreateDeviceAndSwapChain");
    if (raw == NULL) {
        return TRUE;
    }
    dolly_d3d11_create_fn create_fn = (dolly_d3d11_create_fn)(uintptr_t)raw;

    const wchar_t class_name[] = L"DeadlockDolly.DX11.Probe";
    HINSTANCE instance = GetModuleHandleW(NULL);
    WNDCLASSW wc;
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = instance;
    wc.lpszClassName = class_name;

    int registered_here = 0;
    ATOM atom = RegisterClassW(&wc);
    if (atom != 0) {
        registered_here = 1;
    } else if (GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return TRUE;
    }

    HWND window = CreateWindowExW(
        0,
        class_name,
        L"",
        0,
        0,
        0,
        2,
        2,
        HWND_MESSAGE,
        NULL,
        instance,
        NULL);
    if (window == NULL) {
        if (registered_here) {
            UnregisterClassW(class_name, instance);
        }
        return TRUE;
    }

    DXGI_SWAP_CHAIN_DESC desc;
    memset(&desc, 0, sizeof(desc));
    desc.BufferCount = 1u;
    desc.BufferDesc.Width = 2u;
    desc.BufferDesc.Height = 2u;
    desc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.OutputWindow = window;
    desc.SampleDesc.Count = 1u;
    desc.Windowed = TRUE;
    desc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    const D3D_FEATURE_LEVEL levels[] = {
        D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_1,
        D3D_FEATURE_LEVEL_10_0,
    };

    IDXGISwapChain *swapchain = NULL;
    ID3D11Device *device = NULL;
    ID3D11DeviceContext *dev_ctx = NULL;

    HRESULT hr = create_fn(
        NULL,
        D3D_DRIVER_TYPE_HARDWARE,
        NULL,
        0u,
        levels,
        (UINT)(sizeof(levels) / sizeof(levels[0])),
        D3D11_SDK_VERSION,
        &desc,
        &swapchain,
        &device,
        NULL,
        &dev_ctx);
    if (FAILED(hr)) {
        if (dev_ctx != NULL) {
            dev_ctx->lpVtbl->Release(dev_ctx);
            dev_ctx = NULL;
        }
        if (device != NULL) {
            device->lpVtbl->Release(device);
            device = NULL;
        }
        if (swapchain != NULL) {
            swapchain->lpVtbl->Release(swapchain);
            swapchain = NULL;
        }
        hr = create_fn(
            NULL,
            D3D_DRIVER_TYPE_WARP,
            NULL,
            0u,
            levels,
            (UINT)(sizeof(levels) / sizeof(levels[0])),
            D3D11_SDK_VERSION,
            &desc,
            &swapchain,
            &device,
            NULL,
            &dev_ctx);
    }

    if (SUCCEEDED(hr) && swapchain != NULL && ptr_is_readable(swapchain, sizeof(void *))) {
        void **vtable = *(void ***)swapchain;
        if (ptr_is_readable(vtable, 14u * sizeof(void *))) {
            LONG bits = 0;
            if (vtable[8] != NULL) {
                InterlockedExchangePointer(&g_dxgi_present_addr, vtable[8]);
                bits |= (LONG)DOLLY_DX11_PRESENT_VTABLE;
            }
            if (vtable[13] != NULL) {
                InterlockedExchangePointer(&g_dxgi_resize_addr, vtable[13]);
                bits |= (LONG)DOLLY_DX11_RESIZE_VTABLE;
            }
            if (bits != 0) {
                InterlockedOr(&g_dx11_status, bits);
            }
        }
    }

    if (dev_ctx != NULL) {
        dev_ctx->lpVtbl->Release(dev_ctx);
    }
    if (device != NULL) {
        device->lpVtbl->Release(device);
    }
    if (swapchain != NULL) {
        swapchain->lpVtbl->Release(swapchain);
    }
    DestroyWindow(window);
    if (registered_here) {
        UnregisterClassW(class_name, instance);
    }
    return TRUE;
}

/* Publish a seqlock-guarded DLYSTAT1 liveness heartbeat when the Status slot is
 * empty or already owned by DLYSTAT1. */
static void update_status_heartbeat(unsigned char *stat_view, uint64_t tick) {
    if (stat_view == NULL) {
        return;
    }
    if (memcmp(stat_view, DOLLY_STAT1_MAGIC, DOLLY_STAT1_MAGIC_LEN) != 0 &&
        !is_zero_bytes(stat_view, DOLLY_STAT1_MAGIC_LEN)) {
        return;
    }
    volatile LONG *seq = (volatile LONG *)(stat_view + DOLLY_STAT1_SEQ_OFF);
    LONG old_seq = InterlockedCompareExchange(seq, 0, 0);
    LONG even_seq = (old_seq & 1) ? (old_seq + 1) : old_seq;
    InterlockedExchange(seq, even_seq + 1);

    memcpy(stat_view, DOLLY_STAT1_MAGIC, DOLLY_STAT1_MAGIC_LEN);
    uint32_t abi = DOLLY_NATIVE_PROTOCOL_ABI;
    memcpy(stat_view + DOLLY_STAT1_ABI_OFF, &abi, sizeof(abi));
    uint32_t pid = (uint32_t)GetCurrentProcessId();
    memcpy(stat_view + DOLLY_STAT1_GAME_PID_OFF, &pid, sizeof(pid));
    uint64_t frames = dolly_native_win_present_count();
    memcpy(stat_view + DOLLY_STAT1_FRAME_COUNT_OFF, &frames, sizeof(frames));
    if (g_qpc_freq.QuadPart > 0) {
        double real_time = (double)tick / (double)g_qpc_freq.QuadPart;
        memcpy(stat_view + DOLLY_STAT1_REAL_TIME_OFF, &real_time, sizeof(real_time));
    }

    /* DLYSTAT1 has no dedicated flags field, so publish DX11 bits in message. */
    uint32_t dx11 = dolly_native_win_dx11_status();
    uint32_t hooks = dolly_native_win_hook_mask();
    uint32_t view_w = 0u;
    uint32_t view_h = 0u;
    dolly_native_win_viewport_dims(&view_w, &view_h);
    char msg[DOLLY_STAT1_MESSAGE_BYTES];
    int msg_len = snprintf(
        msg,
        sizeof(msg),
        "dx11=0x%02x hooks=0x%02x view=%ux%u",
        (unsigned)dx11,
        (unsigned)hooks,
        (unsigned)view_w,
        (unsigned)view_h);
    if (msg_len > 0) {
        size_t copy_len = (size_t)msg_len;
        if (copy_len >= DOLLY_STAT1_MESSAGE_BYTES) {
            copy_len = DOLLY_STAT1_MESSAGE_BYTES - 1u;
        }
        memcpy(stat_view + DOLLY_STAT1_MESSAGE_OFF, msg, copy_len);
        stat_view[DOLLY_STAT1_MESSAGE_OFF + copy_len] = '\0';
    }

    InterlockedExchange(seq, even_seq + 2);
}

static DWORD WINAPI dolly_heartbeat_worker(LPVOID unused) {
    (void)unused;
    if (InterlockedCompareExchange(&g_stop_worker, 0, 0) != 0) {
        return 0;
    }
    InitOnceExecuteOnce(&g_dx11_probe_once, probe_dx11_once_callback, NULL, NULL);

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
    unsigned char *stat_view = (unsigned char *)MapViewOfFile(
        mapping, FILE_MAP_ALL_ACCESS, 0, DOLLY_STAT1_OFFSET, DOLLY_STAT1_BYTES);

    InterlockedExchange(&g_shm_connected, 1);

    while (InterlockedCompareExchange(&g_stop_worker, 0, 0) == 0) {
        uint64_t tick = dolly_native_win_qpc_now();
        if (memcmp(view, DOLLY_CAM01_MAGIC, DOLLY_CAM01_MAGIC_LEN) == 0) {
            InterlockedExchange64(
                (volatile LONG64 *)(view + DOLLY_CAM01_HEARTBEAT_OFF), (LONG64)tick);
        }
        if (stat_view != NULL) {
            update_status_heartbeat(stat_view, tick);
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

    InterlockedExchange(&g_shm_connected, 0);
    if (stat_view != NULL) {
        UnmapViewOfFile(stat_view);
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
    if (mod == NULL) {
        DWORD err = GetLastError();
        free(real_path);
        report_unlocker("load", err);
        return TRUE;
    }
    g_real_server = mod;
    FARPROC raw = GetProcAddress(mod, "CreateInterface");
    if (raw == NULL) {
        DWORD err = GetLastError();
        free(real_path);
        report_unlocker("export", err);
        return TRUE;
    }
    g_original_factory = (dolly_factory_fn)(uintptr_t)raw;
    (void)verify_build_pair(real_path);
    free(real_path);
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

uint32_t dolly_native_win_hook_mask(void) {
    return (uint32_t)InterlockedCompareExchange(&g_hook_mask, 0, 0);
}

int32_t dolly_native_win_shm_connected(void) {
    return (int32_t)InterlockedCompareExchange(&g_shm_connected, 0, 0);
}

uint32_t dolly_native_win_dx11_status(void) {
    return (uint32_t)InterlockedCompareExchange(&g_dx11_status, 0, 0);
}

uint64_t dolly_native_win_present_count(void) {
    return (uint64_t)InterlockedCompareExchange64(&g_present_count, 0, 0);
}

void dolly_native_win_viewport_dims(uint32_t *out_w, uint32_t *out_h) {
    if (out_w != NULL) {
        *out_w = (uint32_t)InterlockedCompareExchange(&g_viewport_w, 0, 0);
    }
    if (out_h != NULL) {
        *out_h = (uint32_t)InterlockedCompareExchange(&g_viewport_h, 0, 0);
    }
}

uint64_t dolly_native_win_viewport_packed(void) {
    uint32_t w = 0u;
    uint32_t h = 0u;
    dolly_native_win_viewport_dims(&w, &h);
    return (uint64_t)w | ((uint64_t)h << 32);
}

uint32_t dolly_native_win_toggle_overlay(void) {
    for (;;) {
        LONG cur = InterlockedCompareExchange(&g_dx11_status, 0, 0);
        LONG next = cur ^ (LONG)DOLLY_DX11_OVERLAY_VISIBLE;
        if (InterlockedCompareExchange(&g_dx11_status, next, cur) == cur) {
            return (uint32_t)next;
        }
    }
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

#include <stdatomic.h>
#include <time.h>

static _Atomic uint32_t g_stub_dx11_status = 0u;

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

uint32_t dolly_native_win_hook_mask(void) {
    return 0u;
}

int32_t dolly_native_win_shm_connected(void) {
    return 0;
}

uint32_t dolly_native_win_dx11_status(void) {
    return atomic_load_explicit(&g_stub_dx11_status, memory_order_acquire);
}

uint64_t dolly_native_win_present_count(void) {
    return 0u;
}

void dolly_native_win_viewport_dims(uint32_t *out_w, uint32_t *out_h) {
    if (out_w != NULL) {
        *out_w = 0u;
    }
    if (out_h != NULL) {
        *out_h = 0u;
    }
}

uint64_t dolly_native_win_viewport_packed(void) {
    return 0u;
}

uint32_t dolly_native_win_toggle_overlay(void) {
    uint32_t prev = atomic_fetch_xor_explicit(
        &g_stub_dx11_status, DOLLY_DX11_OVERLAY_VISIBLE, memory_order_acq_rel);
    return prev ^ DOLLY_DX11_OVERLAY_VISIBLE;
}

#endif /* _WIN32 */
