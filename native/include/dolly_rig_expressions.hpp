#pragma once
#include "dolly_rig_pose.hpp"

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace dolly::rig {

inline constexpr std::uint32_t kFeatureHandL = 1u << 0;
inline constexpr std::uint32_t kFeatureHandR = 1u << 1;
inline constexpr std::uint32_t kFeatureEyes = 1u << 2;
inline constexpr std::uint32_t kFeatureBlink = 1u << 3;
inline constexpr std::uint32_t kFeatureSmile = 1u << 4;
inline constexpr std::uint32_t kFeatureBrows = 1u << 5;
inline constexpr std::uint32_t kFeatureJaw = 1u << 6;
inline constexpr std::uint32_t kFeatureJawOpen = kFeatureJaw;
inline constexpr std::uint32_t kFeatureKrill = 1u << 7;
inline constexpr std::uint32_t kFeatureWings = 1u << 8;
inline constexpr std::uint32_t kFeatureTail = 1u << 9;
inline constexpr std::uint32_t kFeatureLips = 1u << 10;
inline constexpr std::uint32_t kFeatureNose = 1u << 11;
inline constexpr std::uint32_t kFeatureTongue = 1u << 12;
inline constexpr std::uint32_t kFeatureSquint = 1u << 13;
inline constexpr std::uint32_t kFeatureJawSide = 1u << 14;
inline constexpr std::uint32_t kFeatureHands = kFeatureHandL | kFeatureHandR;
inline constexpr std::uint32_t kFeatureFace = kFeatureEyes | kFeatureBlink | kFeatureSmile |
                                              kFeatureBrows | kFeatureJaw | kFeatureJawSide |
                                              kFeatureLips | kFeatureNose | kFeatureTongue |
                                              kFeatureSquint;
inline constexpr std::uint32_t kFeatureExtras = kFeatureKrill | kFeatureWings | kFeatureTail;

enum class Finger : std::uint8_t { Thumb = 0, Index, Middle, Ring, Pinky, Count };
inline constexpr std::size_t kFingerCount = std::size_t(Finger::Count);
inline constexpr std::size_t kMaxFingerJoints = 4;
inline constexpr std::size_t kMaxWingJoints = 4;
inline constexpr std::size_t kMaxWingRibs = 4;
inline constexpr std::size_t kMaxTailJoints = 24;
inline constexpr std::size_t kMaxTongueJoints = 6;

struct FingerChain {
    int bones[kMaxFingerJoints]{-1, -1, -1, -1};
    int count = 0;
};
struct HandRig {
    int hand = -1;
    FingerChain fingers[kFingerCount];
    bool usable() const noexcept;
    int inner_knuckle() const noexcept;
    int outer_knuckle() const noexcept;
};

enum class FacePart : std::uint8_t {
    LidUpper = 0,
    LidLower,
    BrowInner,
    BrowMid,
    BrowOuter,
    CornerUpper,
    CornerLower,
    Cheek,
    LipUpper,
    LipLower,
    Squint,
    AboveEye,
    Forehead,
    Nose,
    Cheekbone,
    Chin,
    Count
};
inline constexpr std::size_t kFacePartCount = std::size_t(FacePart::Count);
struct FaceBone {
    int bone = -1;
    FacePart part = FacePart::LidUpper;
    int tip = -1;
    std::uint8_t zone = 0;
};
struct FaceCalibration {
    float max_yaw_in = 24.0f;
    float max_yaw_out = 24.0f;
    float max_pitch_up = 16.0f;
    float max_pitch_down = 18.0f;
    float lid_track_up = 0.15f;
    float lid_track_down = 0.30f;
    float jaw_max_deg = 25.0f;
    bool bone_jaw = true;
    bool bone_eyes = true;
    bool bone_tongue = true;
};
struct MouthProp {
    int bone = -1;
    float share = 0.5f;
};
struct FaceRig {
    int head = -1;
    int eyes[2]{-1, -1};
    int jaw = -1;
    std::vector<FaceBone> bones;
    std::vector<int> tongue;
    int tongue_end = -1;
    std::vector<MouthProp> mouth_props;
    FaceCalibration calibration;
};

struct KrillRig {
    int head = -1;
    std::vector<int> neck;
    std::vector<int> spine;
    int arm_upper[2]{-1, -1};
};

struct WingRig {
    int bones[2][kMaxWingJoints]{{-1, -1, -1, -1}, {-1, -1, -1, -1}};
    int count[2]{};
    int tip[2]{-1, -1};
    int ribs[2][kMaxWingRibs]{{-1, -1, -1, -1}, {-1, -1, -1, -1}};
    int rib_joint[2][kMaxWingRibs]{};
    float rib_share[2][kMaxWingRibs]{};
    int rib_count[2]{};
};

struct ExpressionRig {
    HandRig hands[2];
    FaceRig face;
    KrillRig krill;
    WingRig wings;
    std::vector<int> tail;
    std::uint32_t features = 0;
    std::size_t bone_count = 0;
    bool morph_jaw = false;

    bool fits(const Skeleton& skeleton) const noexcept { return bone_count == skeleton.size(); }
};

bool finger_name(std::string_view name, Finger& finger, int& joint, Side& side,
                 bool* extra = nullptr) noexcept;
bool eye_name(std::string_view name, Side& side) noexcept;

bool face_part_name(std::string_view name, FacePart& part) noexcept;

FaceCalibration face_calibration(std::string_view model_path) noexcept;

ExpressionRig build_expression_rig(const Skeleton& bind, const std::vector<BoneClass>& classes,
                                   const RigMap& map, std::string_view model_path = {},
                                   const std::vector<std::uint8_t>* bone_deforms = nullptr);
std::uint32_t detail_mask(std::uint32_t features) noexcept;
bool has_face_presets(std::uint32_t features) noexcept;
bool face_preset_supported(FacePreset preset, std::uint32_t features) noexcept;

struct FaceChannels {
    float blink[2]{};
    float squint[2]{};
    float smile[2]{};
    float cheek[2]{};
    float brows[2]{};
    float tilt = 0;
    float sneer = 0;
    float pucker = 0;
    float upper_lip = 0;
    float lower_lip = 0;
    float press = 0;
    float chin = 0;
    float forehead = 0;
    float jaw = 0;
    float jaw_side = 0;
    float tongue = 0;
    bool any_translation() const noexcept;
    bool any_rotation() const noexcept;
};
FaceChannels face_channels(const Pose& pose) noexcept;
struct FaceLive {
    bool parts[kFacePartCount]{};
    bool jaw = false;
    bool tongue = false;
    bool eyes = false;
};
FaceLive face_live(const Pose& pose, const ExpressionRig& rig) noexcept;

inline constexpr float kEyeMaxYaw = 35.0f;
inline constexpr float kEyeMaxPitch = 25.0f;
inline constexpr float kEyeTotalYaw = 40.0f;
inline constexpr float kEyeTotalPitch = 30.0f;
inline constexpr float kHeadFollowMaxYaw = 70.0f;
inline constexpr float kHeadFollowMaxPitch = 40.0f;
inline constexpr float kLookFadeStart = 90.0f;
inline constexpr float kLookFadeEnd = 135.0f;

struct LookTarget {
    bool valid = false;
    float position[3]{};
};
bool look_target(const BoneTransform& root, const double world[3], LookTarget& out) noexcept;

bool shape_skeleton(const Skeleton& base, const Skeleton& bind, const ExpressionRig& rig,
                    const Pose& pose, Skeleton& out, const Skeleton* reference = nullptr);

std::vector<Quat> character_deltas(const Skeleton& base, const RigMap& map,
                                   const ExpressionRig* rig, const Pose& pose,
                                   const LookTarget* look,
                                   const Skeleton* reference = nullptr,
                                   const Skeleton* face_reference = nullptr);

bool palm_normal(const std::vector<BoneTransform>& model, const HandRig& hand, int side,
                 float out[3]) noexcept;
bool head_frame(const std::vector<BoneTransform>& model, const Skeleton& skeleton,
                const FaceRig& face, float forward[3], float up[3],
                const Quat* carry = nullptr) noexcept;
bool face_head_axes(const std::vector<BoneTransform>& rest, const Skeleton& base,
                    const FaceRig& face, float forward[3], float left[3], float up[3],
                    float& scale, const Quat* carry = nullptr) noexcept;

struct EyeAim {
    float yaw = 0.0f;
    float pitch = 0.0f;
    float weight = 1.0f;
};
EyeAim aim_angles(const float direction[3], const float forward[3], const float up[3],
                  float max_yaw, float max_pitch) noexcept;
Quat aim_quat(const float forward[3], const float up[3], float yaw, float pitch) noexcept;

}
