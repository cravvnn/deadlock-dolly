#pragma once
// Animation timeline (the bottom dock's Anim mode): the DLYANM01 wire block,
// its decode and the pure evaluator the runtime runs every game tick.
//
// Time is shot seconds, 0 .. duration (1 .. 300 s, 10 s by default), so the
// same timeline plays in Replay mode and on a future stage. Three track kinds:
//   * clip strips per character: a stock clip placed at `start` for `length`
//     seconds from `trim_in` at `speed`; two strips that overlap on one
//     character crossfade across the overlap (rotations slerp, positions lerp);
//   * whole-pose keys per character: quick controls, hands / face / extras,
//     limb IK and bone overrides, interpolated between the surrounding keys;
//   * whole-pose keys also carry the character's cloth settings (stiffness,
//     damping, gravity and wind lerp; on / freeze / tails step at the middle);
//   * move keys per placed item (characters, props, lights): position, angles
//     (shortest way round), scale, visibility (steps at the middle) and, for
//     lights, intensity, color, radius, cone angles and softness.
// Everything here is engine-free and allocation-light; the Windows runtime
// samples clips and writes palettes, this file only says what to show.
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>
#include "dolly_rig_pose.hpp"

namespace dolly::anim {

inline constexpr char kWireMagic[8] = {'D', 'L', 'Y', 'A', 'N', 'M', '0', '1'};
// ABI 3 appends a light key's softness (76-byte move keys). ABI 4 lets a
// key's easing word carry custom Bezier handles (kEasingBezier); the layout
// is unchanged, so an ABI 3 block still decodes (presets only).
inline constexpr std::uint32_t kWireAbi = 4;
inline constexpr std::uint32_t kWireAbiPresets = 3;
inline constexpr std::size_t kPageBytes = 65536;
inline constexpr std::size_t kMaxStrips = 64;
inline constexpr std::size_t kMaxPoseKeys = 128;
inline constexpr std::size_t kMaxMoveKeys = 256;
inline constexpr std::size_t kMaxPoseRows = 2048;
// One pose key carries at most one DLYRIG01 character's worth of rows.
inline constexpr std::size_t kMaxRowsPerKey = rig::kWireMaxRows;

inline constexpr float kDurationMin = 1.0f;
inline constexpr float kDurationMax = 300.0f;
inline constexpr float kDurationDefault = 15.0f;
inline constexpr double kDefaultLoopEnd = 10.0;
inline constexpr float kStripMinLength = 0.05f;
inline constexpr float kTrimMax = rig::kClipMaxTime;

inline constexpr std::uint32_t kFlagLoop = 1, kFlagAutoKey = 2;
inline constexpr std::uint32_t kHeaderFlags = kFlagLoop | kFlagAutoKey;
enum class StripMask : std::uint8_t {
    Full = 0,
    UpperBody = 1,
    LowerBody = 2,
    Arms = 3,
    Head = 4,
    Count
};
inline constexpr const char* kStripMaskLabels[] = {"Full", "Upper Body", "Lower Body", "Arms",
                                                   "Head"};
inline constexpr std::uint32_t kStripLoop = 1, kStripInPlace = 2;
inline constexpr std::uint32_t kStripMaskShift = 2;
inline constexpr std::uint32_t kStripMaskBits = 0x7u << kStripMaskShift;
inline constexpr std::uint32_t kStripAdditive = 1u << 5;
enum class AdditiveRef : std::uint8_t { Bind = 0, ClipFirstFrame = 1, Identity = 2, Count };
inline constexpr std::uint32_t kStripAdditiveRefShift = 6;
inline constexpr std::uint32_t kStripAdditiveRefBits = 0x3u << kStripAdditiveRefShift;
inline constexpr std::uint32_t kStripWeightShift = 8;
inline constexpr std::uint32_t kStripWeightBits = 0xFFu << kStripWeightShift;
inline constexpr std::uint32_t kStripFlags = kStripLoop | kStripInPlace | kStripMaskBits |
                                             kStripAdditive | kStripAdditiveRefBits |
                                             kStripWeightBits;

inline constexpr bool strip_drives_legs(StripMask mask) noexcept {
    return mask == StripMask::Full || mask == StripMask::LowerBody;
}

inline StripMask strip_mask_from_flags(std::uint32_t flags) noexcept {
    const std::uint32_t raw = (flags & kStripMaskBits) >> kStripMaskShift;
    return raw < std::uint32_t(StripMask::Count) ? StripMask(raw) : StripMask::Full;
}
inline AdditiveRef strip_additive_ref_from_flags(std::uint32_t flags) noexcept {
    const std::uint32_t raw = (flags & kStripAdditiveRefBits) >> kStripAdditiveRefShift;
    return raw < std::uint32_t(AdditiveRef::Count) ? AdditiveRef(raw) : AdditiveRef::Bind;
}
inline float strip_weight_from_flags(std::uint32_t flags) noexcept {
    const std::uint32_t raw = (flags & kStripWeightBits) >> kStripWeightShift;
    if (raw == 0)
        return 1.0f;
    return std::min(1.0f, float(raw - 1u) / 100.0f);
}
inline std::uint32_t pack_strip_flags(bool loop, bool in_place, StripMask mask = StripMask::Full,
                                      bool additive = false, float weight = 1.0f,
                                      AdditiveRef additive_ref = AdditiveRef::Bind) noexcept {
    std::uint32_t f = (loop ? kStripLoop : 0u) | (in_place ? kStripInPlace : 0u);
    if (mask != StripMask::Full && mask < StripMask::Count)
        f |= (std::uint32_t(mask) << kStripMaskShift);
    if (additive)
        f |= kStripAdditive;
    if (additive_ref != AdditiveRef::Bind && additive_ref < AdditiveRef::Count)
        f |= (std::uint32_t(additive_ref) << kStripAdditiveRefShift);
    const float clamped = weight < 0.0f ? 0.0f : (weight > 1.0f ? 1.0f : weight);
    if (clamped < 0.995f) {
        const std::uint32_t enc = 1u + std::uint32_t(clamped * 100.0f + 0.5f);
        f |= (enc << kStripWeightShift);
    }
    return f;
}
inline constexpr std::uint32_t kMoveLight = 1, kMoveHidden = 2;
inline constexpr std::uint32_t kMoveFlags = kMoveLight | kMoveHidden;
inline constexpr float kRadiusMin = 16.0f, kRadiusMax = 16384.0f;
inline constexpr float kInnerConeMax = 89.0f, kOuterConeMin = 1.0f, kOuterConeMax = 89.5f;

enum class Easing : std::uint8_t { Linear = 0, Smooth = 1, Step = 2, Count };
inline constexpr const char* kEasingLabels[] = {"Linear", "Smooth", "Step"};

// Custom ease of a key's outgoing segment (After Effects style Bezier
// handles): the cubic Bezier from (0, 0) through (x1, y1) and (x2, y2) to
// (1, 1), x the segment's time and y its progress. x1 / x2 stay in [0, 1] (so
// time runs one way) and y1 / y2 in [-0.5, 1.5] (a little anticipation or
// overshoot). Off, the key's Easing preset applies. Handles ride the wire
// quantized (x in 1/127 steps, y in 1/127 steps around 0), so the editor rounds
// them to that grid and both sides evaluate the very same curve.
inline constexpr float kBezierYMin = -0.5f, kBezierYMax = 1.5f;
struct BezierEase {
    bool on = false;
    float x1 = 0.0f, y1 = 0.0f, x2 = 1.0f, y2 = 1.0f;
    bool same(const BezierEase& other) const noexcept {
        return on == other.on && x1 == other.x1 && y1 == other.y1 && x2 == other.x2 &&
               y2 == other.y2;
    }
};
// The wire easing word of a Bezier key: bit 31 set, bit 30 clear, x1 in bits
// 0..6 (k / 127), y1 in 7..14 ((k - 64) / 127), x2 in 15..21, y2 in 22..29.
inline constexpr std::uint32_t kEasingBezier = 0x80000000u;
// Clamped onto the wire grid (non-finite handles fall back to Linear's).
BezierEase quantize_bezier(double x1, double y1, double x2, double y2) noexcept;
std::uint32_t pack_bezier(const BezierEase& ease) noexcept;
bool unpack_bezier(std::uint32_t word, BezierEase& out) noexcept;
BezierEase bezier_preset(Easing easing) noexcept;
bool bezier_linear(const BezierEase& ease) noexcept;
double bezier_ease(double x1, double y1, double x2, double y2, double u) noexcept;

#pragma pack(push, 1)
struct WireHeader {
    char magic[8];
    std::uint32_t sequence;
    std::uint32_t abi;
    std::uint32_t flags;
    std::uint32_t strip_count;
    std::uint32_t pose_count;
    std::uint32_t move_count;
    std::uint32_t row_count;
    std::uint32_t playhead_epoch;
    float duration;
    float playhead;
};
struct WireStrip {
    std::uint32_t uid;
    std::uint32_t clip_id;
    std::uint32_t flags;
    float start;
    float length;
    float trim_in;
    float speed;
};
struct WirePoseKey {
    std::uint32_t uid;
    std::uint32_t easing;
    std::uint32_t first;
    std::uint32_t count;
    float time;
};
struct WireMoveKey {
    std::uint32_t uid;
    std::uint32_t easing;
    std::uint32_t flags;
    float time;
    float position[3];
    float angles[3];
    float scale;
    float intensity;
    float color[3];
    float radius;
    float inner_cone;
    float outer_cone;
    float softness;    // light softness 0..1 (ABI 3)
};
// A pose payload row: a DLYRIG01 row without its uid.
struct WirePoseRow {
    std::uint32_t key;
    float value[3];
};
struct WireBlock {
    WireHeader header;
    WireStrip strips[kMaxStrips];
    WirePoseKey poses[kMaxPoseKeys];
    WireMoveKey moves[kMaxMoveKeys];
    WirePoseRow rows[kMaxPoseRows];
};
#pragma pack(pop)
static_assert(sizeof(WireHeader) == 48, "DLYANM01 header is 48 bytes");
static_assert(sizeof(WireStrip) == 28, "DLYANM01 strip is 28 bytes");
static_assert(sizeof(WirePoseKey) == 20, "DLYANM01 pose key is 20 bytes");
static_assert(sizeof(WireMoveKey) == 76, "DLYANM01 move key is 76 bytes");
static_assert(sizeof(WirePoseRow) == 16, "DLYANM01 pose row is 16 bytes");
static_assert(sizeof(WireBlock) == 56624, "DLYANM01 block is 56,624 bytes");
static_assert(sizeof(WireBlock) <= kPageBytes, "DLYANM01 fits its 64 KiB page");

struct Strip {
    std::uint32_t uid = 0;
    std::uint32_t clip_id = 0;
    float start = 0.0f;
    float length = 1.0f;
    float trim_in = 0.0f;
    float speed = 1.0f;
    bool loop = true;
    bool in_place = true;
    StripMask mask = StripMask::Full;
    bool additive = false;
    AdditiveRef additive_ref = AdditiveRef::Bind;
    float weight = 1.0f;
    float end() const noexcept { return start + length; }
};
struct PoseKey {
    std::uint32_t uid = 0;
    float time = 0.0f;
    Easing easing = Easing::Smooth;
    BezierEase bezier;
    rig::Pose pose;
    bool cloth = false;
};
struct MoveKey {
    std::uint32_t uid = 0;
    float time = 0.0f;
    Easing easing = Easing::Linear;
    BezierEase bezier;
    float position[3]{};
    float angles[3]{};
    float scale = 1.0f;
    bool visible = true;
    bool light = false;
    float intensity = 1.0f;
    float color[3]{1.0f, 1.0f, 1.0f};
    float radius = 0.0f;
    float inner_cone = 0.0f;
    float outer_cone = 0.0f;
    float softness = 0.0f;
};

struct Timeline {
    std::uint32_t sequence = 0;
    std::uint32_t rejected = 0;
    std::uint32_t playhead_epoch = 0;
    float duration = kDurationDefault;
    float playhead = 0.0f;
    bool loop = true;
    bool autokey = false;
    std::vector<Strip> strips;
    std::vector<PoseKey> poses;
    std::vector<MoveKey> moves;
    // The latest Stage FX cue end (dolly_stage_fx.hpp, DLYFX001) and camera cut
    // end (dolly_camera_cuts.hpp, DLYCUT01), set by the editor worker beside
    // each decode: cues or cuts alone keep the clock, Play and the playback end
    // alive. 0 without them; never on the DLYANM01 wire.
    float fx_end = 0.0f;
    float cuts_end = 0.0f;

    bool active() const noexcept {
        return !strips.empty() || !poses.empty() || !moves.empty() || fx_end > 0.0f ||
               cuts_end > 0.0f;
    }
    bool has_strips(std::uint32_t uid) const noexcept;
    bool has_poses(std::uint32_t uid) const noexcept;
    bool has_moves(std::uint32_t uid) const noexcept;
};

// Whole-block decode. A bad header (magic, ABI, odd sequence, counts past the
// arrays, a duration out of range, a non-finite or out-of-range playhead,
// stray flags) rejects the block. A bad row is skipped and counted: zero uid,
// zero clip id, non-finite or out-of-range time / length / trim / speed, an
// unknown easing, stray flags, a payload past the rows or one DLYRIG01 would
// reject.
bool decode(const WireBlock& block, Timeline& out);

float ease(Easing easing, float u) noexcept;
float ease(Easing easing, const BezierEase& bezier, float u) noexcept;
float lerp_angle(float a, float b, float u) noexcept;
rig::Quat slerp(const rig::Quat& a, const rig::Quat& b, float u) noexcept;
rig::BoneTransform blend(const rig::BoneTransform& a, const rig::BoneTransform& b,
                         float u) noexcept;
bool blend_frames(const rig::BoneTransform* a, const rig::BoneTransform* b, std::size_t count,
                  float u, rig::BoneTransform* out) noexcept;
bool bone_in_strip_mask(const rig::BoneClass& cls, StripMask mask) noexcept;
bool blend_frames_masked(const rig::BoneTransform* base, const rig::BoneTransform* overlay,
                         const rig::BoneTransform* rest, const rig::BoneClass* classes,
                         std::size_t count, StripMask mask, bool additive, float weight,
                         rig::BoneTransform* out) noexcept;

double wrap_time(double time, double duration, bool loop) noexcept;
// A placed clock (a playhead jump, a scrub, a camera shot's time, the idle
// clock): a time inside [0, duration] stays where it is, so End (== duration)
// holds the end even with Loop on; outside it, wrap_time. Only playback
// running past its end wraps to the front (advance_playback).
double seek_time(double time, double duration, bool loop) noexcept;

double content_end(const Timeline& timeline) noexcept;
inline constexpr double kPlaybackEndMin = 1e-3;
double playback_end(const Timeline& timeline) noexcept;
// One Play (or replay) step of the clock: `time` advanced by `step`. Loop on
// wraps into [0, play_end), a clock already past play_end included. Loop off
// stops at play_end when it crosses it (`ended`); a clock already past
// play_end (scrubbed there) runs on to the duration and ends there; one at
// play_end holds there.
double advance_playback(double time, double step, double play_end, double duration, bool loop,
                        bool& ended) noexcept;
double advance_playback_range(double time, double step, double loop_start, double loop_end,
                              double duration, bool loop, bool& ended) noexcept;

std::vector<double> snap_landmarks(const Timeline& timeline);
inline constexpr double kSnapRadiusPx = 10.0;
bool snap_time(const std::vector<double>& landmarks, double time, double px_per_second,
               double radius_px, double duration, double& out) noexcept;

inline bool adopts_playhead(bool adopted_before, double adopted_playhead,
                            std::uint32_t adopted_epoch, double playhead,
                            std::uint32_t playhead_epoch) noexcept {
    return !adopted_before || playhead_epoch != adopted_epoch || playhead != adopted_playhead;
}

struct ClipLayer {
    const Strip* strip = nullptr;
    double clip_time = 0.0;
    float weight = 1.0f;
    std::size_t index = 0;
    bool hold = false;
};
double strip_clip_time(const Strip& strip, double t) noexcept;
float crossfade_weight(const Strip& a, const Strip& b, double t) noexcept;
// The clip-local seconds a strip holds once it has ended: a hair before its
// end, so a looping clip holds its last frame rather than wrapping to frame 0.
inline constexpr double kHoldLead = 1e-4;
double hold_clip_time(const Strip& strip) noexcept;
inline constexpr std::size_t kMaxActiveClips = 6;
std::size_t clip_layers(const Timeline& timeline, std::uint32_t uid, double t,
                        ClipLayer* out, std::size_t cap) noexcept;
inline std::size_t clip_layers(const Timeline& timeline, std::uint32_t uid, double t,
                               ClipLayer out[2]) noexcept {
    return clip_layers(timeline, uid, t, out, 2);
}

inline constexpr float kChainBlendDefault = 0.15f;
inline constexpr float kChainBlendMax = 1.0f;
inline constexpr float kChainBlendShare = 0.4f;
float chain_blend(float blend, float previous_length, float length) noexcept;
struct ChainPlan {
    float start = 0.0f;
    float length = 0.0f;
    float blend = 0.0f;
    float duration = 0.0f;
    std::size_t after = 0;
    bool chained = false;
    bool ok = false;
};
ChainPlan plan_chain(const Timeline& timeline, std::uint32_t uid, float length,
                     float blend, float at_time = std::numeric_limits<float>::quiet_NaN()) noexcept;
std::vector<std::size_t> chain_order(const Timeline& timeline, std::uint32_t uid);

struct Planar {
    float x = 0.0f, y = 0.0f, yaw = 0.0f;
};
Planar compose(const Planar& a, const Planar& b) noexcept;
Planar inverse(const Planar& a) noexcept;
Planar planar_of(const rig::BoneTransform& transform) noexcept;
rig::BoneTransform planar_transform(const Planar& planar) noexcept;
using RootMotion = bool (*)(void* context, const Strip& strip, double clip_time, Planar& out);
// Continuous root motion: the ground offset strip `index` plays under, so a
// travelling strip starts where the one before it is at the moment it comes
// in (its start, or the earlier strip's end after a gap) and nothing snaps
// back to the origin. A hand-off between two In place strips carries nothing,
// so an all In place chain stays exactly where it was. Identity for the
// first strip; false (identity) while a clip's motion is still unknown.
bool chain_offset(const Timeline& timeline, std::size_t index, RootMotion motion, void* context,
                  Planar& out);

rig::Pose blend_pose(const rig::Pose& a, const rig::Pose& b, float u);
bool evaluate_pose(const Timeline& timeline, std::uint32_t uid, double t, rig::Pose& out);
rig::ClothSettings blend_cloth(const rig::ClothSettings& a, const rig::ClothSettings& b,
                               float u) noexcept;
bool evaluate_cloth(const Timeline& timeline, std::uint32_t uid, double t,
                    rig::ClothSettings& out) noexcept;

struct MoveSample {
    float position[3]{};
    float angles[3]{};
    float scale = 1.0f;
    bool visible = true;
    bool light = false;
    float intensity = 1.0f;
    float color[3]{1.0f, 1.0f, 1.0f};
    float radius = 0.0f;
    float inner_cone = 0.0f;
    float outer_cone = 0.0f;
    float softness = 0.0f;
    bool same(const MoveSample& other) const noexcept;
};
bool evaluate_move(const Timeline& timeline, std::uint32_t uid, double t, MoveSample& out) noexcept;
bool move_row(const Timeline* timeline, std::uint32_t uid, double t, double row[7]) noexcept;

inline constexpr std::uint32_t kActionTargets = 256;
bool valid_action(unsigned kind, double value, const double pose[7]) noexcept;

inline constexpr unsigned kMoveCurveChannels = 15;
inline constexpr unsigned kMoveCurveObjectChannels = 7;
inline constexpr const char* kMoveCurveLabels[kMoveCurveChannels] = {
    "X",          "Y",          "Z",       "Pitch",  "Yaw",
    "Roll",       "Scale",      "Intensity", "Softness", "Color R",
    "Color G",    "Color B",    "Radius",  "Inner cone", "Outer cone"};
inline constexpr unsigned kFaceCurveChannels = 9;
inline constexpr rig::Detail kFaceCurveDetails[kFaceCurveChannels] = {
    rig::Detail::ExprStrength, rig::Detail::Blink,   rig::Detail::Smile,
    rig::Detail::Brows,        rig::Detail::BrowTilt, rig::Detail::Squint,
    rig::Detail::Sneer,        rig::Detail::MouthPucker, rig::Detail::Jaw};
inline constexpr const char* kFaceCurveLabels[kFaceCurveChannels] = {
    "Expr strength", "Blink", "Smile", "Brows", "Brow tilt", "Squint", "Sneer", "Mouth pucker",
    "Jaw"};
int face_curve_channel(double detail) noexcept;
float move_channel(const MoveKey& key, unsigned channel) noexcept;
float move_channel(const MoveSample& sample, unsigned channel) noexcept;
bool set_move_channel(MoveKey& key, unsigned channel, float value) noexcept;
float face_channel(const rig::Pose& pose, unsigned slot) noexcept;
bool set_face_channel(rig::Pose& pose, unsigned slot, float value) noexcept;
bool sample_curve(const Timeline& timeline, bool face, std::uint32_t uid, unsigned channel,
                  double t, float& out);
const char* curve_unit(bool face, unsigned channel) noexcept;

struct CurveRange {
    double low = 0.0, high = 1.0;
};
CurveRange curve_range(double min_value, double max_value, double flat_pad) noexcept;
double curve_normalize(const CurveRange& range, double value) noexcept;
double curve_denormalize(const CurveRange& range, double unit) noexcept;

struct Overlap {
    std::size_t a = 0, b = 0;
    float start = 0.0f, end = 0.0f;
};
std::vector<Overlap> overlaps(const Timeline& timeline);

}
