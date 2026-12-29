#pragma once
// Centralized DirectX 11 device-loss sentinel.
//
// Latches the first failing pass and GetDeviceRemovedReason() HRESULT via an
// atomic compare-exchange so downstream DX11 passes fast-exit without log spam
// or cascading COM errors until the overlay recreates the device and resets it.

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <d3d11.h>
#include <dxgi.h>

#include <atomic>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <mutex>

namespace dolly::dx11 {

inline const char* format_device_removed_reason(HRESULT hr) noexcept {
    switch (hr) {
    case S_OK:
        return "S_OK";
    case DXGI_ERROR_DEVICE_HUNG:
        return "DXGI_ERROR_DEVICE_HUNG";
    case DXGI_ERROR_DEVICE_REMOVED:
        return "DXGI_ERROR_DEVICE_REMOVED";
    case DXGI_ERROR_DEVICE_RESET:
        return "DXGI_ERROR_DEVICE_RESET";
    case DXGI_ERROR_DRIVER_INTERNAL_ERROR:
        return "DXGI_ERROR_DRIVER_INTERNAL_ERROR";
    case DXGI_ERROR_INVALID_CALL:
        return "DXGI_ERROR_INVALID_CALL";
    default:
        return "DXGI_DEVICE_LOST";
    }
}

inline constexpr bool is_device_lost_result(HRESULT hr) noexcept {
    return hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET ||
           hr == DXGI_ERROR_DEVICE_HUNG || hr == DXGI_ERROR_DRIVER_INTERNAL_ERROR;
}

class DeviceSentinel {
public:
    struct FaultSnapshot {
        bool faulted = false;
        HRESULT hr = S_OK;
        char pass[64]{};
    };

    bool is_faulted() const noexcept {
        return faulted_.load(std::memory_order_acquire);
    }

    // Lock-free hot path: fast-exits if already faulted, otherwise queries
    // GetDeviceRemovedReason() and latches the first failing pass once.
    bool check_alive(ID3D11Device* device, const char* pass_name,
                     HRESULT* out_reason = nullptr) noexcept {
        if (faulted_.load(std::memory_order_acquire)) {
            if (out_reason)
                *out_reason = latched_hr_.load(std::memory_order_acquire);
            return false;
        }
        if (!device) {
            if (out_reason)
                *out_reason = E_POINTER;
            return false;
        }
        const HRESULT hr = device->GetDeviceRemovedReason();
        if (SUCCEEDED(hr)) {
            if (out_reason)
                *out_reason = hr;
            return true;
        }
        latch_once(hr, pass_name);
        if (out_reason)
            *out_reason = latched_hr_.load(std::memory_order_acquire);
        return false;
    }

    // Checks an HRESULT returned by a DXGI/D3D11 call. On device-lost errors
    // (or any failed HRESULT whose device reports removal), records the removal
    // reason once and returns false.
    bool check_result(HRESULT hr, ID3D11Device* device, const char* pass_name) noexcept {
        if (faulted_.load(std::memory_order_acquire))
            return false;
        if (is_device_lost_result(hr)) {
            HRESULT reason = hr;
            if (device) {
                const HRESULT dev_hr = device->GetDeviceRemovedReason();
                if (FAILED(dev_hr))
                    reason = dev_hr;
            }
            latch_once(reason, pass_name);
            return false;
        }
        if (FAILED(hr) && device) {
            const HRESULT dev_hr = device->GetDeviceRemovedReason();
            if (FAILED(dev_hr)) {
                latch_once(dev_hr, pass_name);
                return false;
            }
        }
        return true;
    }

    FaultSnapshot snapshot() noexcept {
        FaultSnapshot out{};
        if (!faulted_.load(std::memory_order_acquire))
            return out;
        std::lock_guard<std::mutex> lock(mutex_);
        out.faulted = faulted_.load(std::memory_order_acquire);
        out.hr = latched_hr_.load(std::memory_order_acquire);
        if (out.faulted)
            std::memcpy(out.pass, pass_, sizeof(out.pass));
        return out;
    }

    void reset() noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        pass_[0] = '\0';
        latched_hr_.store(S_OK, std::memory_order_release);
        faulted_.store(false, std::memory_order_release);
        latched_once_.store(false, std::memory_order_release);
    }

    bool format_status(char* buf, std::size_t buf_size) noexcept {
        if (!buf || buf_size == 0)
            return false;
        const FaultSnapshot snap = snapshot();
        if (!snap.faulted) {
            buf[0] = '\0';
            return false;
        }
        std::snprintf(buf, buf_size, "GPU device lost during %s (0x%08lX %s)",
                      snap.pass[0] ? snap.pass : "unknown",
                      static_cast<unsigned long>(snap.hr),
                      format_device_removed_reason(snap.hr));
        return true;
    }

private:
    void latch_once(HRESULT hr, const char* pass_name) noexcept {
        bool expected = false;
        if (!latched_once_.compare_exchange_strong(expected, true, std::memory_order_acq_rel))
            return;
        const HRESULT recorded = FAILED(hr) ? hr : DXGI_ERROR_DEVICE_REMOVED;
        char msg[192]{};
        {
            std::lock_guard<std::mutex> lock(mutex_);
            const char* name = (pass_name && *pass_name) ? pass_name : "unknown";
            std::snprintf(pass_, sizeof(pass_), "%s", name);
            latched_hr_.store(recorded, std::memory_order_release);
            faulted_.store(true, std::memory_order_release);
            std::snprintf(msg, sizeof(msg),
                          "[Dolly] GPU device lost during %s (0x%08lX %s)\n",
                          pass_, static_cast<unsigned long>(recorded),
                          format_device_removed_reason(recorded));
        }
        OutputDebugStringA(msg);
    }

    std::atomic<bool> faulted_{false};
    std::atomic<bool> latched_once_{false};
    std::atomic<HRESULT> latched_hr_{S_OK};
    std::mutex mutex_;
    char pass_[64]{};
};

inline DeviceSentinel& device_sentinel() noexcept {
    static DeviceSentinel instance;
    return instance;
}

}  // namespace dolly::dx11
