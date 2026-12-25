#pragma once

#include "dolly_path.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace dolly {

// Attach camera (POV / weapon) payload and resolver.
//
// The Python editor compiles one attach segment per camera time range. An
// enabled segment replaces the free path pose for its range with a live player
// or weapon transform plus authored local offsets; a disabled segment keeps
// the free path. Source changes cut unless the arriving segment opts into
// an eased blend ending at its boundary. The
// per-frame provider fills AttachSample from bounded game reads and calls
// resolve_attach_pose, which performs no allocation, lock, engine call or
// clock access.

enum class AttachPoint : std::uint32_t {
    eyes = 0,
    weapon = 1,
    bone = 2,
};

constexpr std::uint64_t attach_bone_hash(const char* name) noexcept {
    std::uint64_t hash = 14695981039346656037ull;
    for (const char* p = name; *p; ++p) {
        hash ^= static_cast<unsigned char>(*p);
        hash *= 1099511628211ull;
    }
    return hash;
}

struct AttachTarget {
    std::uint32_t handle = 0;
    std::uint32_t entity_id = 0;
    std::uint64_t model = 0;
};

inline constexpr std::uint32_t kAttachEnabled = 1u << 0;
inline constexpr std::uint32_t kAttachHideBody = 1u << 1;
inline constexpr std::uint32_t kAttachAutoClearance = 1u << 2;
inline constexpr std::uint32_t kAttachRigid = 1u << 3;
inline constexpr std::uint32_t kAttachLockVerticalAim = 1u << 4;
inline constexpr std::uint32_t kAttachDeadEyesHold = 1u << 5;
inline constexpr std::uint32_t kAttachDeadEyesRagdoll = 1u << 6;
inline constexpr std::uint32_t kAttachFreeAim = 1u << 7;
inline constexpr std::uint32_t kAttachDeadEyesMask = kAttachDeadEyesHold | kAttachDeadEyesRagdoll;
inline constexpr double kAttachRespawnTeleportUnits = 300.0;

struct AttachSegment {
    double begin = 0, end = 0;
    std::uint32_t flags = 0;   // bits 0..4 legacy, bit 5 dead-eyes hold, bit 6 ragdoll, bit 7 free-aim.
    AttachPoint point = AttachPoint::eyes;
    AttachTarget target;
    std::array<double, 6> offset{};
    double smoothing = 0;
    std::uint64_t bone_hash = 0;
    double source_blend = 0;
};

struct AttachResolution {
    AttachPoint point = AttachPoint::eyes;
    std::uint64_t bone_hash = 0;
    bool matches(const AttachSegment& requested) const noexcept {
        return point == requested.point &&
               (point != AttachPoint::bone || bone_hash == requested.bone_hash);
    }
};

struct AttachSample {
    bool valid = false;
    AttachPoint point = AttachPoint::eyes;
    AttachTarget target;
    std::array<double, 3> eye_local{};
    std::array<double, 3> origin{};
    std::array<double, 3>
        motion_anchor{};
    std::array<double, 3> angles{};
    std::array<double, 3> aim{};
};

template <typename Sample> class PausedAttachSample {
public:
    void reset() noexcept { held_ = false; }
    void apply(Sample& sample, bool paused, int tick) noexcept {
        if (!paused) {
            held_ = false;
            return;
        }
        if (!held_ || tick != tick_) {
            sample_ = sample;
            tick_ = tick;
            held_ = true;
        } else {
            sample = sample_;
        }
    }

private:
    Sample sample_{};
    int tick_ = 0;
    bool held_ = false;
};

class AttachRenderHistory {
public:
    void reset() noexcept { count_ = 0; }
    void record(const AttachSample& sample, double time, std::uint64_t frame) noexcept;
    bool apply(AttachSample& sample, double time, std::uint64_t frame) const noexcept;

private:
    struct Pose {
        std::array<double, 3> local{};
        double time = 0;
        std::uint64_t frame = 0;
    };
    Pose previous_{}, latest_{};
    unsigned count_ = 0;
};

class AttachAnchorFilter {
public:
    void reset() noexcept;
    void apply(AttachSample& sample, double replay_time, double tick_interval,
               bool paused) noexcept;
    bool lagging() const noexcept { return lagging_; }

private:
    std::array<std::array<double, 3>, 3> velocity_{};
    std::array<double, 3> anchor_{}, shift_{}, held_velocity_{};
    double time_ = 0;
    unsigned count_ = 0, held_ = 0;
    bool primed_ = false, lagging_ = false;
};

inline constexpr double kAttachAimEase = 0.02;
class AttachAimFilter {
public:
    void reset() noexcept { primed_ = false; }
    void apply(AttachSample& sample, double replay_time, bool paused) noexcept;

private:
    std::array<double, 3> first_{}, second_{};
    double time_ = 0;
    bool primed_ = false;
};

struct AttachDeadEyesState {
    bool latched = false;
    bool ragdoll_settled = false;
    AttachSample last_valid{};
    double latch_time = 0.0;
    double damp_pitch = 0.0;
    double damp_roll = 0.0;
    std::uint32_t last_handle = 0;

    void reset() noexcept { *this = AttachDeadEyesState{}; }

    // Update dead-eyes death latch / ragdoll follow state. Returns true when
    // `sample` holds a valid resolved sample (either live or latched/damped).
    // `life_state` is 0 when alive/unknown, 1 LIFE_DYING, 2 LIFE_DEAD.
    bool apply(const AttachSegment& segment, bool sample_ok, std::uint8_t life_state, double dt,
               AttachSample& sample) noexcept;
};

struct AttachSampleFilters {
    PausedAttachSample<AttachSample> paused;
    AttachAnchorFilter anchor;
    AttachAimFilter aim;
    AttachDeadEyesState dead_eyes;
    void reset() noexcept {
        paused.reset();
        anchor.reset();
        aim.reset();
        dead_eyes.reset();
    }
    void apply(AttachSample& sample, bool replay_paused, int tick, double replay_time,
               double tick_interval) noexcept {
        paused.apply(sample, replay_paused, tick);
        anchor.apply(sample, replay_time, tick_interval, replay_paused);
        aim.apply(sample, replay_time, replay_paused);
    }
};

class AttachSmoothing {
public:
    void reset() noexcept;
    bool primed() const noexcept { return primed_; }
    void apply_anchored(CameraPose& pose, const std::array<double, 3>& anchor, double dt,
                        double tau, double max_error) noexcept;
    void apply_gimbal(CameraPose& pose, const std::array<double, 3>& anchor, double dt,
                      double tau, double local_max_error, double anchor_max_error) noexcept;

private:
    CameraPose stage1_{};
    CameraPose pose_{};
    std::array<double, 3> anchor_{};
    std::array<double, 3> anchor_stage1_{};
    std::array<double, 3> anchor_filtered_{};
    std::array<double, 3> local_stage1_{};
    std::array<double, 3> local_filtered_{};
    bool primed_ = false;
};

inline constexpr double kAttachViewOffsetLimit = 200.0;
inline constexpr double kAttachOffsetLimit = 10000.0;
// A typed position offset is free of the slider's fine range, but the attach
// action refuses anything past the limit. Keep the entry at the limit so the
// field does not snap back to the old value without a reason.
inline float attach_offset_entry(float typed, double saved) noexcept {
    if (std::isnan(typed))
        return float(saved);
    return std::clamp(typed, -float(kAttachOffsetLimit), float(kAttachOffsetLimit));
}
inline constexpr double kAttachSmoothingLimit = 5.0;
inline double attach_smoothing_error_limit(const AttachSegment& segment) noexcept {
    const auto& offset = segment.offset;
    const double distance = std::hypot(offset[0], offset[1], offset[2]);
    return std::min(3.0, std::max(0.5, distance * 0.2));
}
inline double attach_gimbal_error_limit(const AttachSegment& segment) noexcept {
    const auto& offset = segment.offset;
    const double distance = std::hypot(offset[0], offset[1], offset[2]);
    const bool hidden = (segment.flags & 2) != 0;
    if (distance < 12.0 && !hidden)
        return std::clamp(2.5 + distance * 0.25, 2.5, 5.5);
    return std::clamp(distance * 0.30, 5.0, 14.0);
}
inline double attach_gimbal_anchor_limit(const AttachSegment& segment) noexcept {
    const auto& offset = segment.offset;
    const double distance = std::hypot(offset[0], offset[1], offset[2]);
    const bool hidden = (segment.flags & 2) != 0;
    return (distance < 12.0 && !hidden) ? 2.5 : 6.0;
}

bool attach_view_offset(const std::array<float, 3>& values, std::array<double, 3>& out) noexcept;

const char* attach_hero_name(const char* model_path) noexcept;

bool resolve_attach_pose(const AttachSample& sample, const AttachSegment& segment,
                         CameraPose& out) noexcept;
void enforce_attach_clearance(const AttachSample& sample, const AttachSegment& segment,
                              CameraPose& pose) noexcept;

bool resolve_attach_view(const AttachSample& sample, const AttachSegment& segment,
                         CameraPose& out, AttachSmoothing& smoothing, double dt) noexcept;

bool attach_snap_offsets(const AttachSample& sample, const CameraPose& camera,
                         std::array<double, 6>& out, bool rigid_orientation = false,
                         bool lock_vertical_aim = false) noexcept;
// Transfer camera-space flight to the authored target-relative offsets. The
// selected segment supplies the same aim-lock and rotation mode as playback.
// Invalid input is refused without partially changing the offsets.
bool attach_apply_camera_motion(const AttachSample& sample, const AttachSegment& segment,
                                const CameraPose& before, const CameraPose& after,
                                CameraPose& offsets) noexcept;
double attach_blend_weight(double phase, double begin, double end) noexcept;
CameraPose blend_attach_poses(const CameraPose& from, const CameraPose& to, double weight) noexcept;

class AttachTrack {
public:
    static constexpr std::size_t max_segments = 256;
    static constexpr std::size_t header_bytes = 20;
    static constexpr std::size_t segment_bytes = 96;
    static constexpr std::size_t segment_bytes2 = 104;
    static constexpr std::size_t segment_bytes3 = 112;
    static constexpr std::size_t max_bytes3 = header_bytes + max_segments * segment_bytes3;

    // Load one DLYATT01 block on the non-render thread. Zero bytes is a valid
    // empty track (every camera key is free). Failure leaves a previous valid
    // object untouched.
    bool load(const void* data, std::size_t bytes, double duration, std::string& error);

    const AttachSegment* at(double phase) const noexcept;
    const AttachSegment* arriving(double phase, double& weight) const noexcept;
    bool empty() const noexcept { return segments_.empty(); }
    const std::vector<AttachSegment>& segments() const noexcept { return segments_; }
    double duration() const noexcept { return duration_; }

private:
    std::vector<AttachSegment> segments_;
    double duration_ = 0;
};

}
