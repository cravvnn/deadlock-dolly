#ifndef DOLLY_NATIVE_WIN_H
#define DOLLY_NATIVE_WIN_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Matches dolly::kBridgeAbi in native/include/dolly_protocol.hpp. */
#define DOLLY_NATIVE_PROTOCOL_ABI 4u

/* DX11 probe and overlay status bitmask flags. */
#define DOLLY_DX11_PROBED          (1u << 0)
#define DOLLY_DX11_PRESENT_VTABLE  (1u << 1)
#define DOLLY_DX11_RESIZE_VTABLE   (1u << 2)
#define DOLLY_DX11_PRESENT_HOOKED  (1u << 3)
#define DOLLY_DX11_WNDPROC_HOOKED  (1u << 4)
#define DOLLY_DX11_OVERLAY_VISIBLE (1u << 5)

/* Portable Blood FFI helpers with non-Windows stubs. */
uint32_t dolly_native_win_abi_version(void);
uint64_t dolly_native_win_qpc_now(void);
int32_t dolly_native_win_is_windows(void);
uint32_t dolly_native_win_unlock_count(void);
uint32_t dolly_native_win_hook_mask(void);
int32_t dolly_native_win_shm_connected(void);
uint32_t dolly_native_win_dx11_status(void);
uint64_t dolly_native_win_present_count(void);
void dolly_native_win_viewport_dims(uint32_t *out_w, uint32_t *out_h);
uint64_t dolly_native_win_viewport_packed(void);
uint32_t dolly_native_win_toggle_overlay(void);

#ifdef _WIN32
/* Windows DLL entry exports matching native_dll/win/dolly_native.def. */
__declspec(dllexport) unsigned DollyNativeProtocolVersion(void);
__declspec(dllexport) void *CreateInterface(const char *name, int *result);
__declspec(dllexport) long DollyAtomicExchange32(volatile long *target, long value);
__declspec(dllexport) long long DollyAtomicExchange64(volatile long long *target, long long value);
__declspec(dllexport) long DollyAtomicCompareExchange32(
    volatile long *target,
    long value,
    long comparand);
#endif

#ifdef __cplusplus
}
#endif

#endif /* DOLLY_NATIVE_WIN_H */
