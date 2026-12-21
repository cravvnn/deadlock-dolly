#pragma once
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace dolly {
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

// During Fast Replay, CDemoPlayer plays a monotonic synthetic stream over a stub .dem
// whose demo_tick counts Dolly session duration rather than match position.
// C_CitadelGameRules::GetGameClockSeconds checks IsPlayingDemo() && !IsHLTV() and maps
// engine->GetDemoPlaybackTick() through the stub's empty replay timeline, ignoring the
// rebased CCitadelGameRulesProxy state. Parsing GetGameClockSeconds recovers its live
// non-demo path (GetCurrentGameTime - m_flGameStartTime + dev offset - brawl offset).
struct GameClockSecondsLayout {
    std::uint32_t game_state_offset = 0;
    std::int32_t game_state_min = 0;
    std::uint32_t game_mode_offset = 0;
    std::uint32_t game_start_offset = 0;
    std::uint32_t cvar_bool_offset = 0;
    std::uint32_t get_playback_tick_vtable_offset = 0;
    std::uintptr_t engine_client_ptr_addr = 0;
    std::uintptr_t cvar1_addr = 0;
    std::uintptr_t cvar2_ptr_addr = 0;
    std::uintptr_t cvar3_addr = 0;
    std::uintptr_t get_cvar_float_fn = 0;
    std::uintptr_t get_curtime_fn = 0;
    std::uintptr_t sub_gametime_fn = 0;
};

struct MatchClockIdleCache {
    bool valid = false;
    std::uint32_t replay_tick = 0;
    std::uint32_t seek_seq = 0;
    std::int32_t game_state = 0;
    float game_start = 0.0f;
    float seconds = 0.0f;
};

// Reuse the last computed match clock across un-resynced Fast Replay idle keepalives
// (e.g. sitting at AtEnd or paused settle ticks) so curtime advancing without a game-rules
// resync never creeps the displayed match clock upward.
inline bool match_clock_can_reuse_idle(const MatchClockIdleCache& cache, bool is_idle,
                                       std::uint32_t replay_tick, std::uint32_t seek_seq,
                                       std::int32_t game_state, float game_start) noexcept {
    return is_idle && cache.valid && cache.replay_tick == replay_tick &&
           cache.seek_seq == seek_seq && cache.game_state == game_state &&
           cache.game_start == game_start;
}

struct FastReplayClockAnchor {
    std::uint32_t replay_tick = 0;
    float seconds = 0.0f;
    std::uint32_t flags = 0;
};

// Evaluate the source replay's exact match clock at `replay_tick` from the server-published
// anchor ring, avoiding client-side ResetGamePausedTicks() wipes on demo_resume.
inline bool evaluate_fast_replay_match_clock(const FastReplayClockAnchor* anchors,
                                             std::size_t count, std::uint32_t replay_tick,
                                             double tick_interval, std::uint32_t valid_flag,
                                             std::uint32_t paused_flag, std::uint32_t pregame_flag,
                                             float& base_seconds, bool& pregame) noexcept {
    base_seconds = 0.0f;
    pregame = false;
    if (!anchors || count == 0 || !std::isfinite(tick_interval) || tick_interval <= 0.001 ||
        tick_interval >= 0.2)
        return false;
    const FastReplayClockAnchor* best = nullptr;
    if (replay_tick == 0xffffffffu) {
        for (std::size_t i = 0; i < count; ++i) {
            if ((anchors[i].flags & valid_flag) != 0 && std::isfinite(anchors[i].seconds)) {
                best = &anchors[i];
                break;
            }
        }
        if (!best)
            return false;
        pregame = (best->flags & pregame_flag) != 0;
        base_seconds = pregame ? 0.0f : best->seconds;
        return true;
    }
    for (std::size_t i = 0; i < count; ++i) {
        const auto& a = anchors[i];
        if ((a.flags & valid_flag) == 0 || !std::isfinite(a.seconds))
            continue;
        if (a.replay_tick <= replay_tick && (!best || a.replay_tick >= best->replay_tick))
            best = &a;
    }
    if (!best) {
        std::uint64_t best_dist = ~std::uint64_t(0);
        for (std::size_t i = 0; i < count; ++i) {
            const auto& a = anchors[i];
            if ((a.flags & valid_flag) == 0 || !std::isfinite(a.seconds))
                continue;
            const std::uint64_t d = a.replay_tick > replay_tick
                                        ? std::uint64_t(a.replay_tick - replay_tick)
                                        : std::uint64_t(replay_tick - a.replay_tick);
            if (d < best_dist) {
                best_dist = d;
                best = &a;
            }
        }
    }
    if (!best)
        return false;
    if ((best->flags & pregame_flag) != 0) {
        pregame = true;
        base_seconds = 0.0f;
        return true;
    }
    if ((best->flags & paused_flag) != 0) {
        base_seconds = best->seconds;
        return true;
    }
    const double dt = static_cast<double>(static_cast<std::int64_t>(replay_tick) -
                                          static_cast<std::int64_t>(best->replay_tick)) *
                      tick_interval;
    const double sec = static_cast<double>(best->seconds) + dt;
    if (!std::isfinite(sec))
        return false;
    base_seconds = static_cast<float>(sec);
    return true;
}

inline bool parse_game_clock_seconds_layout(const unsigned char* body, std::size_t size,
                                            std::uintptr_t fn_addr,
                                            GameClockSecondsLayout& out) noexcept {
    out = {};
    if (!body || size < 128 || size > 1024 || !fn_addr)
        return false;
    auto read_u32 = [body](std::size_t at) noexcept {
        std::uint32_t v = 0;
        std::memcpy(&v, body + at, 4);
        return v;
    };
    auto read_i32 = [body](std::size_t at) noexcept {
        std::int32_t v = 0;
        std::memcpy(&v, body + at, 4);
        return v;
    };
    auto rip_target = [fn_addr, &read_i32](std::size_t at, std::size_t ins_len) noexcept {
        return static_cast<std::uintptr_t>(
            static_cast<std::intptr_t>(fn_addr + at + ins_len) +
            static_cast<std::intptr_t>(read_i32(at + ins_len - 4)));
    };
    auto parse_vcall = [body, size, &read_u32](std::size_t at, std::uint32_t& voff,
                                               std::size_t& next) noexcept -> bool {
        if (at + 3 <= size && body[at] == 0xFF && body[at + 1] == 0x50) {
            voff = body[at + 2];
            next = at + 3;
            return true;
        }
        if (at + 6 <= size && body[at] == 0xFF && body[at + 1] == 0x90) {
            voff = read_u32(at + 2);
            next = at + 6;
            return true;
        }
        return false;
    };
    auto parse_jcc = [body, size, &read_i32](std::size_t at, unsigned char short_op,
                                             unsigned char near_op, std::size_t& target,
                                             std::size_t& next) noexcept -> bool {
        if (at + 2 <= size && body[at] == short_op) {
            const auto rel = static_cast<std::int8_t>(body[at + 1]);
            const std::intptr_t dst = static_cast<std::intptr_t>(at + 2) + rel;
            if (dst < 0 || static_cast<std::size_t>(dst) >= size)
                return false;
            target = static_cast<std::size_t>(dst);
            next = at + 2;
            return true;
        }
        if (at + 6 <= size && body[at] == 0x0F && body[at + 1] == near_op) {
            const std::intptr_t dst = static_cast<std::intptr_t>(at + 6) + read_i32(at + 2);
            if (dst < 0 || static_cast<std::size_t>(dst) >= size)
                return false;
            target = static_cast<std::size_t>(dst);
            next = at + 6;
            return true;
        }
        return false;
    };

    // 1. Prologue game-state guard: cmp dword ptr [rcx + state_off], min -> xorps xmm0, xmm0 ... ret.
    std::uint32_t state_off = 0;
    std::int32_t state_min = 0;
    std::size_t after_ret = 0;
    const std::size_t pro_lim = size < 48 ? size : 48;
    for (std::size_t i = 0; i + 4 <= pro_lim; ++i) {
        std::size_t after_cmp = 0;
        std::uint32_t cand_off = 0;
        std::int32_t cand_min = 0;
        if (body[i] == 0x83 && body[i + 1] == 0x79) {
            cand_off = body[i + 2];
            cand_min = static_cast<std::int8_t>(body[i + 3]);
            after_cmp = i + 4;
        } else if (i + 7 <= pro_lim && body[i] == 0x83 && body[i + 1] == 0xB9) {
            cand_off = read_u32(i + 2);
            cand_min = static_cast<std::int8_t>(body[i + 6]);
            after_cmp = i + 7;
        } else {
            continue;
        }
        if (cand_off == 0 || cand_min < 1 || cand_min > 16)
            continue;
        const std::size_t lim = after_cmp + 24 < size ? after_cmp + 24 : size;
        bool saw_xorps = false;
        for (std::size_t j = after_cmp; j < lim; ++j) {
            if (j + 3 <= lim && body[j] == 0x0F && body[j + 1] == 0x57 && body[j + 2] == 0xC0)
                saw_xorps = true;
            if (saw_xorps && body[j] == 0xC3) {
                state_off = cand_off;
                state_min = cand_min;
                after_ret = j + 1;
                break;
            }
        }
        if (after_ret)
            break;
    }
    if (!after_ret)
        return false;

    // 2. Demo branch: IsPlayingDemo -> je non_demo; IsHLTV -> jne non_demo; GetDemoPlaybackTick -> jmp.
    std::uintptr_t eng_ptr = 0;
    std::uint32_t tick_voff = 0;
    std::size_t non_demo = 0;
    for (std::size_t i = after_ret; i + 20 <= size; ++i) {
        if (!(body[i] == 0x48 && body[i + 1] == 0x8B && body[i + 2] == 0x0D &&
              body[i + 7] == 0x48 && body[i + 8] == 0x8B && body[i + 9] == 0x01))
            continue;
        const std::uintptr_t eng1 = rip_target(i, 7);
        std::uint32_t v1 = 0;
        std::size_t p1 = 0;
        if (!parse_vcall(i + 10, v1, p1) || p1 + 4 > size ||
            body[p1] != 0x84 || body[p1 + 1] != 0xC0)
            continue;
        std::size_t nd1 = 0, p2 = 0;
        if (!parse_jcc(p1 + 2, 0x74, 0x84, nd1, p2) || p2 + 16 > size)
            continue;
        if (!(body[p2] == 0x48 && body[p2 + 1] == 0x8B && body[p2 + 2] == 0x0D &&
              body[p2 + 7] == 0x48 && body[p2 + 8] == 0x8B && body[p2 + 9] == 0x01) ||
            rip_target(p2, 7) != eng1)
            continue;
        std::uint32_t v2 = 0;
        std::size_t p3 = 0;
        if (!parse_vcall(p2 + 10, v2, p3) || v2 == v1 || p3 + 4 > size ||
            body[p3] != 0x84 || body[p3 + 1] != 0xC0)
            continue;
        std::size_t nd2 = 0, p4 = 0;
        if (!parse_jcc(p3 + 2, 0x75, 0x85, nd2, p4) || nd2 != nd1 || p4 + 16 > nd1)
            continue;
        if (!(body[p4] == 0x48 && body[p4 + 1] == 0x8B && body[p4 + 2] == 0x0D &&
              body[p4 + 7] == 0x48 && body[p4 + 8] == 0x8B && body[p4 + 9] == 0x01) ||
            rip_target(p4, 7) != eng1)
            continue;
        std::uint32_t v3 = 0;
        std::size_t p5 = 0;
        if (!parse_vcall(p4 + 10, v3, p5) || v3 == v1 || v3 == v2 || nd1 < p5 + 5)
            continue;
        if (body[nd1 - 5] != 0xE9)
            continue;
        eng_ptr = eng1;
        tick_voff = v3;
        non_demo = nd1;
        break;
    }
    if (!non_demo || size - non_demo < 64)
        return false;

    // 3. Non-demo branch: cvar1 float, optional Street Brawl cvar3, GetCurrentGameTime, m_flGameStartTime.
    std::uintptr_t cvar1 = 0, cvar2 = 0, cvar3 = 0, cvar_fn = 0;
    std::uint32_t cvar_bool_off = 0, mode_off = 0;
    std::size_t pos = non_demo;
    std::size_t after_cvar1_call = 0;
    for (std::size_t i = pos; i + 12 <= size; ++i) {
        if (body[i] == 0x48 && body[i + 1] == 0x8D && body[i + 2] == 0x0D) {
            const std::uintptr_t cand_cvar1 = rip_target(i, 7);
            const std::size_t lim = i + 24 < size ? i + 24 : size;
            for (std::size_t j = i + 7; j + 5 <= lim; ++j) {
                if (body[j] == 0xE8) {
                    cvar1 = cand_cvar1;
                    cvar_fn = rip_target(j, 5);
                    after_cvar1_call = j + 5;
                    break;
                }
            }
            if (after_cvar1_call)
                break;
        }
    }
    if (!after_cvar1_call || !cvar1 || !cvar_fn)
        return false;

    std::size_t skip_brawl = 0;
    for (std::size_t i = after_cvar1_call; i + 14 <= size; ++i) {
        if (!(body[i] == 0x48 && body[i + 1] == 0x8B && body[i + 2] == 0x05))
            continue;
        const std::uintptr_t cand_cvar2 = rip_target(i, 7);
        const std::size_t lim = i + 28 < size ? i + 28 : size;
        for (std::size_t j = i + 7; j + 4 <= lim; ++j) {
            std::uint32_t bool_off = 0;
            std::size_t after_cmp = 0;
            if (body[j] == 0x80 && body[j + 1] == 0x78 && body[j + 3] == 0x00) {
                bool_off = body[j + 2];
                after_cmp = j + 4;
            } else if (j + 7 <= lim && body[j] == 0x80 && body[j + 1] == 0xB8 &&
                       body[j + 6] == 0x00) {
                bool_off = read_u32(j + 2);
                after_cmp = j + 7;
            } else {
                continue;
            }
            std::size_t je_target = 0, je_next = 0;
            if (bool_off && parse_jcc(after_cmp, 0x74, 0x84, je_target, je_next) &&
                je_target > je_next) {
                cvar2 = cand_cvar2;
                cvar_bool_off = bool_off;
                skip_brawl = je_target;
                pos = je_next;
                break;
            }
        }
        if (skip_brawl)
            break;
    }
    if (!skip_brawl || !cvar2)
        return false;

    for (std::size_t i = pos; i + 4 <= skip_brawl; ++i) {
        std::uint32_t cand_mode = 0;
        std::size_t after_cmp = 0;
        if (body[i] == 0x83 && body[i + 1] == 0x7B && body[i + 3] == 0x01) {
            cand_mode = body[i + 2];
            after_cmp = i + 4;
        } else if (i + 7 <= skip_brawl && body[i] == 0x83 && body[i + 1] == 0xBB &&
                   body[i + 6] == 0x01) {
            cand_mode = read_u32(i + 2);
            after_cmp = i + 7;
        } else {
            continue;
        }
        std::size_t jne_target = 0, jne_next = 0;
        if (cand_mode && parse_jcc(after_cmp, 0x75, 0x85, jne_target, jne_next) &&
            jne_target == skip_brawl) {
            mode_off = cand_mode;
            for (std::size_t k = jne_next; k + 12 <= skip_brawl; ++k) {
                if (body[k] == 0x48 && body[k + 1] == 0x8D && body[k + 2] == 0x0D &&
                    body[k + 7] == 0xE8 && rip_target(k + 7, 5) == cvar_fn) {
                    cvar3 = rip_target(k, 7);
                    break;
                }
            }
            break;
        }
    }
    if (!mode_off || !cvar3)
        return false;

    std::uintptr_t curtime_fn = 0, sub_fn = 0;
    std::uint32_t start_off = 0;
    bool saw_addss = false, saw_subss = false;
    for (std::size_t i = skip_brawl; i + 16 <= size; ++i) {
        if (!(body[i] == 0x45 && (body[i + 1] == 0x33 || body[i + 1] == 0x31) &&
              body[i + 2] == 0xC0))
            continue;
        const std::size_t lim = i + 20 < size ? i + 20 : size;
        for (std::size_t j = i + 3; j + 8 <= lim; ++j) {
            if (body[j] == 0x48 && body[j + 1] == 0x8B && body[j + 2] == 0xCB &&
                body[j + 3] == 0xE8) {
                curtime_fn = rip_target(j + 3, 5);
                const std::size_t p = j + 8;
                std::size_t after_lea = 0;
                if (p + 4 <= size && body[p] == 0x48 && body[p + 1] == 0x8D &&
                    body[p + 2] == 0x53) {
                    start_off = body[p + 3];
                    after_lea = p + 4;
                } else if (p + 7 <= size && body[p] == 0x48 && body[p + 1] == 0x8D &&
                           body[p + 2] == 0x93) {
                    start_off = read_u32(p + 3);
                    after_lea = p + 7;
                }
                if (start_off && after_lea + 8 <= size && body[after_lea] == 0x48 &&
                    body[after_lea + 1] == 0x8B && body[after_lea + 2] == 0xC8 &&
                    body[after_lea + 3] == 0xE8) {
                    sub_fn = rip_target(after_lea + 3, 5);
                    for (std::size_t k = after_lea + 8; k + 3 <= size; ++k) {
                        if (body[k] == 0xF3 && body[k + 1] == 0x0F && body[k + 2] == 0x58)
                            saw_addss = true;
                        if (body[k] == 0xF3 && body[k + 1] == 0x0F && body[k + 2] == 0x5C)
                            saw_subss = true;
                    }
                }
                break;
            }
        }
        if (sub_fn)
            break;
    }
    if (!curtime_fn || !sub_fn || !start_off || !saw_addss || !saw_subss)
        return false;

    out.game_state_offset = state_off;
    out.game_state_min = state_min;
    out.game_mode_offset = mode_off;
    out.game_start_offset = start_off;
    out.cvar_bool_offset = cvar_bool_off;
    out.get_playback_tick_vtable_offset = tick_voff;
    out.engine_client_ptr_addr = eng_ptr;
    out.cvar1_addr = cvar1;
    out.cvar2_ptr_addr = cvar2;
    out.cvar3_addr = cvar3;
    out.get_cvar_float_fn = cvar_fn;
    out.get_curtime_fn = curtime_fn;
    out.sub_gametime_fn = sub_fn;
    return true;
}
}
