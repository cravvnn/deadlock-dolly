#pragma once
// Animation Layers (DLYLAY01, 128 KiB): non-destructive Override / Additive
// pose layers with masked body-region blending, keyable weight curves, Solo /
// Mute state, and deterministic 7-stage evaluation.
//
// Everything here is engine-free and allocation-light so both the Windows
// runtime (dolly_scene_sandbox_runtime_win.cpp) and headless tests / DollyBake
// evaluate the exact same layer stack.
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>
#include "dolly_anim_timeline.hpp"
#include "dolly_rig_pose.hpp"

namespace dolly::anim_layers {

inline constexpr char kWireMagic[8] = {'D', 'L', 'Y', 'L', 'A', 'Y', '0', '1'};
inline constexpr std::uint32_t kWireAbi = 1;
inline constexpr std::size_t kPageOffset = 2400256; // strictly after DLYFX003
inline constexpr std::size_t kPageBytes = 131072;   // 128 KiB
inline constexpr std::size_t kMaxLayers = 128;
inline constexpr std::size_t kMaxLayersPerChar = 8;
inline constexpr std::size_t kMaxWeightKeys = 512;
inline constexpr std::size_t kMaxPoseKeys = 512;
inline constexpr std::size_t kMaxPoseRows = 6144;
inline constexpr std::size_t kNameBytes = 20;

enum class LayerMode : std::uint8_t { Override = 0, Additive = 1, Count };
enum class LayerMask : std::uint8_t {
    Full = 0,
    UpperBody = 1,
    LowerBody = 2,
    Arms = 3,
    Head = 4,
    Face = 5,
    Count
};
inline constexpr const char* kMaskLabels[] = {"Full", "Upper", "Lower", "Arms", "Head", "Face"};
static_assert(sizeof(kMaskLabels) / sizeof(kMaskLabels[0]) == std::size_t(LayerMask::Count),
              "One label per layer mask");

inline constexpr std::uint32_t kLayerAdditive = 1u << 0;
inline constexpr std::uint32_t kLayerMuted = 1u << 1;
inline constexpr std::uint32_t kLayerSolo = 1u << 2;
inline constexpr std::uint32_t kLayerLocked = 1u << 3;
inline constexpr std::uint32_t kLayerActive = 1u << 4;
inline constexpr std::uint32_t kLayerMaskShift = 5u;
inline constexpr std::uint32_t kLayerMaskBits = 0x7u << kLayerMaskShift;
inline constexpr std::uint32_t kLayerFlagsValid =
    kLayerAdditive | kLayerMuted | kLayerSolo | kLayerLocked | kLayerActive | kLayerMaskBits;

#pragma pack(push, 1)
struct WireHeader {
    char magic[8];
    std::uint32_t sequence;
    std::uint32_t abi;
    std::uint32_t flags;
    std::uint32_t layer_count;
    std::uint32_t weight_key_count;
    std::uint32_t pose_key_count;
    std::uint32_t pose_row_count;
    std::uint32_t reserved;
};
struct LayerWireDesc {
    std::uint32_t layer_id;
    std::uint32_t uid;
    std::uint32_t flags;
    std::uint32_t order;
    float weight;
    std::uint32_t first_weight_key;
    std::uint32_t weight_key_count;
    std::uint32_t first_pose_key;
    std::uint32_t pose_key_count;
    char name[kNameBytes];
};
struct WeightKeyWire {
    float time;
    float weight;
    std::uint32_t easing;
};
struct PoseKeyWire {
    std::uint32_t key_id;
    float time;
    std::uint32_t easing;
    std::uint32_t first_row;
    std::uint32_t row_count;
};
struct WireBlock {
    WireHeader header;
    LayerWireDesc layers[kMaxLayers];
    WeightKeyWire weight_keys[kMaxWeightKeys];
    PoseKeyWire pose_keys[kMaxPoseKeys];
    anim::WirePoseRow rows[kMaxPoseRows];
};
#pragma pack(pop)

static_assert(sizeof(WireHeader) == 40, "DLYLAY01 header size");
static_assert(offsetof(WireHeader, sequence) == 8, "DLYLAY01 seqlock offset");
static_assert(sizeof(LayerWireDesc) == 56, "LayerWireDesc is 56 bytes");
static_assert(sizeof(WeightKeyWire) == 12, "WeightKeyWire is 12 bytes");
static_assert(sizeof(PoseKeyWire) == 20, "PoseKeyWire is 20 bytes");
static_assert(sizeof(WireBlock) <= kPageBytes, "DLYLAY01 fits 128 KiB page");

struct WeightKey {
    double time = 0.0;
    float weight = 1.0f;
    std::uint32_t easing = 1u;
};

struct LayerPoseKey {
    std::uint32_t key_id = 0;
    double time = 0.0;
    std::uint32_t easing = 1u;
    rig::Pose pose;
};

struct Layer {
    std::uint32_t layer_id = 0;
    std::uint32_t uid = 0;
    std::string name;
    LayerMode mode = LayerMode::Additive;
    LayerMask mask = LayerMask::Full;
    std::uint32_t order = 0;
    float weight = 1.0f;
    bool muted = false;
    bool solo = false;
    bool locked = false;
    bool active = false;
    std::vector<WeightKey> weight_keys;
    std::vector<LayerPoseKey> pose_keys;
};

struct LayerStack {
    std::uint32_t sequence = 0;
    std::uint32_t rejected = 0;
    std::vector<Layer> layers;

    bool has_layers(std::uint32_t uid) const noexcept;
    const Layer* active_layer(std::uint32_t uid) const noexcept;
    const Layer* find_layer(std::uint32_t uid, std::uint32_t layer_id) const noexcept;
};

bool decode(const WireBlock& block, LayerStack& out);

// Check whether a bone region/role or detail group is included in a mask.
bool mask_allows_region(LayerMask mask, rig::Region region, rig::Role role) noexcept;
bool mask_allows_face(LayerMask mask) noexcept;
bool mask_allows_hands(LayerMask mask) noexcept;
bool mask_allows_extras(LayerMask mask) noexcept;
bool mask_allows_control(LayerMask mask, int control_index) noexcept;

// Evaluate a single layer's weight curve at `time` (multiplied by layer.weight).
float evaluate_layer_weight(const Layer& layer, double time) noexcept;

// Evaluate a single layer's interpolated pose at `time`. Returns false if the
// layer has no pose keys.
bool evaluate_layer_pose(const Layer& layer, double time, rig::Pose& out) noexcept;

// Compose all active layers for `uid` onto `base_pose` at `time`, honoring
// Solo > Mute, order, mode (Override vs Additive), weight curves, and masks.
// `classes` (optional) enables exact per-bone mask filtering; if null, bone
// overrides are classified by name via `rig::classify_name`.
rig::Pose evaluate_stack(const LayerStack& stack, std::uint32_t uid, double time,
                         const rig::Pose& base_pose,
                         const rig::Skeleton* skeleton = nullptr,
                         const std::vector<rig::BoneClass>* classes = nullptr);

// Pure SO(3) helpers matching Dolly's Source 2 Euler convention (roll, pitch, yaw).
rig::Quat euler_deg_to_quat(float pitch_deg, float yaw_deg, float roll_deg) noexcept;
void quat_to_euler_deg(const rig::Quat& q, float& pitch_deg, float& yaw_deg,
                       float& roll_deg) noexcept;
rig::Quat quat_mul(const rig::Quat& a, const rig::Quat& b) noexcept;
rig::Quat quat_slerp(const rig::Quat& a, const rig::Quat& b, float u) noexcept;

} // namespace dolly::anim_layers
