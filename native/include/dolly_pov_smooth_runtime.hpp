#pragma once
// Zero-Phase Lookahead POV Smoothing native runtime (D1-1).
// Opens and caches the DLYPVS01 mmap sidecar (`<base_mapping>.pov_smooth`)
// on the worker thread using SEH + seqlock, and evaluates smoothed POV angles
// on the render thread with zero per-frame heap allocations, enforcing the
// geodesic `limit_deg` clamp and falling back to causal quaternion smoothing
// whenever the sidecar is unavailable or out of tick range.
#include "dolly_pov_smooth_wire.hpp"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace dolly::pov_smooth {

constexpr std::size_t kMaxSidecarBytes =
    sizeof(pov_smooth_wire::SidecarHeader) +
    std::size_t(pov_smooth_wire::kMaxSidecarSamples) * sizeof(pov_smooth_wire::SidecarSample);

struct SidecarCurve {
    std::uint32_t sequence = 0;
    std::uint32_t target_slot = 0;
    std::uint32_t first_tick = 0;
    float tick_rate = 60.0f;
    std::vector<pov_smooth_wire::SidecarSample> samples;
};

struct CausalState {
    bool primed = false;
    double q[4]{0.0, 0.0, 0.0, 1.0};
    std::uint32_t last_slot = 0;

    void reset() noexcept {
        primed = false;
        q[0] = 0.0;
        q[1] = 0.0;
        q[2] = 0.0;
        q[3] = 1.0;
        last_slot = 0;
    }
};

struct SampleResult {
    double pitch = 0.0;
    double yaw = 0.0;
    double roll = 0.0;
    bool used_sidecar = false;
};

// Decode a validated DLYPVS01 byte buffer into `out`.
bool decode_sidecar(const unsigned char* data, std::size_t size, SidecarCurve& out) noexcept;

// Worker-thread poll for `<base_mapping>.pov_smooth` using SEH + seqlock.
// Mirrors `dense_anim_worker_tick` in bridge_win.cpp; pass `connected = false`
// to close the mapping and clear the cached curve.
void worker_tick(const wchar_t* base_mapping, bool connected) noexcept;

// Atomic snapshot accessor and test injection hook for the cached sidecar curve.
std::shared_ptr<const SidecarCurve> current_sidecar() noexcept;
void set_sidecar_for_test(std::shared_ptr<const SidecarCurve> curve) noexcept;

// Interpolate a decoded SidecarCurve at fractional `replay_tick` using SLERP.
// Zero allocations. Returns false if `replay_tick` lies outside the curve span.
bool sample_curve(const SidecarCurve& curve, double replay_tick, double out_angles[3]) noexcept;

// Evaluate POV smoothing for one frame on the render thread (zero allocations).
// Uses `explicit_curve` when non-null, otherwise reads `current_sidecar()`.
// Falls back to causal exponential quaternion smoothing via `causal_state`
// when the sidecar is unavailable, slot-mismatched, or out of range.
SampleResult evaluate(const pov_smooth_wire::Config& cfg, const double raw_angles[3],
                      double replay_tick, double dt_s, CausalState& causal_state,
                      const SidecarCurve* explicit_curve = nullptr) noexcept;

} // namespace dolly::pov_smooth
