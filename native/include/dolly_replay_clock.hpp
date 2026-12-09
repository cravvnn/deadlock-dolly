#pragma once
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace dolly {
// The replay tick and its render fraction share the playback clock. Client
// curtime can be corrected by simulation and is not a continuous camera clock.
inline bool replay_view_time(std::int32_t tick, double fraction, double interval,
                             double& time) noexcept {
    if (tick < 0 || !std::isfinite(fraction) || fraction < 0 || fraction > 1 ||
        !std::isfinite(interval) || interval < .001 || interval > .2)
        return false;
    time = (double(tick) + fraction) * interval;
    return true;
}

// During demo playback, CNetworkGameClient::ApplyClockDrift forces a hard slam
// to (server_tick - sim_ticks) even when drift is zero. Whenever a frame
// advances across a 64 Hz tick boundary while CDemoPlayer is 1 tick behind the
// client's predicted tick (e.g. every 15 frames at host_framerate 120 or 60,
// every 8 frames at 30 FPS, or in slow-motion when frame time exceeds 0.5
// ticks), server_tick == client_tick + sim_ticks - 1, so the slam pulls the
// client clock backwards by 1 tick for one frame and leaps forward on the next.
inline bool suppress_demo_clock_backstep(bool playing, bool paused, bool seeking,
                                         std::int32_t client_tick, std::int32_t sim_ticks,
                                         std::int32_t server_tick,
                                         std::int32_t force_slam) noexcept {
    return playing && !paused && !seeking && client_tick > 0 && sim_ticks >= 1 &&
           sim_ticks <= 8 && force_slam >= 0 &&
           static_cast<std::int64_t>(server_tick) ==
               static_cast<std::int64_t>(client_tick) + sim_ticks - 1;
}

struct ApplyClockDriftLayout {
    std::uint32_t server_tick_offset = 0;
    std::uint32_t force_slam_offset = 0;
    std::uint32_t clamp_offset = 0;
};

// Extract the CNetworkGameClient field offsets directly from the compiled
// ApplyClockDrift body bounded by [0, size) with the log-string LEA at xref_off.
inline bool parse_apply_clock_drift_layout(const unsigned char* body, std::size_t size,
                                           std::size_t xref_off,
                                           ApplyClockDriftLayout& out) noexcept {
    out = {};
    if (!body || size < 64 || xref_off < 16 || xref_off + 16 > size)
        return false;
    auto read_u32 = [body](std::size_t at) noexcept {
        std::uint32_t v = 0;
        std::memcpy(&v, body + at, 4);
        return v;
    };
    // 1. Server tick offset: 44 8B B1 <off32> near prologue AND 44 8B 8B <off32> before xref.
    std::uint32_t srv_pro = 0;
    bool have_pro = false;
    for (std::size_t i = 0; i + 7 <= xref_off; ++i) {
        if (body[i] == 0x44 && body[i + 1] == 0x8B && body[i + 2] == 0xB1) {
            srv_pro = read_u32(i + 3);
            have_pro = true;
            break;
        }
    }
    std::uint32_t srv_log = 0;
    bool have_log = false;
    const std::size_t log_start = xref_off > 32 ? xref_off - 32 : 0;
    for (std::size_t i = log_start; i + 7 <= xref_off; ++i) {
        if (body[i] == 0x44 && body[i + 1] == 0x8B && body[i + 2] == 0x8B) {
            srv_log = read_u32(i + 3);
            have_log = true;
        }
    }
    if (!have_pro || !have_log || srv_pro == 0 || srv_pro != srv_log)
        return false;

    // 2. Force-slam counter: 83 BB <off32> 00 followed within 40 bytes by C7 83 <same> 00 00 00 00.
    std::uint32_t force_off = 0;
    bool have_force = false;
    for (std::size_t i = 0; i + 7 <= xref_off; ++i) {
        if (body[i] == 0x83 && body[i + 1] == 0xBB && body[i + 6] == 0x00) {
            const std::uint32_t cand = read_u32(i + 2);
            const std::size_t lim = (i + 40 < xref_off) ? i + 40 : xref_off;
            for (std::size_t j = i + 7; j + 10 <= lim; ++j) {
                if (body[j] == 0xC7 && body[j + 1] == 0x83 && read_u32(j + 2) == cand &&
                    read_u32(j + 6) == 0) {
                    if (have_force && force_off != cand)
                        return false;
                    force_off = cand;
                    have_force = true;
                    break;
                }
            }
        }
    }
    if (!have_force || force_off == 0)
        return false;

    // 3. Epilogue high-water clamp: 39 BB <off32> 7E 06 89 BB <same off32> after xref.
    std::uint32_t clamp_off = 0;
    bool have_clamp = false;
    for (std::size_t i = xref_off; i + 14 <= size; ++i) {
        if (body[i] == 0x39 && body[i + 1] == 0xBB && body[i + 6] == 0x7E &&
            body[i + 7] == 0x06 && body[i + 8] == 0x89 && body[i + 9] == 0xBB) {
            const std::uint32_t a = read_u32(i + 2);
            const std::uint32_t b = read_u32(i + 10);
            if (a != 0 && a == b) {
                if (have_clamp && clamp_off != a)
                    return false;
                clamp_off = a;
                have_clamp = true;
            }
        }
    }
    if (!have_clamp)
        return false;

    out.server_tick_offset = srv_pro;
    out.force_slam_offset = force_off;
    out.clamp_offset = clamp_off;
    return true;
}
}
