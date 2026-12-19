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

constexpr int kFormatVersion = 1;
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
    int max_scene_entities = kDefaultMaxSceneEntities;
    float scene_radius = kDefaultSceneRadius;
    std::string output_path;
    bool has_offsets = false;
    std::array<std::uint32_t, 8> offsets{};
};

// Exact 32-byte Source 2 CTransform layout read from CSkeletonInstance bone_array.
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

// Bounded non-hero world entity track captured around lifted heroes/camera
// (Guardians, Walkers, Patrons, Shrines, Mid Boss, Troopers, Neutrals, Turrets,
// breakables, and nearby dynamic map props). Rigged NPCs carry solved bones
// via the same HeroBoneFrame pipeline; static/prop entities carry transform frames.
struct SceneEntityTrack {
    std::uint32_t handle = 0;
    std::uint32_t entity_index = 0;
    std::uint64_t model_token = 0;
    std::string kind;           // "guardian", "walker", "patron", "shrine", "mid_boss", "trooper", "neutral", "turret", "breakable", "prop"
    std::string designer_name;  // Source 2 entity designer/class name
    std::string model_path;
    int priority = 3;           // 1=objective, 2=combat NPC/deployable, 3=nearby prop/breakable
    bool has_skeleton = false;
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

// Classify a non-player replay entity by Source 2 designer name and .vmdl path.
// Returns true for bring-over scene objects (Guardians, Walkers, Patrons, Shrines,
// Mid Boss, Troopers, Neutrals, Turrets, breakables, nearby props) and fills
// canonical kind + priority (1=objective, 2=combat NPC/deployable, 3=prop/breakable).
bool classify_scene_entity(std::string_view designer_name, std::string_view model_path,
                           std::string& out_kind, int& out_priority) noexcept;

// Parse key=value lines written by Python into ReplayLiftRequest.
bool parse_request_text(std::string_view text, ReplayLiftRequest& out) noexcept;

// Validate raw bone transform health across a hero's captured frames.
RawValidationStats validate_hero_raw_bones(const HeroTrack& track) noexcept;

// Convert one captured HeroBoneFrame's model-space CTransforms into Stage-parity
// rig::BoneOverride entries against the hero's VPK bind skeleton. Root bones
// (parent < 0) are skipped because PlacedObject.angles owns world yaw.
std::vector<rig::BoneOverride> solve_frame_pose_overrides(
    const rig::Skeleton& bind_skeleton,
    const std::vector<rig::BoneClass>& classes,
    const std::vector<std::string>& live_bone_names,
    const std::vector<std::uint32_t>& live_source_indices,
    const HeroBoneFrame& frame,
    std::size_t cap = rig::kMaxBones,
    float min_deg = 1.0f);

// Solve pose_bones for all frames in a HeroTrack using its VPK bind skeleton.
void solve_track_poses(const rig::Skeleton& bind_skeleton, HeroTrack& track,
                       std::size_t cap = rig::kMaxBones, float min_deg = 1.0f);

// Solve pose_bones for all frames in a rigged SceneEntityTrack (Guardian/Walker/Trooper/etc.).
void solve_scene_entity_poses(const rig::Skeleton& bind_skeleton, SceneEntityTrack& track,
                              std::size_t cap = rig::kMaxBones, float min_deg = 1.0f);

// Serialize the completed capture to .dlylift JSON.
std::string serialize_lift_json(const ReplayLiftCapture& capture);

}  // namespace dolly::replay_lift
