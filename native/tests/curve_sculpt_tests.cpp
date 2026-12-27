#include "dolly_curve_sculpt.hpp"
#include "dolly_anim_layers.hpp"

#include <cmath>
#include <cstdio>
#include <vector>

using namespace dolly;
using namespace dolly::curve_sculpt;

namespace {

int g_failures = 0;

void check(bool cond, const char* msg) {
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++g_failures;
    }
}

bool near(float a, float b, float eps = 1e-2f) {
    return std::fabs(a - b) <= eps;
}

void test_feather_weights() {
    for (int f = 0; f < int(FalloffKind::Count); ++f) {
        FeatherWindow w{1.0, 2.0, 4.0, 5.0, FalloffKind(f)};
        check(near(feather_weight(0.5, w), 0.0f, 1e-5f), "outside left is 0");
        check(near(feather_weight(1.0, w), 0.0f, 1e-5f), "at t0 is 0");
        check(near(feather_weight(2.0, w), 1.0f, 1e-5f), "at t1 is 1");
        check(near(feather_weight(3.0, w), 1.0f, 1e-5f), "core plateau is 1");
        check(near(feather_weight(4.0, w), 1.0f, 1e-5f), "at t2 is 1");
        check(near(feather_weight(5.0, w), 0.0f, 1e-5f), "at t3 is 0");
        check(near(feather_weight(6.0, w), 0.0f, 1e-5f), "outside right is 0");
        const float mid = feather_weight(1.5, w);
        check(mid > 0.0f && mid < 1.0f, "ramp midpoint strictly in (0,1)");
    }
    FeatherWindow lin{0.0, 1.0, 2.0, 3.0, FalloffKind::Linear};
    check(near(feather_weight(0.5, lin), 0.5f, 1e-4f), "linear midpoint is 0.5");
}

void test_euler_unwrap() {
    std::vector<std::array<float, 3>> eulers = {
        {0.0f, 170.0f, 0.0f},
        {0.0f, -175.0f, 0.0f},
        {0.0f, -160.0f, 0.0f},
    };
    unwrap_euler_deg(eulers);
    check(near(eulers[0][1], 170.0f), "first sample kept");
    check(near(eulers[1][1], 185.0f), "unwrapped across +180");
    check(near(eulers[2][1], 200.0f), "continuous past +180");
}

void test_quat_filters() {
    std::vector<QuatSample> samples;
    for (int i = 0; i <= 10; ++i) {
        const double t = double(i) * 0.5;
        // Linear ramp with a spike at i == 5 (t = 2.5)
        const float yaw = float(i) * 5.0f + (i == 5 ? 30.0f : 0.0f);
        samples.push_back(QuatSample{t, anim_layers::euler_deg_to_quat(0.0f, yaw, 0.0f)});
    }
    FeatherWindow w{1.0, 1.5, 3.5, 4.0, FalloffKind::Smoothstep};

    // FrechetSmooth reduces spike at i==5 while leaving i==0 untouched.
    const auto smoothed = apply_quat_filter(samples, FilterKind::FrechetSmooth, w, 0.8f);
    check(smoothed.size() == samples.size(), "smooth preserves count");
    check(geodesic_angle_rad(smoothed[0].q, samples[0].q) < 1e-4f, "outside window untouched");
    float sp = 0.0f, sy = 0.0f, sr = 0.0f;
    anim_layers::quat_to_euler_deg(smoothed[5].q, sp, sy, sr);
    check(sy < 50.0f && sy > 20.0f, "Frechet smooth pulls spike toward neighbors");

    // GeodesicRdp simplifies collinear samples inside window.
    std::vector<QuatSample> linear_s;
    for (int i = 0; i <= 10; ++i)
        linear_s.push_back(
            QuatSample{double(i) * 0.5, anim_layers::euler_deg_to_quat(0.0f, float(i) * 4.0f, 0.0f)});
    std::vector<std::size_t> kept;
    const auto simplified =
        apply_quat_filter(linear_s, FilterKind::GeodesicRdp, w, 2.0f, 0.0, 1337u, &kept);
    check(simplified.size() < linear_s.size() && simplified.size() == kept.size(),
          "GeodesicRdp reduces collinear interior keys");

    // BlendDefault pulls core toward identity.
    const auto def_b = apply_quat_filter(samples, FilterKind::BlendDefault, w, 1.0f);
    check(geodesic_angle_rad(def_b[5].q, rig::Quat{0, 0, 0, 1}) < 1e-3f,
          "BlendDefault at strength 1 reaches identity in core");

    // BlendPlayhead pulls core toward playhead sample (t = 0.0 -> identity).
    const auto ph_b = apply_quat_filter(samples, FilterKind::BlendPlayhead, w, 1.0f, 0.0);
    check(geodesic_angle_rad(ph_b[5].q, samples[0].q) < 1e-3f,
          "BlendPlayhead matches playhead orientation in core");

    // Jitter & Round run cleanly and preserve outside samples.
    const auto jit = apply_quat_filter(samples, FilterKind::Jitter, w, 0.5f, 0.0, 42u);
    check(jit.size() == samples.size() && geodesic_angle_rad(jit[0].q, samples[0].q) < 1e-4f,
          "Jitter preserves outside samples");
    const auto rnd = apply_quat_filter(samples, FilterKind::Round, w, 1.0f);
    check(rnd.size() == samples.size() && geodesic_angle_rad(rnd[0].q, samples[0].q) < 1e-4f,
          "Round preserves outside samples");
}

void test_scalar_filters() {
    std::vector<ScalarSample> samples;
    for (int i = 0; i <= 10; ++i)
        samples.push_back(ScalarSample{double(i), float(i) * 2.0f + (i == 5 ? 20.0f : 0.0f)});
    FeatherWindow w{2.0, 3.0, 7.0, 8.0, FalloffKind::Bell};

    const auto sm = apply_scalar_filter(samples, FilterKind::FrechetSmooth, w, 0.8f);
    check(near(sm[0].value, samples[0].value, 1e-4f), "scalar outside window untouched");
    check(sm[5].value < samples[5].value - 5.0f, "scalar smooth damps spike");

    const auto bd = apply_scalar_filter(samples, FilterKind::BlendDefault, w, 1.0f, 0.0f);
    check(near(bd[5].value, 0.0f, 1e-4f), "scalar BlendDefault reaches default in core");

    const auto bp = apply_scalar_filter(samples, FilterKind::BlendPlayhead, w, 1.0f, 0.0f, 1.0);
    check(near(bp[5].value, 2.0f, 1e-4f), "scalar BlendPlayhead reaches playhead value in core");

    std::vector<ScalarSample> lin;
    for (int i = 0; i <= 10; ++i)
        lin.push_back(ScalarSample{double(i), float(i) * 3.0f});
    std::vector<std::size_t> kept;
    const auto rdp =
        apply_scalar_filter(lin, FilterKind::GeodesicRdp, w, 0.5f, 0.0f, 0.0, 1337u, &kept);
    check(rdp.size() < lin.size(), "scalar RDP simplifies collinear segment");
}

} // namespace

int main() {
    test_feather_weights();
    test_euler_unwrap();
    test_quat_filters();
    test_scalar_filters();
    if (g_failures > 0) {
        std::fprintf(stderr, "curve_sculpt_tests: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("curve_sculpt_tests: OK\n");
    return 0;
}
