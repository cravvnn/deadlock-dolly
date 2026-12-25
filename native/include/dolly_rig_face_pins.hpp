#pragma once
// Clean-room 14-pin 3D viewport facial controls for Stage and Replay actors.
//
// Pure math over dolly_rig_pose.hpp and dolly_rig_expressions.hpp (no Windows,
// no engine). Computes two-tier world-space facial pin anchors (live FaceRig
// bone centroids with skin-surface offset, falling back to eye-span head-frame
// proportions for morph-only heroes), asymmetric FaceLR / X-Mirror channel
// deltas, Kara auto-fade metrics, and atomic Action 270 wire packing.
#include "dolly_rig_expressions.hpp"
#include "dolly_rig_pose.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace dolly::rig {

enum class FacePinId : std::uint8_t {
    EyeAim = 0,
    BrowL,
    BrowR,
    LidL,
    LidR,
    CheekL,
    CheekR,
    Nose,
    MouthCornerL,
    MouthCornerR,
    UpperLip,
    LowerLip,
    Jaw,
    Tongue,
    Count
};

inline constexpr std::size_t kFacePinCount = std::size_t(FacePinId::Count);

struct FacePinAnchor {
    float world_pos[3]{};
    std::uint32_t feature_mask = 0;
    bool valid = false;
    bool tier1_bone = false;
    std::uint8_t side = 0; // 0 = center, 1 = left, 2 = right
};

struct FacePinFrame {
    float head_world[3]{};
    float eye_mid_world[3]{};
    float forward_world[3]{};
    float left_world[3]{};
    float up_world[3]{};
    float eye_span_world = 0.0f;
    bool valid = false;
    std::array<FacePinAnchor, kFacePinCount> pins{};
};

const char* face_pin_label(FacePinId id) noexcept;
std::uint32_t face_pin_features(FacePinId id) noexcept;
std::uint8_t face_pin_side(FacePinId id) noexcept;

// Two-tier clean-room anchor resolver: runs once per solve for a rigged hero
// after world_frames are computed. Returns valid=false when in Bind preview or
// when no head / face features exist on the hero.
FacePinFrame resolve_face_pins(const Skeleton& bind_skeleton,
                               const std::vector<BoneTransform>& bind_model,
                               const std::vector<BoneTransform>& world_frames,
                               const ExpressionRig& expr, const Pose* pose,
                               std::uint32_t combined_features) noexcept;

// Smoothstep auto-fade for Kara tiny face pins:
//   * hides pins when hero eye span on screen is too small (< 28 px scaled)
//   * fades pins smoothly as the head turns away from the camera
float face_pin_span_alpha(float eye_span_px, float ui_scale) noexcept;
float face_pin_facing_alpha(const float forward_world[3], const float head_world[3],
                            const double camera_world[3]) noexcept;
float face_pin_scale(float eye_span_px, float ui_scale, float bone_dot_scale) noexcept;

// Head-tangent drag update: dx_head_left and dy_head_up are normalized drag
// displacements in eye-span units along the projected head-left and head-up
// axes (positive dx_head_left = hero's anatomical left, positive dy_head_up =
// hero's anatomical up). Writes updated Detail array and optional compact
// readout label (e.g., "Brow L +42%").
bool apply_face_pin_drag(FacePinId pin, const std::array<std::int8_t, kDetailCount>& start_details,
                         float dx_head_left, float dy_head_up, bool x_mirror,
                         std::array<std::int8_t, kDetailCount>& out_details,
                         char* readout = nullptr, std::size_t readout_cap = 0) noexcept;

// Double-click reset for one pin's affected channels (symmetric if x_mirror).
bool reset_face_pin_channels(FacePinId pin, bool x_mirror,
                             std::array<std::int8_t, kDetailCount>& details) noexcept;

// Atomic Action 270 (SceneSandboxRigFacePins) codec: packs up to 8 changed
// (detail_id: uint8, val + 128: uint8) pairs into pose[0..3] (2 pairs per
// exact integer double < 2^32), pose[4..5] = 0, pose[6] = undo_merge_mode.
struct FacePinDelta {
    std::uint8_t detail_id = 0;
    std::int8_t value = 0;
};

std::size_t pack_face_pin_action(const std::array<std::int8_t, kDetailCount>& before,
                                 const std::array<std::int8_t, kDetailCount>& after,
                                 int merge_mode, double out_pose[7]) noexcept;

bool unpack_face_pin_action(const double pose[7], std::vector<FacePinDelta>& out_deltas,
                            int& out_merge_mode) noexcept;

} // namespace dolly::rig
