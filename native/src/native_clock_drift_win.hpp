// Included in bridge scope after read_demo. Suppresses the 1-tick backward
// ApplyClockDrift slam that engine2.dll triggers during demo playback on
// consecutive 1-tick frames (e.g. every 15 frames at host_framerate 120).
#pragma once
using ApplyClockDriftFn = std::int32_t(__fastcall*)(void*, std::int32_t, std::int32_t);
ApplyClockDriftFn gOriginalApplyClockDrift = nullptr;
dolly::ApplyClockDriftLayout gClockDriftLayout{};
std::atomic<std::uint64_t> gClockDriftSuppressed{0};
bool gClockDriftGuardInstalled = false;

__declspec(noinline) static std::int32_t __fastcall apply_clock_drift_hook(
    void* self, std::int32_t client_tick, std::int32_t sim_ticks) {
    if (self && client_tick > 0 && sim_ticks >= 1 && sim_ticks <= 8) {
        std::uintptr_t demo = 0, table = 0;
        if (read_value(gEngine + gEngineLayout.demo_global, demo) &&
            read_value(demo, table) && table == gEngine + gEngineLayout.demo_table) {
            const auto playing =
                reinterpret_cast<bool(__fastcall*)(void*)>(gEngine + gEngineLayout.playing)(
                    reinterpret_cast<void*>(demo));
            const auto paused =
                reinterpret_cast<bool(__fastcall*)(void*)>(gEngine + gEngineLayout.paused)(
                    reinterpret_cast<void*>(demo));
            const auto seeking =
                reinterpret_cast<bool(__fastcall*)(void*)>(gEngine + gEngineLayout.seeking)(
                    reinterpret_cast<void*>(demo));
            const auto base = reinterpret_cast<std::uintptr_t>(self);
            std::int32_t server_tick = 0, force_slam = -1;
            if (read_value(base + gClockDriftLayout.server_tick_offset, server_tick) &&
                read_value(base + gClockDriftLayout.force_slam_offset, force_slam) &&
                dolly::suppress_demo_clock_backstep(playing, paused, seeking, client_tick,
                                                    sim_ticks, server_tick, force_slam)) {
                auto* clamp =
                    reinterpret_cast<std::int32_t*>(base + gClockDriftLayout.clamp_offset);
                if (*clamp > client_tick)
                    *clamp = client_tick;
                gClockDriftSuppressed.fetch_add(1, std::memory_order_relaxed);
                return client_tick;
            }
        }
    }
    return gOriginalApplyClockDrift(self, client_tick, sim_ticks);
}

static bool unwind_root_entry(std::uintptr_t base, std::uintptr_t rdata, std::size_t rdata_size,
                              RUNTIME_FUNCTION fn, RUNTIME_FUNCTION& root) noexcept {
    constexpr unsigned kUnwFlagChainInfo = 0x04;
    for (int depth = 0; depth < 16; ++depth) {
        const std::uintptr_t uw = base + fn.UnwindData;
        if (uw < rdata || uw + 4 > rdata + rdata_size)
            return false;
        const auto* info = reinterpret_cast<const unsigned char*>(uw);
        const unsigned flags = info[0] >> 3;
        if ((flags & kUnwFlagChainInfo) == 0) {
            root = fn;
            return true;
        }
        const std::size_t codes_padded = (static_cast<std::size_t>(info[2]) + 1u) & ~std::size_t(1);
        const std::uintptr_t chain = uw + 4 + 2 * codes_padded;
        if (chain < rdata || chain + sizeof(RUNTIME_FUNCTION) > rdata + rdata_size)
            return false;
        std::memcpy(&fn, reinterpret_cast<const void*>(chain), sizeof(fn));
    }
    return false;
}

static bool resolve_pdata_function_bounds(HMODULE engine, std::uintptr_t rdata,
                                          std::size_t rdata_size, std::uintptr_t text,
                                          std::size_t text_size, std::uintptr_t xref,
                                          std::uintptr_t& fn_start,
                                          std::uintptr_t& fn_end) noexcept {
    fn_start = 0;
    fn_end = 0;
    std::uintptr_t pdata = 0;
    std::size_t pdata_size = 0;
    if (!compat_detail::section_range(engine, ".pdata", pdata, pdata_size) ||
        pdata_size < sizeof(RUNTIME_FUNCTION))
        return false;
    const std::uintptr_t base = reinterpret_cast<std::uintptr_t>(engine);
    const std::uint32_t xref_rva = static_cast<std::uint32_t>(xref - base);
    const auto* entries = reinterpret_cast<const RUNTIME_FUNCTION*>(pdata);
    const std::size_t count = pdata_size / sizeof(RUNTIME_FUNCTION);

    std::size_t hit = count;
    for (std::size_t i = 0; i < count; ++i) {
        if (entries[i].BeginAddress <= xref_rva && xref_rva < entries[i].EndAddress) {
            hit = i;
            break;
        }
    }
    if (hit == count)
        return false;

    RUNTIME_FUNCTION root{};
    if (!unwind_root_entry(base, rdata, rdata_size, entries[hit], root))
        return false;

    std::uint32_t start_rva = root.BeginAddress;
    std::uint32_t end_rva = entries[hit].EndAddress;
    if (start_rva > entries[hit].BeginAddress || end_rva <= start_rva)
        return false;
    for (std::size_t i = hit + 1; i < count; ++i) {
        if (entries[i].BeginAddress != end_rva)
            break;
        RUNTIME_FUNCTION next_root{};
        if (!unwind_root_entry(base, rdata, rdata_size, entries[i], next_root))
            break;
        if (next_root.BeginAddress != root.BeginAddress ||
            next_root.EndAddress != root.EndAddress ||
            next_root.UnwindData != root.UnwindData)
            break;
        end_rva = entries[i].EndAddress;
    }

    fn_start = base + start_rva;
    fn_end = base + end_rva;
    return fn_start >= text && fn_end <= text + text_size && xref >= fn_start && xref < fn_end;
}

static bool locate_apply_clock_drift(HMODULE engine, std::uintptr_t& entry,
                                     dolly::ApplyClockDriftLayout& layout) noexcept {
    entry = 0;
    layout = {};
    if (!engine)
        return false;
    std::uintptr_t rdata = 0, text = 0;
    std::size_t rdata_size = 0, text_size = 0;
    if (!compat_detail::section_range(engine, ".rdata", rdata, rdata_size) ||
        !compat_detail::section_range(engine, ".text", text, text_size))
        return false;

    static constexpr char kNeedle[] =
        "[s%5d c%5d t%6.3f] ApplyClockDrift correcting %d -> %d\n";
    constexpr std::size_t kNeedleLen = sizeof(kNeedle); // includes NUL
    std::uintptr_t str_addr = 0;
    const auto* rdata_bytes = reinterpret_cast<const unsigned char*>(rdata);
    for (std::size_t i = 0; i + kNeedleLen <= rdata_size; ++i) {
        if (std::memcmp(rdata_bytes + i, kNeedle, kNeedleLen) == 0) {
            if (str_addr != 0)
                return false;
            str_addr = rdata + i;
        }
    }
    if (!str_addr)
        return false;

    // Locate the unique RIP-relative LEA (48/4C 8D <modrm:05/0D/15/...> disp32) to str_addr.
    std::uintptr_t xref = 0;
    const auto* text_bytes = reinterpret_cast<const unsigned char*>(text);
    for (std::size_t i = 0; i + 7 <= text_size; ++i) {
        if ((text_bytes[i] == 0x48 || text_bytes[i] == 0x4C) && text_bytes[i + 1] == 0x8D &&
            (text_bytes[i + 2] & 0xC7) == 0x05) {
            std::int32_t disp = 0;
            std::memcpy(&disp, text_bytes + i + 3, 4);
            const auto target = static_cast<std::uintptr_t>(
                static_cast<std::intptr_t>(text + i + 7) + static_cast<std::intptr_t>(disp));
            if (target == str_addr) {
                if (xref != 0)
                    return false;
                xref = text + i;
            }
        }
    }
    if (!xref)
        return false;

    std::uintptr_t fn_start = 0, fn_end = 0;
    if (!resolve_pdata_function_bounds(engine, rdata, rdata_size, text, text_size, xref, fn_start,
                                       fn_end))
        return false;

    const auto* fn_bytes = reinterpret_cast<const unsigned char*>(fn_start);
    if (!dolly::parse_apply_clock_drift_layout(fn_bytes, fn_end - fn_start, xref - fn_start,
                                               layout))
        return false;
    entry = fn_start;
    return true;
}

static void install_clock_drift_guard(HMODULE engine) noexcept {
    if (gClockDriftGuardInstalled)
        return;
    std::uintptr_t entry = 0;
    dolly::ApplyClockDriftLayout layout{};
    if (!locate_apply_clock_drift(engine, entry, layout))
        return;
    gClockDriftLayout = layout;
    auto target = reinterpret_cast<void*>(entry);
    if (MH_CreateHook(target, reinterpret_cast<void*>(apply_clock_drift_hook),
                      reinterpret_cast<void**>(&gOriginalApplyClockDrift)) != MH_OK ||
        !gOriginalApplyClockDrift || MH_EnableHook(target) != MH_OK) {
        gOriginalApplyClockDrift = nullptr;
        gClockDriftLayout = {};
        return;
    }
    gClockDriftGuardInstalled = true;
}
