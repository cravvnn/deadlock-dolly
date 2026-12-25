#pragma once
// Universal Click-Hero-in-Viewport Picking (W1-10).
//
// Zero-allocation ray-vs-capsule hit-testing over live Replay heroes (up to 16),
// Stage Sandbox characters/props/lights (up to 64), and world depth surface
// probes. Pure C++ with no Win32 or ImGui dependency so unit tests exercise the
// exact geometry, anchor mapping, and pick transaction state machine directly.

#include "dolly_path.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

namespace dolly {

enum class PickIntent : std::uint32_t {
    None = 0,
    FollowHero = 1,
    AttachBoneHero = 2,
    DofFocusTarget = 3,
    CinemaLookAt = 4,
    LightTarget = 5,
    LightIsolation = 6,
    ConstraintTarget = 7,
    WorldFocusPoint = 8,
};

enum PickFilter : std::uint32_t {
    kPickReplayHeroes = 1u << 0,
    kPickStageCharacters = 1u << 1,
    kPickStageProps = 1u << 2,
    kPickStageLights = 1u << 3,
    kPickWorldSurfaceDepth = 1u << 4,
};

enum class PickTargetKind : std::uint32_t {
    None = 0,
    ReplayHero = 1,
    StageCharacter = 2,
    StageProp = 3,
    StageLight = 4,
    WorldSurface = 5,
};

constexpr std::uint32_t kPickAnchorOrigin = 0;
constexpr std::uint32_t kPickAnchorPelvis = 1;
constexpr std::uint32_t kPickAnchorChest = 2;
constexpr std::uint32_t kPickAnchorHead = 3;
constexpr std::uint32_t kPickReplayUidBit = 0x80000000u;
constexpr std::size_t kPickMaxCandidates = 80;

struct PickCandidate {
    PickTargetKind kind = PickTargetKind::None;
    std::uint32_t uid = 0;
    std::uint32_t roster_index = 0xFFFFFFFFu;
    std::uint32_t handle = 0;
    std::uint32_t entity_index = 0;
    std::uint64_t model = 0;
    double capsule_bottom[3]{};
    double capsule_top[3]{};
    double radius = 22.0;
    char label[64]{};
    char model_path[96]{};
};

struct PickHit {
    bool valid = false;
    PickTargetKind kind = PickTargetKind::None;
    std::uint32_t uid = 0;
    std::uint32_t roster_index = 0xFFFFFFFFu;
    std::uint32_t handle = 0;
    std::uint32_t entity_index = 0;
    std::uint64_t model = 0;
    double distance = 0.0;
    double hit_world[3]{};
    std::uint32_t anchor = kPickAnchorChest;
    char label[64]{};
    char model_path[96]{};
};

struct ViewportPickSession {
    PickIntent intent = PickIntent::None;
    std::uint32_t filter = 0;
    std::uint32_t context_uid = 0;
    std::uint32_t roster_sequence = 0;
    bool surface_probe_armed = false;
    bool committed = false;
    PickHit hovered{};

    bool active() const noexcept { return intent != PickIntent::None; }

    void begin(PickIntent next_intent, std::uint32_t next_filter, std::uint32_t next_context_uid,
               std::uint32_t next_roster_seq) noexcept {
        intent = next_intent;
        filter = next_filter;
        context_uid = next_context_uid;
        roster_sequence = next_roster_seq;
        surface_probe_armed = false;
        committed = false;
        hovered = {};
    }

    void cancel() noexcept {
        intent = PickIntent::None;
        filter = 0;
        context_uid = 0;
        roster_sequence = 0;
        surface_probe_armed = false;
        committed = false;
        hovered = {};
    }
};

// Closest-point ray-vs-capsule test. Returns true when ray (origin + t * dir,
// t > 0) intersects the vertical/arbitrary capsule within `radius`.
bool ray_capsule_hit(const double ray_origin[3], const double ray_dir[3],
                     const double cap_bottom[3], const double cap_top[3], double radius,
                     double& out_t, double out_point[3], double& out_height_frac) noexcept;

// Maps normalized hit height [0, 1] along a character capsule to body anchor.
std::uint32_t pick_height_to_anchor(double height_frac) noexcept;

// Sweep up to `count` candidates (zero heap allocations) and pick the nearest
// valid intersection. Returns true if a candidate matched.
bool pick_nearest_candidate(const double ray_origin[3], const double ray_dir[3],
                            const PickCandidate* candidates, std::size_t count,
                            PickHit& out_hit) noexcept;

// Fill a WorldSurface fallback hit when no hero/object matched and a depth
// surface probe returned a finite world position.
bool pick_world_surface_hit(const double ray_origin[3], const float world_pos[3],
                            PickHit& out_hit) noexcept;

// Pack a ViewportPickCommit (EditorAction::ViewportPickCommit = 261) payload.
bool pack_pick_commit(PickIntent intent, const PickHit& hit, std::uint32_t context_uid,
                      std::uint32_t roster_sequence, double& out_value,
                      CameraPose& out_pose) noexcept;

const char* pick_intent_label(PickIntent intent) noexcept;
const char* pick_anchor_label(std::uint32_t anchor) noexcept;

}  // namespace dolly
