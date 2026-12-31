#pragma once
// Bounded Replay-to-Stage skeletal span readback (L4-08 + L2-02).
//
// Engine-free core: parses atomic file-based capture requests, stores
// preallocated bounded raw CTransform bone frames (pos[3], scale, quat[4]),
// validates raw bone readback health (finite positions, unit quaternions,
// non-zero frame-to-frame motion), solves Stage-parity rig::BoneOverride
// deltas via rig::local_rotations + rig::freeze_overrides against each hero's
// VPK bind skeleton, and serializes an atomic .dlylift JSON artifact.

#include "dolly_rig_pose.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace dolly::replay_lift {

constexpr int kFormatVersion = 2;
constexpr std::size_t kMaxBones = 256;
constexpr int kMinSampleHz = 5;
constexpr int kMaxSampleHz = 30;
constexpr int kDefaultSampleHz = 15;
constexpr int kMaxHeroes = 12;
constexpr int kMaxSceneEntities = 32;
constexpr int kDefaultMaxSceneEntities = 24;
constexpr float kDefaultSceneRadius = 2800.0f;
constexpr float kMaxSceneRadius = 8000.0f;
constexpr int kMaxSamples = 9000;
constexpr int kDefaultMaxSamples = 180;

enum class HeroFilter : int {
    NearCamera = 0,
    Selected = 1,
    All = 2,
};

struct ReplayLiftRequest {
    std::uint64_t id = 0;
    int start_tick = 0;
    int end_tick = 0;
    int sample_hz = kDefaultSampleHz;
    int max_heroes = kMaxHeroes;
    int max_samples = kDefaultMaxSamples;
    HeroFilter filter = HeroFilter::NearCamera;
    std::uint32_t selected_handle = 0;
    bool include_scene_entities = true;
    bool include_ragdolls = true;
    int max_scene_entities = kDefaultMaxSceneEntities;
    float scene_radius = kDefaultSceneRadius;
    std::string output_path;
    bool has_offsets = false;
    std::array<std::uint32_t, 8> offsets{};
    std::uint32_t target_pid = 0;
};

struct RawBoneTransform {
    float pos[3]{};
    float scale = 1.0f;
    float quat[4]{0.0f, 0.0f, 0.0f, 1.0f};
};
static_assert(sizeof(RawBoneTransform) == 32, "Source 2 CTransform is 32 bytes");

struct HeroBoneFrame {
    int tick = 0;
    double time_s = 0.0;
    float origin[3]{};
    float angles[3]{};
    float eye_angles[3]{};
    float root_pos[3]{};
    float root_rot[3]{};
    bool has_root = false;
    bool is_ragdoll = false;
    std::uint32_t bone_count = 0;
    std::vector<RawBoneTransform> transforms;
    std::vector<rig::BoneOverride> pose_bones;
};

struct HeroTrack {
    std::uint32_t handle = 0;
    std::uint32_t entity_index = 0;
    std::uint64_t model_token = 0;
    std::string model_path;
    std::vector<std::string> bone_names;
    std::vector<std::uint32_t> bone_source_indices;
    std::uint32_t root_index = 0;
    std::vector<HeroBoneFrame> frames;
    std::size_t frame_count = 0;
};

struct SceneEntityTrack {
    std::uint32_t handle = 0;
    std::uint32_t entity_index = 0;
    std::uint64_t model_token = 0;
    std::string kind;
    std::string designer_name;
    std::string model_path;
    int priority = 3;
    bool has_skeleton = false;
    double spawn_time_s = -1.0;
    double despawn_time_s = -1.0;
    std::vector<std::string> bone_names;
    std::vector<std::uint32_t> bone_source_indices;
    std::uint32_t root_index = 0;
    std::vector<HeroBoneFrame> frames;
    std::size_t frame_count = 0;
};

struct CameraSnapshot {
    bool valid = false;
    double position[3]{};
    double angles[3]{};
    double fov = 90.0;
};

struct CameraSample {
    int tick = 0;
    double time_s = 0.0;
    double position[3]{};
    double angles[3]{};
    double fov = 90.0;
};

struct RawValidationStats {
    std::size_t total_samples = 0;
    std::size_t finite_samples = 0;
    std::size_t unit_quat_samples = 0;
    std::size_t non_zero_motion_samples = 0;
    double max_bone_motion_u = 0.0;
    double max_root_motion_u = 0.0;
};

struct ReplayLiftCapture {
    ReplayLiftRequest request;
    std::string demo_name;
    double tick_rate = 64.0;
    CameraSnapshot camera;
    std::vector<CameraSample> camera_samples;
    std::vector<HeroTrack> heroes;
    std::vector<SceneEntityTrack> scene_entities;
    std::string error;
};

bool classify_scene_entity(std::string_view designer_name, std::string_view model_path,
                           std::string& out_kind, int& out_priority) noexcept;

bool parse_request_text(std::string_view text, ReplayLiftRequest& out) noexcept;

// Parse an optional `target_pid=<uint32>` line from file-drop IPC payloads.
// Returns 0 when absent or invalid (preserving backwards compatibility).
inline std::uint32_t parse_target_pid(std::string_view text) noexcept {
    std::size_t pos = 0;
    while (pos < text.size()) {
        std::size_t nl = text.find('\n', pos);
        if (nl == std::string_view::npos)
            nl = text.size();
        std::string_view line = text.substr(pos, nl - pos);
        pos = nl + 1;
        while (!line.empty() &&
               (line.front() == ' ' || line.front() == '\t' || line.front() == '\r'))
            line.remove_prefix(1);
        while (!line.empty() &&
               (line.back() == ' ' || line.back() == '\t' || line.back() == '\r'))
            line.remove_suffix(1);
        if (line.empty() || line.front() == '#')
            continue;
        const std::size_t eq = line.find('=');
        if (eq == std::string_view::npos)
            continue;
        std::string_view key = line.substr(0, eq);
        while (!key.empty() && (key.back() == ' ' || key.back() == '\t'))
            key.remove_suffix(1);
        if (key.size() != 10)
            continue;
        constexpr char kTargetPid[] = "target_pid";
        bool match = true;
        for (std::size_t i = 0; i < 10; ++i) {
            char c = key[i];
            if (c >= 'A' && c <= 'Z')
                c = static_cast<char>(c - 'A' + 'a');
            if (c != kTargetPid[i]) {
                match = false;
                break;
            }
        }
        if (!match)
            continue;
        std::string_view val = line.substr(eq + 1);
        while (!val.empty() && (val.front() == ' ' || val.front() == '\t'))
            val.remove_prefix(1);
        if (val.empty())
            return 0;
        std::uint64_t parsed = 0;
        for (char c : val) {
            if (c < '0' || c > '9')
                return 0;
            parsed = parsed * 10u + static_cast<std::uint64_t>(c - '0');
            if (parsed > 0xFFFFFFFFull)
                return 0;
        }
        return static_cast<std::uint32_t>(parsed);
    }
    return 0;
}

RawValidationStats validate_hero_raw_bones(const HeroTrack& track) noexcept;

std::vector<rig::BoneOverride> solve_frame_pose_overrides(
    const rig::Skeleton& bind_skeleton,
    const std::vector<rig::BoneClass>& classes,
    const std::vector<std::string>& live_bone_names,
    const std::vector<std::uint32_t>& live_source_indices,
    const HeroBoneFrame& frame,
    std::size_t cap = rig::kMaxBones,
    float min_deg = 1.0f);

void solve_track_poses(const rig::Skeleton& bind_skeleton, HeroTrack& track,
                       std::size_t cap = rig::kMaxBones, float min_deg = 1.0f);

void solve_scene_entity_poses(const rig::Skeleton& bind_skeleton, SceneEntityTrack& track,
                              std::size_t cap = rig::kMaxBones, float min_deg = 1.0f);

// Serialize the completed capture to .dlylift JSON.
std::string serialize_lift_json(const ReplayLiftCapture& capture);

}
