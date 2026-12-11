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

// Header flags. kFlagAutoKey mirrors the dock's Auto-Key toggle (the left
// panel's edits key the object at the playhead); the evaluator ignores it.
inline constexpr std::uint32_t kFlagLoop = 1, kFlagAutoKey = 2;
inline constexpr std::uint32_t kHeaderFlags = kFlagLoop | kFlagAutoKey;
// Strip flags: bits 0..1 loop & in-place; bits 2..4 bone-region mask
// (StripMask 0..4); bit 5 additive layer; bits 8..15 blend weight (0 = 100%,
// 1..101 = 0..100%). Old blocks with only bits 0..1 set decode identically as
// Full / non-additive / 100% weight.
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
inline constexpr std::uint32_t kStripWeightShift = 8;
inline constexpr std::uint32_t kStripWeightBits = 0xFFu << kStripWeightShift;
inline constexpr std::uint32_t kStripFlags =
    kStripLoop | kStripInPlace | kStripMaskBits | kStripAdditive | kStripWeightBits;

// A strip whose region moves the legs (Full or Lower Body): only such a strip
// owns the feet while it plays, so Pin feet is bypassed. Upper Body, Arms and
// Head strips leave Pin feet in force.
inline constexpr bool strip_drives_legs(StripMask mask) noexcept {
    return mask == StripMask::Full || mask == StripMask::LowerBody;
}

inline StripMask strip_mask_from_flags(std::uint32_t flags) noexcept {
    const std::uint32_t raw = (flags & kStripMaskBits) >> kStripMaskShift;
    return raw < std::uint32_t(StripMask::Count) ? StripMask(raw) : StripMask::Full;
}
inline float strip_weight_from_flags(std::uint32_t flags) noexcept {
    const std::uint32_t raw = (flags & kStripWeightBits) >> kStripWeightShift;
    if (raw == 0)
        return 1.0f;
    return std::min(1.0f, float(raw - 1u) / 100.0f);
}
inline std::uint32_t pack_strip_flags(bool loop, bool in_place, StripMask mask = StripMask::Full,
                                      bool additive = false, float weight = 1.0f) noexcept {
    std::uint32_t f = (loop ? kStripLoop : 0u) | (in_place ? kStripInPlace : 0u);
    if (mask != StripMask::Full && mask < StripMask::Count)
        f |= (std::uint32_t(mask) << kStripMaskShift);
    if (additive)
        f |= kStripAdditive;
    const float clamped = weight < 0.0f ? 0.0f : (weight > 1.0f ? 1.0f : weight);
    if (clamped < 0.995f) {
        const std::uint32_t enc = 1u + std::uint32_t(clamped * 100.0f + 0.5f);
        f |= (enc << kStripWeightShift);
    }
    return f;
}
// Move key flags: the key carries a light's intensity, color, radius and
// cones; the object is hidden at this key.
inline constexpr std::uint32_t kMoveLight = 1, kMoveHidden = 2;
inline constexpr std::uint32_t kMoveFlags = kMoveLight | kMoveHidden;
// A light key's radius and cone ranges (object_model.RADIUS_MIN ...).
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
// False unless `word` is a Bezier easing word (bit 31 set, bit 30 clear).
bool unpack_bezier(std::uint32_t word, BezierEase& out) noexcept;
// The handles a preset draws as (on the grid): Linear (1/3, 1/3, 2/3, 2/3),
// collinear so exactly linear and clear of the keys, and Easy Ease (1/3, 0,
// 2/3, 1), the cubic of the Hermite smoothstep; Step has none and reads as
// Easy Ease's, so a handle drag starts from a smooth segment.
BezierEase bezier_preset(Easing easing) noexcept;
// True when handles ease linearly (x1 == y1 and x2 == y2: on the diagonal).
bool bezier_linear(const BezierEase& ease) noexcept;
// The Bezier's progress at segment time u (0..1): x(t) = u solved by Newton
// steps with a bisection fallback (x is monotone for x1, x2 in [0, 1]).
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
    float radius;      // light range (model units)
    float inner_cone;  // spot inner / outer cone (degrees; outer_cone 1..89.5 on light keys)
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
    float weight = 1.0f;
    float end() const noexcept { return start + length; }
};
struct PoseKey {
    std::uint32_t uid = 0;
    float time = 0.0f;
    Easing easing = Easing::Smooth;
    BezierEase bezier;  // custom handles of the segment to the next key
    rig::Pose pose;
    bool cloth = false;  // the payload holds a cloth row (pose.cloth is keyed)
};
struct MoveKey {
    std::uint32_t uid = 0;
    float time = 0.0f;
    Easing easing = Easing::Smooth;
    BezierEase bezier;  // custom handles of the segment to the next key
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

// ----- Evaluation ------------------------------------------------------------------
// The eased segment parameter: Linear u, Smooth the Hermite smoothstep, Step 0
// until the next key.
float ease(Easing easing, float u) noexcept;
// A key's segment ease: its custom Bezier when on, else its preset.
float ease(Easing easing, const BezierEase& bezier, float u) noexcept;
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
// True when a classified bone belongs to `mask`.
bool bone_in_strip_mask(const rig::BoneClass& cls, StripMask mask) noexcept;
// Layer `overlay` onto `base` over the bones matching `mask` (optionally as an
// additive delta relative to `rest`), writing `out`.
bool blend_frames_masked(const rig::BoneTransform* base, const rig::BoneTransform* overlay,
                         const rig::BoneTransform* rest, const rig::BoneClass* classes,
                         std::size_t count, StripMask mask, bool additive, float weight,
                         rig::BoneTransform* out) noexcept;

// The timeline clock: `time` wrapped into [0, duration) when looping, else
// clamped to [0, duration]. Non-finite time is 0.
double wrap_time(double time, double duration, bool loop) noexcept;
// A placed clock (a playhead jump, a scrub, a camera shot's time, the idle
// clock): a time inside [0, duration] stays where it is, so End (== duration)
// holds the end even with Loop on; outside it, wrap_time. Only playback
// running past its end wraps to the front (advance_playback).
double seek_time(double time, double duration, bool loop) noexcept;

// Where the animation ends: the latest clip strip end, pose key, move key or
// Stage FX cue end (fx_end), clamped to [0, duration]. 0 for an empty
// timeline.
double content_end(const Timeline& timeline) noexcept;
// The span Play repeats (Loop on) or stops at (Loop off): content_end, or the
// whole duration while the content ends at 0 s (say, a lone key at 0.00 s),
// so playback always has a positive span. The playhead still scrubs the whole
// duration, past this end, to place clips and keys further right.
inline constexpr double kPlaybackEndMin = 1e-3;
double playback_end(const Timeline& timeline) noexcept;
// One Play (or replay) step of the clock: `time` advanced by `step`. Loop on
// wraps into [0, play_end), a clock already past play_end included. Loop off
// stops at play_end when it crosses it (`ended`); a clock already past
// play_end (scrubbed there) runs on to the duration and ends there; one at
// play_end holds there.
double advance_playback(double time, double step, double play_end, double duration, bool loop,
                        bool& ended) noexcept;
// One Play step over an explicit [loop_start, loop_end] range when Loop is on;
// falls back to advance_playback when Loop is off or the range is empty.
double advance_playback_range(double time, double step, double loop_start, double loop_end,
                              double duration, bool loop, bool& ended) noexcept;

// Shift + drag playhead: the times the playhead snaps to (0, the playback
// end, the duration, every strip's start and end and every pose and move
// key), unsorted, duplicates kept. The dock adds its camera keys.
std::vector<double> snap_landmarks(const Timeline& timeline);
// The playhead snap radius, in design px.
inline constexpr double kSnapRadiusPx = 10.0;
// The landmark nearest `time` within `radius_px` at `px_per_second`, clamped
// to [0, duration]; false (and `out` untouched) when none is that close.
bool snap_time(const std::vector<double>& landmarks, double time, double px_per_second,
               double radius_px, double duration, double& out) noexcept;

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
// strip. With a finite `at_time` (the playhead): after the chain run under
// it (overlapping by chain_blend), or right at `at_time` in a gap. The
// duration grows to the next whole second past the chain's end.
ChainPlan plan_chain(const Timeline& timeline, std::uint32_t uid, float length,
                     float blend, float at_time = std::numeric_limits<float>::quiet_NaN()) noexcept;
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
// Cloth's stiffness / damping / gravity / wind lerp, its switches step at the
// middle. Preset, clip, bodygroups and attachment come from `a`.
rig::Pose blend_pose(const rig::Pose& a, const rig::Pose& b, float u);
// The pose keys of `uid` at `t`: the first key before it, the last after it,
// eased between the two around it (the earlier key's easing). False when the
// uid has no pose key.
bool evaluate_pose(const Timeline& timeline, std::uint32_t uid, double t, rig::Pose& out);
// Cloth settings: stiffness, damping, gravity and wind lerp; on, freeze and
// tails step at the middle.
rig::ClothSettings blend_cloth(const rig::ClothSettings& a, const rig::ClothSettings& b,
                               float u) noexcept;
// The cloth track of `uid` at `t`: only the pose keys that carry a cloth row,
// bracketed and eased like evaluate_pose. False when none does (the
// character keeps its published cloth).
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
// The move keys of `uid` at `t` (held before the first and after the last);
// false when the uid has no move key.
bool evaluate_move(const Timeline& timeline, std::uint32_t uid, double t, MoveSample& out) noexcept;
// The seven row values (position, angles, scale) the move keys of `uid` put
// the object at, at `t`; false (and `row` untouched) with no timeline or no
// move key for it. The viewport's markers, light cones and gizmos use it so
// they follow an animated object.
bool move_row(const Timeline* timeline, std::uint32_t uid, double t, double row[7]) noexcept;

// Editor action payloads (editor_wire.SANDBOX_ANIM_ACTIONS). `kind` 0 is
// SceneAnimTimeline (op 0 duration, 1 playhead, 2 loop, 3 auto-key 0 / 1),
// 1 SceneAnimClip, 2 SceneAnimPoseKey, 3 SceneAnimMoveKey;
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

// ----- Curves dock graph channels ------------------------------------------------
// SceneAnimPoseKey / SceneAnimMoveKey op 4 sets one graph channel of a key
// (pose[1] the channel, pose[2] the value; pose[3] = 1 also retimes it to
// pose[4]). Op 5 sets the key's custom Bezier handles (pose[1..4] = x1, y1,
// x2, y2 with x in [0, 1] and y in [-0.5, 1.5]; pose[5] = pose[6] = 0), one
// Undo step on release; op 2 (an easing preset) clears them.
// A move key's channels (anim_timeline.MOVE_CHANNELS): X / Y / Z,
// Pitch / Yaw / Roll, Scale, then a light/plume key's Intensity, Softness,
// Color R / G / B, Radius, Inner cone and Outer cone. A pose key's channels
// are face details, addressed by their rig::Detail index.
inline constexpr unsigned kMoveCurveChannels = 15;
inline constexpr unsigned kMoveCurveObjectChannels = 7;  // without the light/plume channels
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
// The face curve slot (0..8) of a rig::Detail index, or -1.
int face_curve_channel(double detail) noexcept;
// A move key's (or sample's) channel value; 0 for an unknown channel.
float move_channel(const MoveKey& key, unsigned channel) noexcept;
float move_channel(const MoveSample& sample, unsigned channel) noexcept;
// Set a move key's channel, clamped to the editor's ranges (scale 0.05..20,
// intensity 0..100, softness 0..1). False for an unknown channel, a light
// channel on a non-light key or a non-finite value.
bool set_move_channel(MoveKey& key, unsigned channel, float value) noexcept;
// A pose's face slot value (0..8, kFaceCurveDetails) and its setter (clamped
// and rounded like the drawer's slider).
float face_channel(const rig::Pose& pose, unsigned slot) noexcept;
bool set_face_channel(rig::Pose& pose, unsigned slot, float value) noexcept;
// One graph channel of `uid`'s Move (`face` false) or Face track at `t`,
// through evaluate_move / evaluate_pose exactly as playback shows it.
bool sample_curve(const Timeline& timeline, bool face, std::uint32_t uid, unsigned channel,
                  double t, float& out);
// A channel's unit suffix for the value pill ("", "\xC2\xB0", "%", "x").
const char* curve_unit(bool face, unsigned channel) noexcept;

// Normalize: each channel's [min, max] onto [0, 1] (flat ranges padded so a
// constant channel sits mid-height); `denormalize` inverts it exactly.
struct CurveRange {
    double low = 0.0, high = 1.0;
};
CurveRange curve_range(double min_value, double max_value, double flat_pad) noexcept;
double curve_normalize(const CurveRange& range, double value) noexcept;
double curve_denormalize(const CurveRange& range, double unit) noexcept;

// What the dock's overlap wedge draws: every pair of strips on one character
// that overlap, as (earlier index, later index, overlap start, overlap end).
struct Overlap {
    std::size_t a = 0, b = 0;
    float start = 0.0f, end = 0.0f;
};
std::vector<Overlap> overlaps(const Timeline& timeline);

}  // namespace dolly::anim
