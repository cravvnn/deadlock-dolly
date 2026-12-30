#pragma once
// Stage Live Hero Take native full-skeleton + live VFX capture.
// Reuses replay_lift::HeroTrack and replay_lift::solve_track_poses so shooting,
// aiming, reloads, melee, dashes, abilities, and ultimates capture 1:1 from
// Deadlock's live playable pawn skeleton alongside live .vpcf ability/gunfire
// particle effects. Zero heap allocations and zero blocking locks on the view
// callback thread.
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>
#include "dolly_replay_lift.hpp"

namespace dolly::live_take {

inline constexpr int kFormatVersion = 1;
inline constexpr int kMinSampleHz = 10;
inline constexpr int kMaxSampleHz = 60;
inline constexpr int kDefaultSampleHz = 30;
inline constexpr int kMaxSamples = 3600; // 120 s at 30 Hz
inline constexpr std::size_t kMaxBones = replay_lift::kMaxBones;
inline constexpr std::size_t kMaxVfxEvents = 128;
inline constexpr std::size_t kMaxVfxKeys = 16;
inline constexpr std::size_t kMaxBaselineEffects = 4096;
inline constexpr std::size_t kVfxPathCap = 192;

struct LiveTakeStartRequest {
    std::uint64_t id = 0;
    int sample_hz = kDefaultSampleHz;
    int max_samples = kMaxSamples;
    bool capture_vfx = true;
    bool solve_against_idle = false;
    std::string target_model;
    std::string output_path;
    std::array<std::uint32_t, 8> offsets{};
    bool has_offsets = false;
};

struct LiveTakeStopRequest {
    std::uint64_t id = 0;
    bool cancel = false;
};

struct VfxCpKey {
    float time_s = 0.0f;
    float cp0[3]{};
    float cp1[3]{};
    bool has_cp1 = false;
};

struct LiveVfxEvent {
    std::uintptr_t effect_ptr = 0;
    char path[kVfxPathCap]{};
    double start_s = 0.0;
    double end_s = 0.0;
    bool attached_to_hero = false;
    float hero_origin[3]{};
    float hero_yaw = 0.0f;
    float cp0[3]{};
    float cp1[3]{};
    bool has_cp1 = false;
    std::size_t key_count = 0;
    VfxCpKey keys[kMaxVfxKeys]{};
};

struct LiveVfxDiag {
    std::uint32_t max_active_seen = 0;
    std::uint32_t baseline_count = 0;
    std::uint32_t new_effects_seen = 0;
    std::uint32_t passed_offsets = 0;
    std::uint32_t passed_cp0 = 0;
    std::uint32_t passed_owner = 0;
    std::uint32_t passed_path = 0;
    char sample_raw_path[kVfxPathCap]{};
};

struct LiveTakeCapture {
    LiveTakeStartRequest request;
    std::string error;
    bool cancelled = false;
    std::string pawn_model_path;
    std::string solved_skeleton_path;
    replay_lift::HeroTrack hero;
    std::vector<float> eye_z;
    std::size_t vfx_count = 0;
    std::vector<LiveVfxEvent> vfx_events;
    LiveVfxDiag vfx_diag{};
};

bool parse_start_request(std::string_view text, LiveTakeStartRequest& out) noexcept;
bool parse_stop_request(std::string_view text, LiveTakeStopRequest& out) noexcept;

// Normalize a raw Source 2 particle resource name into a stock lowercase
// `particles/.../*.vpcf` path, rejecting ambient/HUD/error/weather systems.
bool normalize_vpcf_path(std::string_view raw, char* out, std::size_t out_cap) noexcept;
bool is_ignored_vpcf_path(std::string_view normalized) noexcept;

// Serialize captured skeletal frames, root motion, eye height, and live VFX
// events to JSON for Python Stage baking.
std::string serialize_capture_json(const LiveTakeCapture& capture);

} // namespace dolly::live_take
