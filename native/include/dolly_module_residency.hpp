#pragma once
#include <windows.h>
namespace dolly {
inline bool pin_worker_module(const void* address) noexcept {
    HMODULE resident = nullptr;
    return GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                              reinterpret_cast<LPCWSTR>(address), &resident) != 0;
}
}
