#include "dolly_panorama_clock.hpp"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace {
void require(bool condition, const char* msg) {
    if (!condition) {
        std::fprintf(stderr, "panorama_clock_tests FAILED: %s\n", msg);
        std::exit(1);
    }
}
bool near(double a, double b, double eps = 1e-6) {
    return std::fabs(a - b) <= eps;
}
}  // namespace

int main() {
    using dolly::panorama_clock::ClockState;

    // 1. Outside fixed-step recording, clock passes through real wall-clock time.
    ClockState c{};
    require(near(c.sample(100.0), 100.0), "pass-through initial");
    require(near(c.sample(100.25), 100.25), "pass-through advance");
    require(!c.needs_floor(100.25), "no floor needed outside fixed-step");

    // 2. 60 FPS 1x fixed-step recording rendering 5x slower than real time (12 real FPS):
    //    60 rendered frames take 5.0 wall-clock seconds, yet Panorama advances exactly 1.000 s.
    const double dt60 = ClockState::compute_frame_dt(60.0, 60, 1);
    require(near(dt60, 1.0 / 60.0), "dt60 mismatch");
    double wall = 100.25;
    const double first_wall = wall + 1.0 / 12.0;
    for (int f = 0; f < 60; ++f) {
        wall += 1.0 / 12.0;  // 83.3 ms real wall time per rendered frame
        c.step_fixed_frame(wall, dt60);
        // Multiple Plat_FloatTime() calls within the same frame see the exact same latched value.
        const double t_a = c.sample(wall);
        const double t_b = c.sample(wall + 0.04);
        require(near(t_a, t_b, 1e-12), "intra-frame clock drifted");
    }
    require(near(c.sample(wall), first_wall + 1.0, 1e-5), "60 frames must advance Panorama by exactly 1.0 s");

    // Stopping fixed-step returns seamlessly to monotonic wall time (wall = 105.25 > 101.25).
    c.end_fixed_step(wall);
    require(!c.active, "should be inactive after end_fixed_step");
    require(near(c.sample(wall), wall, 1e-6), "post-stop should return real wall time");

    // 3. 300 FPS 1x fixed-step recording (or 60 FPS 0.2x slow-mo: host_framerate = 300):
    //    300 frames advance Panorama by exactly 1.000 s regardless of wall speed.
    const double dt300 = ClockState::compute_frame_dt(300.0, 300, 1);
    require(near(dt300, 1.0 / 300.0), "dt300 mismatch");
    const double start300 = wall + 0.001;
    for (int f = 0; f < 300; ++f) {
        wall += 0.001;  // Faster than real-time! (300 frames in 0.3 s real wall time)
        c.step_fixed_frame(wall, dt300);
    }
    require(near(c.sample(wall), start300 + 1.0, 1e-5), "300 frames must advance by 1.0 s");

    // Even when GPU rendered faster than real time (virtual > wall), stopping NEVER jumps backward.
    const double v_end = c.sample(wall);
    c.end_fixed_step(wall);
    require(c.needs_floor(wall), "monotonic floor must hold until wall catches up");
    require(near(c.sample(wall), v_end, 1e-6), "must not jump backward after fast render");
    require(near(c.sample(v_end + 0.5), v_end + 0.5, 1e-6), "resumes real wall time once caught up");
    require(!c.needs_floor(v_end + 0.5), "floor releases once real catches up");

    // 4. Fallback when host_framerate is unavailable uses video_fps * shutter_sub_steps.
    require(near(ClockState::compute_frame_dt(0.0, 60, 8), 1.0 / 480.0), "shutter fallback dt");
    require(near(ClockState::compute_frame_dt(std::numeric_limits<double>::quiet_NaN(), 120, 1),
                 1.0 / 120.0),
            "NaN host_framerate fallback dt");

    std::puts("panorama_clock_tests: PASSED");
    return 0;
}
