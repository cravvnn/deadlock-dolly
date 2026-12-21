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
    constexpr std::size_t kNeedleLen = sizeof(kNeedle);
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

using GetGameClockSecondsFn = float(__fastcall*)(void*);
GetGameClockSecondsFn gOriginalGetGameClockSeconds = nullptr;
dolly::GameClockSecondsLayout gMatchClockLayout{};
SRWLOCK gMatchClockCacheLock = SRWLOCK_INIT;
std::atomic<bool> gMatchClockCacheValid{false};
dolly::MatchClockIdleCache gMatchClockCache{};
std::atomic<std::uint64_t> gMatchClockOverrides{0};
bool gMatchClockGuardInstalled = false;

static void clear_match_clock_cache() noexcept {
    if (!gMatchClockCacheValid.load(std::memory_order_acquire))
        return;
    AcquireSRWLockExclusive(&gMatchClockCacheLock);
    gMatchClockCache = {};
    gMatchClockCacheValid.store(false, std::memory_order_release);
    ReleaseSRWLockExclusive(&gMatchClockCacheLock);
}

__declspec(noinline) static float __fastcall get_game_clock_seconds_hook(void* self) {
    if (!self || !dolly::replay_stream::win::attached()) {
        clear_match_clock_cache();
        return gOriginalGetGameClockSeconds(self);
    }
    const auto base = reinterpret_cast<std::uintptr_t>(self);
    std::int32_t game_state = 0;
    if (!read_value(base + gMatchClockLayout.game_state_offset, game_state))
        return gOriginalGetGameClockSeconds(self);
    if (game_state < gMatchClockLayout.game_state_min) {
        clear_match_clock_cache();
        return 0.0f;
    }
    std::uintptr_t engine_client = 0, engine_vtable = 0, tick_fn = 0;
    if (!read_value(gMatchClockLayout.engine_client_ptr_addr, engine_client) || !engine_client ||
        !read_value(engine_client, engine_vtable) || !engine_vtable ||
        !read_value(engine_vtable + gMatchClockLayout.get_playback_tick_vtable_offset, tick_fn) ||
        !tick_fn)
        return gOriginalGetGameClockSeconds(self);
    const int playback_tick = reinterpret_cast<int(__fastcall*)(void*)>(tick_fn)(
        reinterpret_cast<void*>(engine_client));
    const std::uint32_t pb_u32 =
        playback_tick >= 0 ? static_cast<std::uint32_t>(playback_tick) : dolly::replay_stream::kNoTick;
    dolly::replay_stream::win::MatchClockState mc;
    if (!dolly::replay_stream::win::match_clock(pb_u32, mc)) {
        clear_match_clock_cache();
        return gOriginalGetGameClockSeconds(self);
    }

    using GetCvarFloatFn = float(__fastcall*)(const void*);
    using GetCurTimeFn = float*(__fastcall*)(void*, float*, int);
    using SubGameTimeFn = float(__fastcall*)(const float*, const float*);
    const auto get_cvar_float =
        reinterpret_cast<GetCvarFloatFn>(gMatchClockLayout.get_cvar_float_fn);

    const float cvar1 = get_cvar_float(reinterpret_cast<const void*>(gMatchClockLayout.cvar1_addr));
    float cvar3 = 0.0f;
    std::uintptr_t cvar2_ptr = 0;
    unsigned char cvar2_flag = 0;
    std::int32_t game_mode = 0;
    if (read_value(gMatchClockLayout.cvar2_ptr_addr, cvar2_ptr) && cvar2_ptr &&
        read_value(cvar2_ptr + gMatchClockLayout.cvar_bool_offset, cvar2_flag) && cvar2_flag != 0 &&
        read_value(base + gMatchClockLayout.game_mode_offset, game_mode) && game_mode == 1) {
        cvar3 = get_cvar_float(reinterpret_cast<const void*>(gMatchClockLayout.cvar3_addr));
    }

    if (mc.has_anchors && mc.anchor_count > 0) {
        dolly::FastReplayClockAnchor anchors[dolly::replay_stream::kMatchClockSlots]{};
        for (std::size_t i = 0; i < mc.anchor_count; ++i) {
            anchors[i].replay_tick = mc.anchors[i].replay_tick;
            anchors[i].seconds = mc.anchors[i].seconds;
            anchors[i].flags = mc.anchors[i].flags;
        }
        float base_sec = 0.0f;
        bool pregame = false;
        if (dolly::evaluate_fast_replay_match_clock(
                anchors, mc.anchor_count, mc.replay_tick, double(mc.tick_interval),
                dolly::replay_stream::kMatchClockValid, dolly::replay_stream::kMatchClockPaused,
                dolly::replay_stream::kMatchClockPreGame, base_sec, pregame)) {
            if (pregame) {
                gMatchClockOverrides.fetch_add(1, std::memory_order_relaxed);
                return 0.0f;
            }
            const float seconds = base_sec + cvar1 - cvar3;
            if (std::isfinite(seconds)) {
                gMatchClockOverrides.fetch_add(1, std::memory_order_relaxed);
                return seconds;
            }
        }
    }

    if (mc.replay_tick == dolly::replay_stream::kNoTick) {
        clear_match_clock_cache();
        return gOriginalGetGameClockSeconds(self);
    }
    float game_start = 0.0f;
    if (!read_value(base + gMatchClockLayout.game_start_offset, game_start) ||
        !std::isfinite(game_start))
        return gOriginalGetGameClockSeconds(self);
    {
        AcquireSRWLockShared(&gMatchClockCacheLock);
        const bool hit = dolly::match_clock_can_reuse_idle(
            gMatchClockCache, mc.is_idle, mc.replay_tick, mc.seek_seq, game_state, game_start);
        const float cached_sec = gMatchClockCache.seconds;
        ReleaseSRWLockShared(&gMatchClockCacheLock);
        if (hit) {
            gMatchClockOverrides.fetch_add(1, std::memory_order_relaxed);
            return cached_sec;
        }
    }
    const auto get_curtime = reinterpret_cast<GetCurTimeFn>(gMatchClockLayout.get_curtime_fn);
    const auto sub_gametime = reinterpret_cast<SubGameTimeFn>(gMatchClockLayout.sub_gametime_fn);
    float curtime_buf = 0.0f;
    const float* curtime_ptr = get_curtime(self, &curtime_buf, 0);
    if (!curtime_ptr)
        return gOriginalGetGameClockSeconds(self);
    const float seconds =
        sub_gametime(curtime_ptr,
                     reinterpret_cast<const float*>(base + gMatchClockLayout.game_start_offset)) +
        cvar1 - cvar3;
    if (!std::isfinite(seconds))
        return gOriginalGetGameClockSeconds(self);
    AcquireSRWLockExclusive(&gMatchClockCacheLock);
    gMatchClockCache.valid = true;
    gMatchClockCache.replay_tick = mc.replay_tick;
    gMatchClockCache.seek_seq = mc.seek_seq;
    gMatchClockCache.game_state = game_state;
    gMatchClockCache.game_start = game_start;
    gMatchClockCache.seconds = seconds;
    gMatchClockCacheValid.store(true, std::memory_order_release);
    ReleaseSRWLockExclusive(&gMatchClockCacheLock);
    gMatchClockOverrides.fetch_add(1, std::memory_order_relaxed);
    return seconds;
}

static bool locate_game_clock_seconds(HMODULE client, std::uintptr_t& entry,
                                      dolly::GameClockSecondsLayout& layout) noexcept {
    entry = 0;
    layout = {};
    if (!client)
        return false;
    std::uintptr_t rdata = 0, text = 0;
    std::size_t rdata_size = 0, text_size = 0;
    if (!compat_detail::section_range(client, ".rdata", rdata, rdata_size) ||
        !compat_detail::section_range(client, ".text", text, text_size))
        return false;
    const std::uintptr_t image_base = reinterpret_cast<std::uintptr_t>(client);
    const std::size_t image_size = module_image_size(client);
    if (!image_size)
        return false;
    auto in_text = [text, text_size](std::uintptr_t addr) noexcept {
        return addr >= text && addr < text + text_size;
    };
    auto in_image = [image_base, image_size](std::uintptr_t addr) noexcept {
        return addr >= image_base && addr < image_base + image_size;
    };

    static constexpr char kNeedle[] = "game_clock";
    constexpr std::size_t kNeedleLen = sizeof(kNeedle);
    const auto* rdata_bytes = reinterpret_cast<const unsigned char*>(rdata);
    const auto* text_bytes = reinterpret_cast<const unsigned char*>(text);

    auto inspect_clock_string_fn = [&](std::uintptr_t str_fn_addr) noexcept -> bool {
        std::uintptr_t fn_start = 0, fn_end = 0;
        if (!resolve_pdata_function_bounds(client, rdata, rdata_size, text, text_size, str_fn_addr,
                                           fn_start, fn_end))
            return true;
        const auto* fn_bytes = reinterpret_cast<const unsigned char*>(fn_start);
        const std::size_t fn_size = fn_end - fn_start;
        for (std::size_t j = 0; j + 5 <= fn_size; ++j) {
            if (fn_bytes[j] != 0xE8)
                continue;
            std::int32_t disp = 0;
            std::memcpy(&disp, fn_bytes + j + 1, 4);
            const auto callee = static_cast<std::uintptr_t>(
                static_cast<std::intptr_t>(fn_start + j + 5) + static_cast<std::intptr_t>(disp));
            if (!in_text(callee))
                continue;
            std::uintptr_t cal_start = 0, cal_end = 0;
            if (!resolve_pdata_function_bounds(client, rdata, rdata_size, text, text_size, callee,
                                               cal_start, cal_end) ||
                cal_start != callee)
                continue;
            dolly::GameClockSecondsLayout cand{};
            if (!dolly::parse_game_clock_seconds_layout(
                    reinterpret_cast<const unsigned char*>(cal_start), cal_end - cal_start,
                    cal_start, cand))
                continue;
            if (!in_text(cand.get_cvar_float_fn) || !in_text(cand.get_curtime_fn) ||
                !in_text(cand.sub_gametime_fn) || !in_image(cand.engine_client_ptr_addr) ||
                !in_image(cand.cvar1_addr) || !in_image(cand.cvar2_ptr_addr) ||
                !in_image(cand.cvar3_addr))
                continue;
            if (entry != 0 && entry != cal_start)
                return false;
            entry = cal_start;
            layout = cand;
        }
        return true;
    };

    for (std::size_t s = 0; s + kNeedleLen <= rdata_size; ++s) {
        if (std::memcmp(rdata_bytes + s, kNeedle, kNeedleLen) != 0)
            continue;
        if (s > 0 && rdata_bytes[s - 1] != 0)
            continue;
        const std::uintptr_t str_addr = rdata + s;
        for (std::size_t i = 0; i + 7 <= text_size; ++i) {
            if ((text_bytes[i] == 0x48 || text_bytes[i] == 0x4C) && text_bytes[i + 1] == 0x8D &&
                (text_bytes[i + 2] & 0xC7) == 0x05) {
                std::int32_t disp = 0;
                std::memcpy(&disp, text_bytes + i + 3, 4);
                const auto target = static_cast<std::uintptr_t>(
                    static_cast<std::intptr_t>(text + i + 7) + static_cast<std::intptr_t>(disp));
                if (target != str_addr)
                    continue;
                const std::size_t back = i > 16 ? i - 16 : 0;
                for (std::size_t k = i; k >= back + 5; --k) {
                    if (text_bytes[k - 5] != 0xE8)
                        continue;
                    std::int32_t cdisp = 0;
                    std::memcpy(&cdisp, text_bytes + k - 4, 4);
                    const auto call_target = static_cast<std::uintptr_t>(
                        static_cast<std::intptr_t>(text + k) + static_cast<std::intptr_t>(cdisp));
                    if (in_text(call_target) && !inspect_clock_string_fn(call_target)) {
                        entry = 0;
                        layout = {};
                        return false;
                    }
                }
            }
        }
    }
    return entry != 0;
}

static void install_match_clock_guard(HMODULE client) noexcept {
    if (gMatchClockGuardInstalled)
        return;
    std::uintptr_t entry = 0;
    dolly::GameClockSecondsLayout layout{};
    if (!locate_game_clock_seconds(client, entry, layout))
        return;
    gMatchClockLayout = layout;
    auto target = reinterpret_cast<void*>(entry);
    if (MH_CreateHook(target, reinterpret_cast<void*>(get_game_clock_seconds_hook),
                      reinterpret_cast<void**>(&gOriginalGetGameClockSeconds)) != MH_OK ||
        !gOriginalGetGameClockSeconds || MH_EnableHook(target) != MH_OK) {
        gOriginalGetGameClockSeconds = nullptr;
        gMatchClockLayout = {};
        return;
    }
    gMatchClockGuardInstalled = true;
}
