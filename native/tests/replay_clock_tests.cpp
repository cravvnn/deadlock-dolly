#include "dolly_replay_clock.hpp"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <initializer_list>

static void require(bool okay) {
    if (!okay) {
        std::fputs("Replay clock regression failed.\n", stderr);
        std::exit(1);
    }
}
int main() {
    using dolly::replay_view_time;
    double a = 0, b = 0;
    // A two-tick packet boundary must not create the observed short/long pair.
    require(replay_view_time(50718, .9372723, 1.0 / 64, a));
    require(replay_view_time(50720, .003939043, 1.0 / 64, b));
    require(std::abs(b - a - 1.0 / 60) < 1e-8);
    // Case03: an absolute float curtime at tick17920 loses 8.138us
    // on the very first 30FPS step. Keep the measured fractional field
    // as float, but combine it with the integer tick in double precision.
    const float absolute_start = 280.0f;
    const float absolute_next = static_cast<float>(280.0 + 1.0 / 30);
    require(std::abs(double(absolute_next - absolute_start) - 1.0 / 30) > 1e-6);
    for (std::int32_t start_tick : {17920, 50705}) {
        require(replay_view_time(start_tick, 0, 1.0 / 64, a));
        for (int frame = 1; frame <= 1000; ++frame) {
            const double ticks = start_tick + frame * 64.0 / 30;
            const auto whole = static_cast<std::int32_t>(std::floor(ticks));
            const float observed_fraction = static_cast<float>(ticks - whole);
            require(replay_view_time(whole, observed_fraction, 1.0 / 64, b));
            require(std::abs((b - a) - frame / 30.0) < 1e-8);
        }
    }
    // Render rates and slow motion remain independent of replay tick rate.
    for (double speed : {.05, .5, 1.0, 4.0}) {
        for (double fps : {30.0, 60.0, 120.0, 300.0, 600.0}) {
            const double start = 50705.375;
            double previous = 0;
            require(replay_view_time(50705, .375, 1.0 / 64, previous));
            for (int frame = 1; frame <= 1000; ++frame) {
                const double ticks = start + frame * speed * 64 / fps;
                const auto whole = static_cast<std::int32_t>(std::floor(ticks));
                double current = 0;
                require(replay_view_time(whole, ticks - whole, 1.0 / 64, current));
                require(std::abs(current - previous - speed / fps) < 1e-10);
                previous = current;
            }
        }
    }
    require(replay_view_time(0, 0, 1.0 / 64, a) && a == 0);
    require(!replay_view_time(-1, 0, 1.0 / 64, a));
    require(!replay_view_time(1, -.001, 1.0 / 64, a));
    require(!replay_view_time(1, 1.001, 1.0 / 64, a));
    require(!replay_view_time(1, std::numeric_limits<double>::quiet_NaN(), 1.0 / 64, a));
    require(!replay_view_time(1, 0, 0, a));
    require(!replay_view_time(1, 0, std::numeric_limits<double>::infinity(), a));

    // ApplyClockDrift demo 1-tick backstep guard.
    using dolly::ApplyClockDriftLayout;
    using dolly::parse_apply_clock_drift_layout;
    using dolly::suppress_demo_clock_backstep;
    require(suppress_demo_clock_backstep(true, false, false, 171099, 1, 171099, 0));
    require(suppress_demo_clock_backstep(true, false, false, 171099, 1, 171099, 5));
    require(suppress_demo_clock_backstep(true, false, false, 93941, 2, 93942, 0));
    require(suppress_demo_clock_backstep(true, false, false, 93938, 3, 93940, 0));
    require(!suppress_demo_clock_backstep(false, false, false, 171099, 1, 171099, 0));
    require(!suppress_demo_clock_backstep(true, true, false, 171099, 1, 171099, 0));
    require(!suppress_demo_clock_backstep(true, false, true, 171099, 1, 171099, 0));
    require(!suppress_demo_clock_backstep(true, false, false, 0, 1, 0, 0));
    require(!suppress_demo_clock_backstep(true, false, false, 171099, 0, 171098, 0));
    require(!suppress_demo_clock_backstep(true, false, false, 171099, 9, 171107, 0));
    require(!suppress_demo_clock_backstep(true, false, false, 171099, 2, 171099, 0));
    require(!suppress_demo_clock_backstep(true, false, false, 171099, 1, 171100, 0));
    require(!suppress_demo_clock_backstep(true, false, false, 171099, 1, 171098, 0));
    require(!suppress_demo_clock_backstep(true, false, false, 171099, 1, 171099, -1));

    // Synthetic ApplyClockDrift body matching engine2.dll's instruction encodings.
    unsigned char body[160]{};
    auto put_u32 = [&body](std::size_t at, std::uint32_t v) { std::memcpy(body + at, &v, 4); };
    // Prologue: 44 8B B1 <0x3A4>
    body[8] = 0x44; body[9] = 0x8B; body[10] = 0xB1; put_u32(11, 0x3A4);
    // Force-slam check + reset: 83 BB <0x2CAF24> 00 ... C7 83 <0x2CAF24> 00 00 00 00
    body[40] = 0x83; body[41] = 0xBB; put_u32(42, 0x2CAF24); body[46] = 0x00;
    body[52] = 0xC7; body[53] = 0x83; put_u32(54, 0x2CAF24); put_u32(58, 0);
    // Log server_tick load right before xref at 96: 44 8B 8B <0x3A4>
    body[89] = 0x44; body[90] = 0x8B; body[91] = 0x8B; put_u32(92, 0x3A4);
    // Epilogue clamp after xref: 39 BB <0x2C356C> 7E 06 89 BB <0x2C356C>
    body[130] = 0x39; body[131] = 0xBB; put_u32(132, 0x2C356C);
    body[136] = 0x7E; body[137] = 0x06;
    body[138] = 0x89; body[139] = 0xBB; put_u32(140, 0x2C356C);

    ApplyClockDriftLayout layout{};
    require(parse_apply_clock_drift_layout(body, sizeof(body), 96, layout));
    require(layout.server_tick_offset == 0x3A4);
    require(layout.force_slam_offset == 0x2CAF24);
    require(layout.clamp_offset == 0x2C356C);

    // Mismatched server_tick offset must reject.
    put_u32(92, 0x3A8);
    require(!parse_apply_clock_drift_layout(body, sizeof(body), 96, layout));
    put_u32(92, 0x3A4);

    // Mismatched epilogue clamp offset must reject.
    put_u32(140, 0x2C3570);
    require(!parse_apply_clock_drift_layout(body, sizeof(body), 96, layout));
    put_u32(140, 0x2C356C);

    // Mismatched force-slam reset offset must reject.
    put_u32(54, 0x2CAF28);
    require(!parse_apply_clock_drift_layout(body, sizeof(body), 96, layout));

    // C_CitadelGameRules::GetGameClockSeconds parser (exact Deadlock build 6916 bytes).
    using dolly::GameClockSecondsLayout;
    using dolly::MatchClockIdleCache;
    using dolly::match_clock_can_reuse_idle;
    using dolly::parse_game_clock_seconds_layout;
    unsigned char clock_fn[] = {
        0x40, 0x53, 0x48, 0x83, 0xEC, 0x40, 0x83, 0x79, 0x74, 0x06, 0x48, 0x8B, 0xD9, 0x7D, 0x09,
        0x0F, 0x57, 0xC0, 0x48, 0x83, 0xC4, 0x40, 0x5B, 0xC3, 0x48, 0x8B, 0x0D, 0x81, 0x3A, 0x78,
        0x03, 0x48, 0x8B, 0x01, 0xFF, 0x90, 0x50, 0x01, 0x00, 0x00, 0x84, 0xC0, 0x74, 0x3A, 0x48,
        0x8B, 0x0D, 0x6D, 0x3A, 0x78, 0x03, 0x48, 0x8B, 0x01, 0xFF, 0x90, 0x80, 0x01, 0x00, 0x00,
        0x84, 0xC0, 0x75, 0x26, 0x48, 0x8B, 0x0D, 0x59, 0x3A, 0x78, 0x03, 0x48, 0x8B, 0x01, 0xFF,
        0x90, 0x50, 0x02, 0x00, 0x00, 0x48, 0x8B, 0x0D, 0x79, 0xCA, 0xD3, 0x02, 0x45, 0x33, 0xC0,
        0x8B, 0xD0, 0x48, 0x83, 0xC4, 0x40, 0x5B, 0xE9, 0x4A, 0x03, 0x21, 0x01, 0x0F, 0x29, 0x74,
        0x24, 0x30, 0x48, 0x8D, 0x0D, 0x46, 0xCE, 0x15, 0x03, 0x0F, 0x29, 0x7C, 0x24, 0x20, 0xE8,
        0xD4, 0x90, 0xAD, 0xFF, 0x48, 0x8B, 0x05, 0x2D, 0xD0, 0x15, 0x03, 0x0F, 0x28, 0xF8, 0x0F,
        0x57, 0xF6, 0x80, 0x78, 0x58, 0x00, 0x74, 0x18, 0x83, 0xBB, 0xAC, 0x00, 0x00, 0x00, 0x01,
        0x75, 0x0F, 0x48, 0x8D, 0x0D, 0xF9, 0xCF, 0x15, 0x03, 0xE8, 0xAC, 0x90, 0xAD, 0xFF, 0x0F,
        0x28, 0xF0, 0x45, 0x33, 0xC0, 0x48, 0x8D, 0x54, 0x24, 0x50, 0x48, 0x8B, 0xCB, 0xE8, 0x39,
        0x53, 0x24, 0x01, 0x48, 0x8D, 0x53, 0x60, 0x48, 0x8B, 0xC8, 0xE8, 0xED, 0x17, 0xAC, 0xFF,
        0xF3, 0x0F, 0x58, 0xC7, 0x0F, 0x28, 0x7C, 0x24, 0x20, 0xF3, 0x0F, 0x5C, 0xC6, 0x0F, 0x28,
        0x74, 0x24, 0x30, 0x48, 0x83, 0xC4, 0x40, 0x5B, 0xC3,
    };
    constexpr std::uintptr_t kBase = 0x180000000ull;
    constexpr std::uintptr_t kFn = kBase + 0x78DE90ull;
    GameClockSecondsLayout clock_layout{};
    require(parse_game_clock_seconds_layout(clock_fn, sizeof(clock_fn), kFn, clock_layout));
    require(clock_layout.game_state_offset == 0x74);
    require(clock_layout.game_state_min == 6);
    require(clock_layout.game_mode_offset == 0xAC);
    require(clock_layout.game_start_offset == 0x60);
    require(clock_layout.cvar_bool_offset == 0x58);
    require(clock_layout.get_playback_tick_vtable_offset == 0x250);
    require(clock_layout.engine_client_ptr_addr == kBase + 0x3F11930ull);
    require(clock_layout.cvar1_addr == kBase + 0x38EAD48ull);
    require(clock_layout.cvar2_ptr_addr == kBase + 0x38EAF40ull);
    require(clock_layout.cvar3_addr == kBase + 0x38EAF28ull);
    require(clock_layout.get_cvar_float_fn == kBase + 0x266FE0ull);
    require(clock_layout.get_curtime_fn == kBase + 0x19D3280ull);
    require(clock_layout.sub_gametime_fn == kBase + 0x24F740ull);

    // Mismatched engine_client global across vtable calls must reject.
    clock_fn[47] ^= 0x01;
    require(!parse_game_clock_seconds_layout(clock_fn, sizeof(clock_fn), kFn, clock_layout));
    clock_fn[47] ^= 0x01;

    // Mismatched je/jne non-demo target must reject.
    clock_fn[63] = 0x20;
    require(!parse_game_clock_seconds_layout(clock_fn, sizeof(clock_fn), kFn, clock_layout));
    clock_fn[63] = 0x26;

    // Missing tail jmp before non-demo target must reject.
    clock_fn[97] = 0x90;
    require(!parse_game_clock_seconds_layout(clock_fn, sizeof(clock_fn), kFn, clock_layout));
    clock_fn[97] = 0xE9;

    // Mismatched Street Brawl CVar helper call must reject.
    clock_fn[160] ^= 0x01;
    require(!parse_game_clock_seconds_layout(clock_fn, sizeof(clock_fn), kFn, clock_layout));
    clock_fn[160] ^= 0x01;

    // Idle freeze cache: reuses on matching un-resynced idle ticks, invalidates on any move.
    const MatchClockIdleCache cache{true, 60000u, 7u, 7, 1234.5f, 847.375f};
    require(match_clock_can_reuse_idle(cache, true, 60000u, 7u, 7, 1234.5f));
    require(!match_clock_can_reuse_idle(cache, false, 60000u, 7u, 7, 1234.5f));
    require(!match_clock_can_reuse_idle(cache, true, 60001u, 7u, 7, 1234.5f));
    require(!match_clock_can_reuse_idle(cache, true, 60000u, 8u, 7, 1234.5f));
    require(!match_clock_can_reuse_idle(cache, true, 60000u, 7u, 8, 1234.5f));
    require(!match_clock_can_reuse_idle(cache, true, 60000u, 7u, 7, 1235.5f));

    // Server-published Fast Replay match-clock anchor evaluator.
    using dolly::FastReplayClockAnchor;
    using dolly::evaluate_fast_replay_match_clock;
    constexpr std::uint32_t kValid = 1u << 0;
    constexpr std::uint32_t kPaused = 1u << 1;
    constexpr std::uint32_t kPreGame = 1u << 2;
    const FastReplayClockAnchor anchors[] = {
        {0u, 0.0f, kValid | kPreGame},
        {676u, 10.55f, kValid},
        {10000u, 156.25f, kValid | kPaused},
        {15767u, 156.25f, kValid},
        {25000u, 300.5f, kValid},
        {60000u, 847.375f, kValid},
    };
    float sec = 0.0f;
    bool pre = false;
    // Stub pre-claim (kNoTick) uses anchor 0.
    require(evaluate_fast_replay_match_clock(anchors, 6, 0xffffffffu, 1.0 / 64.0, kValid, kPaused,
                                             kPreGame, sec, pre) &&
            pre && sec == 0.0f);
    // Pre-game tick.
    require(evaluate_fast_replay_match_clock(anchors, 6, 50u, 1.0 / 64.0, kValid, kPaused,
                                             kPreGame, sec, pre) &&
            pre && sec == 0.0f);
    // Live tick before tactical pause.
    require(evaluate_fast_replay_match_clock(anchors, 6, 740u, 1.0 / 64.0, kValid, kPaused,
                                             kPreGame, sec, pre) &&
            !pre && std::abs(sec - 11.55f) < 1e-3f);
    // Mid-match tactical pause stays frozen regardless of replay_tick advancement.
    require(evaluate_fast_replay_match_clock(anchors, 6, 12500u, 1.0 / 64.0, kValid, kPaused,
                                             kPreGame, sec, pre) &&
            !pre && std::abs(sec - 156.25f) < 1e-3f);
    // Post-pause live tick compensates lead cleanly without ResetGamePausedTicks drift.
    require(evaluate_fast_replay_match_clock(anchors, 6, 25064u, 1.0 / 64.0, kValid, kPaused,
                                             kPreGame, sec, pre) &&
            !pre && std::abs(sec - 301.5f) < 1e-3f);
    // Seeked forward to 60000 and backward to 25000.
    require(evaluate_fast_replay_match_clock(anchors, 6, 60000u, 1.0 / 64.0, kValid, kPaused,
                                             kPreGame, sec, pre) &&
            !pre && std::abs(sec - 847.375f) < 1e-3f);
    require(evaluate_fast_replay_match_clock(anchors, 6, 25000u, 1.0 / 64.0, kValid, kPaused,
                                             kPreGame, sec, pre) &&
            !pre && std::abs(sec - 300.5f) < 1e-3f);

    std::puts("Replay tick and render-fraction clock passed.");
}
