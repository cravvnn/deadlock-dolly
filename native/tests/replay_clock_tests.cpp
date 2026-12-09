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

    std::puts("Replay tick and render-fraction clock passed.");
}
