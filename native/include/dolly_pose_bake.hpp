#pragma once
// Engine-free C++ DollyBake (C7-1): evaluates the complete Deadlock Dolly
// Stage rig, clip stack, limb IK, authored bone constraints, secondary cloth
// simulation (with prewarm), 46-channel FACS morph weights, and Stage
// constraints offline into a compact little-endian DLYBAK01 binary cache.
//
// Links ONLY engine-free static libraries:
//   dolly_scene_sandbox, dolly_vnmclip, dolly_rig_constraints, dolly_rig_cloth.
// No <windows.h>, no Direct3D, no dolly_clip_service, no client.dll.
#include "dolly_anim_timeline.hpp"
#include "dolly_rig_cloth.hpp"
#include "dolly_rig_constraints.hpp"
#include "dolly_rig_morphs.hpp"
#include "dolly_rig_pose.hpp"
#include "dolly_scene_sandbox.hpp"
#include "dolly_stage_constraints.hpp"
#include "dolly_vnmclip.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#if defined(_WIN32)
#define DOLLY_POSE_BAKE_EXPORT __declspec(dllexport)
#else
#define DOLLY_POSE_BAKE_EXPORT
#endif

namespace dolly::pose_bake {

inline constexpr char kBakeMagic[8] = {'D', 'L', 'Y', 'B', 'A', 'K', '0', '1'};
inline constexpr std::uint32_t kBakeVersion = 1;
inline constexpr float kDefaultClothPrewarmSeconds = 1.5f;
inline constexpr std::uint32_t kMaxBakeFrames = 36000u;

// C ABI return codes for dolly_bake_scene().
inline constexpr int kBakeOk = 0;
inline constexpr int kBakeErrInvalidArgs = 1;
inline constexpr int kBakeErrDecode = 2;
inline constexpr int kBakeErrIo = 3;
inline constexpr int kBakeErrSolve = 4;

// Tapered capsule body collider extracted from PHYS -> m_pFeModel (or fitted
// fallback), expressed in bone_index's local space (Source units).
struct BakedCollider {
    std::int32_t bone_index = -1;
    float p0[3]{};
    float p1[3]{};
    float r0 = 0.0f;
    float r1 = 0.0f;
};

// Parent-local joint sample at one baked frame (Source units, unit quaternion).
struct JointSample {
    float tx = 0.0f;
    float ty = 0.0f;
    float tz = 0.0f;
    float qx = 0.0f;
    float qy = 0.0f;
    float qz = 0.0f;
    float qw = 1.0f;
};

// Per-actor baked hierarchy, bind/rest 4x4 row-vector matrices (matching
// UsdSkel matrix4d layout: row 3 = (tx, ty, tz, 1)), FACS morphs, PHYS
// colliders, and per-frame parent-local joint + morph samples.
struct ActorBake {
    std::uint32_t uid = 0;
    std::vector<std::string> joint_names;
    std::vector<std::int16_t> parent_indices;
    std::vector<std::array<float, 16>> bind_matrices;
    std::vector<std::array<float, 16>> rest_matrices;
    std::vector<std::string> morph_names;
    std::vector<BakedCollider> colliders;
    std::vector<JointSample> joint_samples;
    std::vector<float> morph_weights;
};

// Per-frame world-space transform sample (Source units / P-Y-R degrees).
struct XformSample {
    float tx = 0.0f;
    float ty = 0.0f;
    float tz = 0.0f;
    float pitch = 0.0f;
    float yaw = 0.0f;
    float roll = 0.0f;
    float scale = 1.0f;
    std::uint8_t visible = 1u;
};

struct XformBake {
    std::uint32_t uid = 0;
    std::vector<XformSample> samples;
};

struct BakedScene {
    std::uint32_t version = kBakeVersion;
    std::uint32_t frame_count = 0;
    float fps = 60.0f;
    float start_s = 0.0f;
    std::vector<ActorBake> actors;
    std::vector<XformBake> xforms;
};

// Optional in-memory actor assets for offline unit testing without a VPK.
struct SyntheticActorAsset {
    std::uint32_t uid = 0;
    rig::Skeleton skeleton;
    rig::ConstraintList constraints;
    rig::ClothFeModel cloth_fe;
    bool has_cloth_fe = false;
    std::vector<rig::FlexControllerDesc> morph_controllers;
    std::unordered_map<std::uint32_t, std::shared_ptr<const vnmclip::DecodedClip>> clips;
};

struct BakeInputs {
    scene_sandbox::Config sandbox;
    rig::PoseConfig rigs;
    anim::Timeline timeline;
    stage_constraints::Config constraints;
    std::string vpk_path;
    float fps = 60.0f;
    float start_s = 0.0f;
    float end_s = 1.0f;
    float cloth_prewarm_s = kDefaultClothPrewarmSeconds;
    std::unordered_map<std::uint32_t, SyntheticActorAsset> synthetic_actors;
};

// Canonical 46-channel FACS flex controller list covering all 24 MorphControls
// (22 sided L/R pairs + jawOpen + jawSuckAndThrust).
std::vector<rig::FlexControllerDesc> canonical_facs_controllers();

// Convert a Source BoneTransform into a row-vector 4x4 matrix (UsdSkel layout:
// row 0 = X axis, row 1 = Y axis, row 2 = Z axis, row 3 = translation + 1).
std::array<float, 16> to_row_matrix4(const rig::BoneTransform& tf) noexcept;

bool serialize_baked_scene(const BakedScene& scene, std::vector<std::uint8_t>& out_blob,
                           std::string* error = nullptr);
bool deserialize_baked_scene(const std::uint8_t* data, std::size_t size, BakedScene& out_scene,
                             std::string* error = nullptr);

bool bake_scene(const BakeInputs& inputs, BakedScene& out_scene, std::string* error = nullptr);
bool bake_scene(const BakeInputs& inputs, std::vector<std::uint8_t>& out_blob,
                std::string* error = nullptr);

}  // namespace dolly::pose_bake

extern "C" DOLLY_POSE_BAKE_EXPORT int dolly_bake_scene(
    const std::uint8_t* sandbox_buf, std::uint32_t sandbox_size,
    const std::uint8_t* rig_buf, std::uint32_t rig_size,
    const std::uint8_t* anim_buf, std::uint32_t anim_size,
    const std::uint8_t* constraints_buf, std::uint32_t constraints_size,
    const char* vpk_path_utf8, float fps, float start_s, float end_s, float cloth_prewarm_s,
    const char* out_bake_path_utf8, char* err_buf, std::uint32_t err_cap) noexcept;
