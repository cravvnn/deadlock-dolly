#include "dolly_panorama_clock.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <array>
#include <atomic>
#include <cstring>
#include <mutex>

namespace dolly::panorama_clock {
namespace {

using PlatFloatTimeFn = double(__cdecl*)();

struct ModuleSlot {
    const wchar_t* module_name = nullptr;
    HMODULE module = nullptr;
    void** iat_slot = nullptr;
    bool patched = false;
};

std::mutex gClockMutex;
ClockState gClock{};
std::array<ModuleSlot, 2> gSlots{{
    {L"panorama.dll", nullptr, nullptr, false},
    {L"panoramauiclient.dll", nullptr, nullptr, false},
}};
PlatFloatTimeFn gOriginalFn = nullptr;
std::atomic<std::uint32_t> gPatchedCount{0};
std::atomic<bool> gUseClock{false};
std::atomic<bool> gStageFixedStep{false};
std::atomic<double> gHostFramerate{0.0};
std::atomic<std::uint32_t> gStageStepFps{0};
std::atomic<std::uint64_t> gSteppedFrames{0};
std::atomic<double> gLastDt{0.0};

bool ascii_iequals(const char* a, const char* b) noexcept {
    if (!a || !b)
        return false;
    while (*a && *b) {
        char ca = *a++;
        char cb = *b++;
        if (ca >= 'A' && ca <= 'Z')
            ca = char(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z')
            cb = char(cb - 'A' + 'a');
        if (ca != cb)
            return false;
    }
    return *a == '\0' && *b == '\0';
}

void** find_iat_slot(HMODULE module, const char* dll_name, const char* fn_name) noexcept {
    if (!module || !dll_name || !fn_name)
        return nullptr;
    auto* base = reinterpret_cast<std::uint8_t*>(module);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0)
        return nullptr;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE)
        return nullptr;
    const auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir.VirtualAddress || dir.Size < sizeof(IMAGE_IMPORT_DESCRIPTOR))
        return nullptr;

    const auto* desc = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress);
    for (; desc->Name != 0; ++desc) {
        const auto* imp_dll = reinterpret_cast<const char*>(base + desc->Name);
        if (!ascii_iequals(imp_dll, dll_name))
            continue;
        if (!desc->OriginalFirstThunk || !desc->FirstThunk)
            continue;
        const auto* orig =
            reinterpret_cast<const IMAGE_THUNK_DATA*>(base + desc->OriginalFirstThunk);
        auto* first = reinterpret_cast<IMAGE_THUNK_DATA*>(base + desc->FirstThunk);
        for (; orig->u1.AddressOfData != 0; ++orig, ++first) {
            if (IMAGE_SNAP_BY_ORDINAL(orig->u1.Ordinal))
                continue;
            const auto* by_name =
                reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(base + orig->u1.AddressOfData);
            if (std::strcmp(reinterpret_cast<const char*>(by_name->Name), fn_name) == 0)
                return reinterpret_cast<void**>(&first->u1.Function);
        }
    }
    return nullptr;
}

bool write_iat_slot(void** slot, void* value) noexcept {
    if (!slot || !value)
        return false;
    DWORD old_protect = 0;
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old_protect))
        return false;
    InterlockedExchangePointer(slot, value);
    DWORD dummy = 0;
    VirtualProtect(slot, sizeof(void*), old_protect, &dummy);
    return true;
}

double __cdecl hooked_plat_float_time() noexcept {
    const PlatFloatTimeFn orig = gOriginalFn;
    if (!orig)
        return 0.0;
    const double real_now = orig();
    if (!gUseClock.load(std::memory_order_acquire))
        return real_now;
    std::lock_guard<std::mutex> lock(gClockMutex);
    const double out = gClock.sample(real_now);
    if (!gClock.needs_floor(real_now))
        gUseClock.store(false, std::memory_order_release);
    return out;
}

std::uint32_t install_locked() noexcept {
    std::uint32_t count = 0;
    for (auto& rec : gSlots) {
        HMODULE mod = GetModuleHandleW(rec.module_name);
        if (rec.patched) {
            if (mod == rec.module) {
                ++count;
                continue;
            }
            rec.module = nullptr;
            rec.iat_slot = nullptr;
            rec.patched = false;
        }
        if (!mod)
            continue;
        void** slot = find_iat_slot(mod, "tier0.dll", "Plat_FloatTime");
        if (!slot || !*slot)
            continue;
        void* current = *slot;
        if (current == reinterpret_cast<void*>(&hooked_plat_float_time)) {
            rec.module = mod;
            rec.iat_slot = slot;
            rec.patched = true;
            ++count;
            continue;
        }
        if (!gOriginalFn)
            gOriginalFn = reinterpret_cast<PlatFloatTimeFn>(current);
        if (!write_iat_slot(slot, reinterpret_cast<void*>(&hooked_plat_float_time)))
            continue;
        rec.module = mod;
        rec.iat_slot = slot;
        rec.patched = true;
        ++count;
    }
    gPatchedCount.store(count, std::memory_order_release);
    return count;
}

}  // namespace

bool install() noexcept {
    std::lock_guard<std::mutex> lock(gClockMutex);
    return install_locked() > 0;
}

void uninstall() noexcept {
    std::lock_guard<std::mutex> lock(gClockMutex);
    gClock.active = false;
    gUseClock.store(false, std::memory_order_release);
    gStageFixedStep.store(false, std::memory_order_release);
    gHostFramerate.store(0.0, std::memory_order_release);
    gStageStepFps.store(0u, std::memory_order_release);
    for (auto& rec : gSlots) {
        if (rec.patched && rec.module && rec.iat_slot && gOriginalFn &&
            GetModuleHandleW(rec.module_name) == rec.module) {
            if (*rec.iat_slot == reinterpret_cast<void*>(&hooked_plat_float_time))
                write_iat_slot(rec.iat_slot, reinterpret_cast<void*>(gOriginalFn));
        }
        rec.module = nullptr;
        rec.iat_slot = nullptr;
        rec.patched = false;
    }
    gOriginalFn = nullptr;
    gPatchedCount.store(0u, std::memory_order_release);
}

void set_fixed_step_hint(bool stage_fixed_step, double host_framerate,
                         std::uint32_t stage_fps) noexcept {
    gStageFixedStep.store(stage_fixed_step, std::memory_order_release);
    gHostFramerate.store(std::isfinite(host_framerate) && host_framerate > 0.0 ? host_framerate : 0.0,
                         std::memory_order_release);
    gStageStepFps.store(stage_fps, std::memory_order_release);
}

void on_present_frame(bool video_fixed_step, std::uint32_t video_step_fps) noexcept {
    const bool fixed_step_active =
        video_fixed_step || gStageFixedStep.load(std::memory_order_acquire);
    if (fixed_step_active) {
        std::lock_guard<std::mutex> lock(gClockMutex);
        if (gPatchedCount.load(std::memory_order_acquire) < gSlots.size())
            install_locked();
        if (gPatchedCount.load(std::memory_order_acquire) == 0 || !gOriginalFn)
            return;
        const double real_now = gOriginalFn();
        const double host_rate = gHostFramerate.load(std::memory_order_acquire);
        const std::uint32_t fallback_fps =
            video_step_fps ? video_step_fps : gStageStepFps.load(std::memory_order_acquire);
        const double dt = ClockState::compute_frame_dt(host_rate, fallback_fps, 1u);
        gClock.step_fixed_frame(real_now, dt);
        gUseClock.store(true, std::memory_order_release);
        gLastDt.store(dt, std::memory_order_relaxed);
        gSteppedFrames.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    if (!gUseClock.load(std::memory_order_acquire))
        return;
    std::lock_guard<std::mutex> lock(gClockMutex);
    const double real_now = gOriginalFn ? gOriginalFn() : gClock.monotonic_floor;
    gClock.end_fixed_step(real_now);
    if (!gClock.needs_floor(real_now))
        gUseClock.store(false, std::memory_order_release);
}

void reset_for_session_end() noexcept {
    gStageFixedStep.store(false, std::memory_order_release);
    gHostFramerate.store(0.0, std::memory_order_release);
    gStageStepFps.store(0u, std::memory_order_release);
    std::lock_guard<std::mutex> lock(gClockMutex);
    const double real_now = gOriginalFn ? gOriginalFn() : gClock.monotonic_floor;
    gClock.end_fixed_step(real_now);
    if (!gClock.needs_floor(real_now))
        gUseClock.store(false, std::memory_order_release);
}

Diagnostics diagnostics() noexcept {
    std::lock_guard<std::mutex> lock(gClockMutex);
    Diagnostics d{};
    d.patched_modules = gPatchedCount.load(std::memory_order_acquire);
    d.installed = d.patched_modules > 0;
    d.active = gClock.active;
    d.stepped_frames = gSteppedFrames.load(std::memory_order_relaxed);
    d.last_dt = gLastDt.load(std::memory_order_relaxed);
    return d;
}

}  // namespace dolly::panorama_clock
