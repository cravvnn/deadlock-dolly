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
//   * move keys per placed item (characters, props, lights): position, angles
//     (shortest way round), scale and, for lights, intensity and color.
// Everything here is engine-free and allocation-light; the Windows runtime
// samples clips and writes palettes, this file only says what to show.
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>
#include "dolly_rig_pose.hpp"

namespace dolly::anim {

inline constexpr char kWireMagic[8] = {'D', 'L', 'Y', 'A', 'N', 'M', '0', '1'};
inline constexpr std::uint32_t kWireAbi = 1;
inline constexpr std::size_t kPageBytes = 65536;
inline constexpr std::size_t kMaxStrips = 64;
inline constexpr std::size_t kMaxPoseKeys = 128;
inline constexpr std::size_t kMaxMoveKeys = 256;
inline constexpr std::size_t kMaxPoseRows = 2048;
// One pose key carries at most one DLYRIG01 character's worth of rows.
inline constexpr std::size_t kMaxRowsPerKey = rig::kWireMaxRows;

inline constexpr float kDurationMin = 1.0f;
inline constexpr float kDurationMax = 300.0f;
inline constexpr float kDurationDefault = 10.0f;
inline constexpr float kStripMinLength = 0.05f;
inline constexpr float kTrimMax = rig::kClipMaxTime;

// Header flags.
inline constexpr std::uint32_t kFlagLoop = 1;
inline constexpr std::uint32_t kHeaderFlags = kFlagLoop;
// Strip flags.
inline constexpr std::uint32_t kStripLoop = 1, kStripInPlace = 2;
inline constexpr std::uint32_t kStripFlags = kStripLoop | kStripInPlace;
// Move key flags: the key carries a light's intensity and color.
inline constexpr std::uint32_t kMoveLight = 1;

enum class Easing : std::uint8_t { Linear = 0, Smooth = 1, Step = 2, Count };
inline constexpr const char* kEasingLabels[] = {"Linear", "Smooth", "Step"};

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
    std::uint32_t first;  // first payload row
    std::uint32_t count;  // payload rows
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
static_assert(sizeof(WireMoveKey) == 60, "DLYANM01 move key is 60 bytes");
static_assert(sizeof(WirePoseRow) == 16, "DLYANM01 pose row is 16 bytes");
static_assert(sizeof(WireBlock) == 52528, "DLYANM01 block is 52,528 bytes");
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
    float end() const noexcept { return start + length; }
};
struct PoseKey {
    std::uint32_t uid = 0;
    float time = 0.0f;
    Easing easing = Easing::Smooth;
    rig::Pose pose;
};
struct MoveKey {
    std::uint32_t uid = 0;
    float time = 0.0f;
    Easing easing = Easing::Smooth;
    float position[3]{};
    float angles[3]{};
    float scale = 1.0f;
    bool light = false;
    float intensity = 1.0f;
    float color[3]{1.0f, 1.0f, 1.0f};
};

// The decoded timeline. Strips keep the editor's order (the dock's strip
// index); pose and move keys keep theirs too (the key index), and the
// evaluator searches per uid by time.
struct Timeline {
    std::uint32_t sequence = 0;
    std::uint32_t rejected = 0;
    std::uint32_t playhead_epoch = 0;
    float duration = kDurationDefault;
    float playhead = 0.0f;
    bool loop = true;
    std::vector<Strip> strips;
    std::vector<PoseKey> poses;
    std::vector<MoveKey> moves;

    bool active() const noexcept { return !strips.empty() || !poses.empty() || !moves.empty(); }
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

// ----- Evaluation ------------------------------------------------------------------
// The eased segment parameter: Linear u, Smooth the Hermite smoothstep, Step 0
// until the next key.
float ease(Easing easing, float u) noexcept;
// a -> b the short way round (degrees), so 170 -> -170 passes through 180.
float lerp_angle(float a, float b, float u) noexcept;
// Shortest-path slerp of two rotations (nlerp when nearly parallel).
rig::Quat slerp(const rig::Quat& a, const rig::Quat& b, float u) noexcept;
// Positions and scale lerp, rotations slerp.
rig::BoneTransform blend(const rig::BoneTransform& a, const rig::BoneTransform& b,
                         float u) noexcept;
// Blend two sampled frames bone by bone into `out` (sizes must agree).
bool blend_frames(const rig::BoneTransform* a, const rig::BoneTransform* b, std::size_t count,
                  float u, rig::BoneTransform* out) noexcept;

// The timeline clock: `time` wrapped into [0, duration) when looping, else
// clamped to [0, duration]. Non-finite time is 0.
double wrap_time(double time, double duration, bool loop) noexcept;

// Whether a newly published timeline sets the clock from its playhead: the
// first publication does, one with a new playhead epoch (an explicit seek or
// a new/opened shot, even back to the same time) does, and one whose playhead
// value moved does. A publication that keeps both (a selection, pose or strip
// edit) keeps the time a replay or Play advanced to.
inline bool adopts_playhead(bool adopted_before, double adopted_playhead,
                            std::uint32_t adopted_epoch, double playhead,
                            std::uint32_t playhead_epoch) noexcept {
    return !adopted_before || playhead_epoch != adopted_epoch || playhead != adopted_playhead;
}

// One clip layer a character shows at a time: the strip, its clip-local time
// and its weight. At most two layers: the earlier strip fading out and the
// later one fading in across their overlap.
struct ClipLayer {
    const Strip* strip = nullptr;
    double clip_time = 0.0;
    float weight = 1.0f;
    std::size_t index = 0;  // the strip's index in timeline.strips
    bool hold = false;      // past the strip's end: its last frame held
};
// The strip's clip-local seconds at timeline time `t` (before the clip's own
// loop / clamp, which the sampler applies).
double strip_clip_time(const Strip& strip, double t) noexcept;
// The crossfade weight of the later strip `b` over the earlier `a` at `t`:
// 0 at the start of their overlap, 1 at its end, smoothstepped in between.
float crossfade_weight(const Strip& a, const Strip& b, double t) noexcept;
// The clip-local seconds a strip holds once it has ended: a hair before its
// end, so a looping clip holds its last frame rather than wrapping to frame 0.
inline constexpr double kHoldLead = 1e-4;
double hold_clip_time(const Strip& strip) noexcept;
// The layers of `uid` at `t`. With three or more covering strips the two
// latest starts win. Where no strip covers t, the strip that ended last
// before t holds its last frame (one layer, `hold`): after the final strip
// and in a gap between two. 0 before the character's first strip.
std::size_t clip_layers(const Timeline& timeline, std::uint32_t uid, double t,
                        ClipLayer out[2]) noexcept;

// ----- Clip chaining -------------------------------------------------------------
// + Chain places a clip after the character's last strip with a short
// crossfade: blend = min(default, 40 % of either strip), 0 .. 1 s.
inline constexpr float kChainBlendDefault = 0.15f;
inline constexpr float kChainBlendMax = 1.0f;
inline constexpr float kChainBlendShare = 0.4f;
float chain_blend(float blend, float previous_length, float length) noexcept;
struct ChainPlan {
    float start = 0.0f;     // the new strip's start
    float length = 0.0f;    // its length (cut at kDurationMax)
    float blend = 0.0f;     // its overlap with the strip before (0 for the first)
    float duration = 0.0f;  // the timeline's duration after the chain
    std::size_t after = 0;  // the strip it follows (when `chained`)
    bool chained = false;   // false: the character's first strip, at 0 s
    bool ok = false;        // false: no room left before kDurationMax
};
// Where + Chain puts a `length`-second strip on `uid`: after the strip that
// ends last, overlapping it by chain_blend; at 0 s when the character has no
// strip. The duration grows to the next whole second past the chain's end.
ChainPlan plan_chain(const Timeline& timeline, std::uint32_t uid, float length,
                     float blend) noexcept;
// The strips of `uid` in play order (start, then index).
std::vector<std::size_t> chain_order(const Timeline& timeline, std::uint32_t uid);

// Ground travel of a clip's root: X / Y in model units and the turn about +Z
// in radians. Chaining carries it from one strip into the next.
struct Planar {
    float x = 0.0f, y = 0.0f, yaw = 0.0f;
};
// `a` then `b` in a's frame.
Planar compose(const Planar& a, const Planar& b) noexcept;
Planar inverse(const Planar& a) noexcept;
Planar planar_of(const rig::BoneTransform& transform) noexcept;
rig::BoneTransform planar_transform(const Planar& planar) noexcept;
// The ground root motion the sampler shows for `strip` at clip-local
// `clip_time` (in place: the first frame's X / Y). False while unknown.
using RootMotion = bool (*)(void* context, const Strip& strip, double clip_time, Planar& out);
// Continuous root motion: the ground offset strip `index` plays under, so a
// travelling strip starts where the one before it is at the moment it comes
// in (its start, or the earlier strip's end after a gap) and nothing snaps
// back to the origin. A hand-off between two In place strips carries nothing,
// so an all In place chain stays exactly where it was. Identity for the
// first strip; false (identity) while a clip's motion is still unknown.
bool chain_offset(const Timeline& timeline, std::size_t index, RootMotion motion, void* context,
                  Planar& out);

// Interpolate two whole poses: quick controls and limb targets lerp, hands /
// face / extras lerp and round (hand presets and Look at camera step at the
// middle), bone overrides slerp as quaternions (a bone only one side has turns
// from rest), the pelvis lerps. A limb on in one key only steps at the middle.
// Preset, clip, cloth, bodygroups and attachment come from `a`.
rig::Pose blend_pose(const rig::Pose& a, const rig::Pose& b, float u);
// The pose keys of `uid` at `t`: the first key before it, the last after it,
// eased between the two around it (the earlier key's easing). False when the
// uid has no pose key.
bool evaluate_pose(const Timeline& timeline, std::uint32_t uid, double t, rig::Pose& out);

struct MoveSample {
    float position[3]{};
    float angles[3]{};
    float scale = 1.0f;
    bool light = false;
    float intensity = 1.0f;
    float color[3]{1.0f, 1.0f, 1.0f};
    bool same(const MoveSample& other) const noexcept;
};
// The move keys of `uid` at `t` (held before the first and after the last);
// false when the uid has no move key.
bool evaluate_move(const Timeline& timeline, std::uint32_t uid, double t, MoveSample& out) noexcept;
// The seven row values (position, angles, scale) the move keys of `uid` put
// the object at, at `t`; false (and `row` untouched) with no timeline or no
// move key for it. The viewport's markers, light cones and gizmos use it so
// they follow an animated object.
bool move_row(const Timeline* timeline, std::uint32_t uid, double t, double row[7]) noexcept;

// Editor action payloads (editor_wire.SANDBOX_ANIM_ACTIONS). `kind` 0 is
// SceneAnimTimeline, 1 SceneAnimClip, 2 SceneAnimPoseKey, 3 SceneAnimMoveKey;
// `value` the target index and `pose` the seven values, pose[0] the op.
// SceneAnimClip op 3 chains clip pose[1] onto the character at `value`
// (pose[2] its length, pose[3] the default blend 0..1 s, pose[4] speed,
// pose[5] flags, pose[6] the length of the character's active clip to
// promote first, 0 for none); op 4 chains a copy of strip `value` after the
// character's last strip (pose[1] the default blend, pose[2..6] = 0).
// Rejects an unknown op, a non-integer or out-of-range target, a time outside
// 0..300 s, a length, trim or speed out of range, stray flags, a merge other
// than 0 / 1 (or on an op that cannot merge) and non-zero unused values.
inline constexpr std::uint32_t kActionTargets = 256;
bool valid_action(unsigned kind, double value, const double pose[7]) noexcept;

// What the dock's overlap wedge draws: every pair of strips on one character
// that overlap, as (earlier index, later index, overlap start, overlap end).
struct Overlap {
    std::size_t a = 0, b = 0;
    float start = 0.0f, end = 0.0f;
};
std::vector<Overlap> overlaps(const Timeline& timeline);

}  // namespace dolly::anim
