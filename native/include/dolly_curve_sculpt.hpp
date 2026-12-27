#pragma once
// S2FM-style Feathered Curve Sculpting & 6 SO(3) Quaternion Filters:
// pure C++ math mirrored 1:1 in dolly/curve_sculpt.py so 60 fps live C++
// preview in the Kara Curves dock matches the Python atomic Undo commit.
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>
#include "dolly_rig_pose.hpp"

namespace dolly::curve_sculpt {

enum class FalloffKind : std::uint8_t {
    Smoothstep = 0,
    Linear = 1,
    EaseIn = 2,
    EaseOut = 3,
    Bell = 4,
    Count
};
inline constexpr const char* kFalloffLabels[] = {"Smoothstep", "Linear", "Ease-In", "Ease-Out",
                                                 "Bell"};

enum class FilterKind : std::uint8_t {
    FrechetSmooth = 0,
    Jitter = 1,
    GeodesicRdp = 2,
    Round = 3,
    BlendDefault = 4,
    BlendPlayhead = 5,
    Count
};
inline constexpr const char* kFilterLabels[] = {
    "SO(3) Smooth", "Jitter", "Simplify (RDP)", "Round", "Blend Rest", "Blend Playhead"};

struct FeatherWindow {
    double t0 = 0.0;
    double t1 = 0.25;
    double t2 = 0.75;
    double t3 = 1.0;
    FalloffKind falloff = FalloffKind::Smoothstep;
};

struct QuatSample {
    double time = 0.0;
    rig::Quat q{0.0f, 0.0f, 0.0f, 1.0f};
};

struct ScalarSample {
    double time = 0.0;
    float value = 0.0f;
};

// Evaluate [t0, t1, t2, t3] feather weight in [0, 1].
float feather_weight(double t, const FeatherWindow& w) noexcept;

// Continuous Euler unwrap along a sequence of (pitch, yaw, roll) samples so
// Curves dock never shows ±180 deg wrap discontinuities.
void unwrap_euler_deg(std::vector<std::array<float, 3>>& euler_samples) noexcept;

// SO(3) geodesic angle between two unit quaternions in radians [0, pi].
float geodesic_angle_rad(const rig::Quat& a, const rig::Quat& b) noexcept;

// Apply any of the 6 filters to a quaternion rotation track over `window`.
// For GeodesicRdp, `strength` is tolerance in degrees (clamped 0.1..30 deg)
// and kept indices are written to `kept_indices` (if non-null).
std::vector<QuatSample> apply_quat_filter(const std::vector<QuatSample>& samples,
                                          FilterKind filter, const FeatherWindow& window,
                                          float strength, double playhead_time = 0.0,
                                          std::uint32_t seed = 1337u,
                                          std::vector<std::size_t>* kept_indices = nullptr);

// Apply the matching 6 filters to a scalar track (FaceLR, quick controls, move).
std::vector<ScalarSample> apply_scalar_filter(const std::vector<ScalarSample>& samples,
                                              FilterKind filter, const FeatherWindow& window,
                                              float strength, float default_value = 0.0f,
                                              double playhead_time = 0.0,
                                              std::uint32_t seed = 1337u,
                                              std::vector<std::size_t>* kept_indices = nullptr);

} // namespace dolly::curve_sculpt
