#include "dolly_anim_timeline.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>

namespace dolly::anim {
namespace {

bool finite(float value) noexcept {
    return std::isfinite(value);
}

bool time_ok(float value, float limit) noexcept {
    return finite(value) && value >= 0.0f && value <= limit;
}

float dot(const rig::Quat& a, const rig::Quat& b) noexcept {
    return a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
}

rig::Quat normalized(const rig::Quat& q) noexcept {
    const float length = std::sqrt(dot(q, q));
    if (!(length > 1e-12f))
        return rig::Quat{};
    return {q.x / length, q.y / length, q.z / length, q.w / length};
}

float lerp(float a, float b, float u) noexcept {
    return a + (b - a) * u;
}

// The pose payload of one key, decoded with the DLYRIG01 rules (one scratch
// block, so a payload DLYRIG01 would reject is rejected here too).
bool decode_payload(const WirePoseRow* rows, std::uint32_t count, rig::RigWireBlock& scratch,
                    rig::Pose& out, bool& cloth) {
    cloth = false;
    if (count > kMaxRowsPerKey)
        return false;
    std::memset(&scratch.header, 0, sizeof(scratch.header));
    std::memcpy(scratch.header.magic, rig::kWireMagic, sizeof(rig::kWireMagic));
    scratch.header.sequence = 2;
    scratch.header.abi = rig::kWireAbi;
    scratch.header.count = count;
    for (std::uint32_t i = 0; i < count; ++i) {
        const std::uint32_t key = rows[i].key;
        if (key == rig::kPresetKey || key == rig::kClipKey || key == rig::kMeshGroupKey ||
            rig::is_attach_key(key) || key == rig::kLookTargetKey || key == rig::kLookPointKey)
            return false;
        cloth = cloth || key == rig::kClothKey;
        scratch.rows[i].uid = 1;
        scratch.rows[i].key = key;
        std::memcpy(scratch.rows[i].value, rows[i].value, sizeof(scratch.rows[i].value));
    }
    rig::PoseConfig config;
    if (!rig::decode(scratch, config) || config.rejected)
        return false;
    out = config.entries.empty() ? rig::Pose{} : std::move(config.entries.front().pose);
    return true;
}

template <class Key>
void bracket(const std::vector<Key>& keys, std::uint32_t uid, double t, const Key*& before,
             const Key*& after) noexcept {
    before = after = nullptr;
    for (const Key& key : keys) {
        if (key.uid != uid)
            continue;
        if (key.time <= t) {
            if (!before || key.time >= before->time)
                before = &key;
        } else if (!after || key.time < after->time) {
            after = &key;
        }
    }
}

}

bool Timeline::has_strips(std::uint32_t uid) const noexcept {
    for (const Strip& strip : strips)
        if (strip.uid == uid)
            return true;
    return false;
}

bool Timeline::has_poses(std::uint32_t uid) const noexcept {
    for (const PoseKey& key : poses)
        if (key.uid == uid)
            return true;
    return false;
}

bool Timeline::has_moves(std::uint32_t uid) const noexcept {
    for (const MoveKey& key : moves)
        if (key.uid == uid)
            return true;
    return false;
}

bool decode(const WireBlock& block, Timeline& out) {
    const WireHeader& header = block.header;
    if (std::memcmp(header.magic, kWireMagic, sizeof(kWireMagic)) != 0 ||
        (header.abi != kWireAbi && header.abi != kWireAbiPresets) || (header.sequence & 1u) || (header.flags & ~kHeaderFlags) ||
        header.strip_count > kMaxStrips || header.pose_count > kMaxPoseKeys ||
        header.move_count > kMaxMoveKeys || header.row_count > kMaxPoseRows ||
        !finite(header.duration) || header.duration < kDurationMin ||
        header.duration > kDurationMax || !time_ok(header.playhead, header.duration))
        return false;
    Timeline result;
    result.sequence = header.sequence;
    result.playhead_epoch = header.playhead_epoch;
    result.duration = header.duration;
    result.playhead = header.playhead;
    result.loop = (header.flags & kFlagLoop) != 0;
    result.autokey = (header.flags & kFlagAutoKey) != 0;
    for (std::uint32_t i = 0; i < header.strip_count; ++i) {
        const WireStrip& row = block.strips[i];
        const std::uint32_t mask_raw = (row.flags & kStripMaskBits) >> kStripMaskShift;
        const std::uint32_t add_ref_raw =
            (row.flags & kStripAdditiveRefBits) >> kStripAdditiveRefShift;
        const std::uint32_t weight_raw = (row.flags & kStripWeightBits) >> kStripWeightShift;
        if (!row.uid || !row.clip_id || (row.flags & ~kStripFlags) ||
            mask_raw >= std::uint32_t(StripMask::Count) ||
            add_ref_raw >= std::uint32_t(AdditiveRef::Count) ||
            (add_ref_raw != 0u && !(row.flags & kStripAdditive)) || weight_raw > 101u ||
            !time_ok(row.start, kDurationMax) || !finite(row.length) ||
            row.length < kStripMinLength || row.length > kDurationMax ||
            !time_ok(row.trim_in, kTrimMax) || !finite(row.speed) ||
            row.speed < rig::kClipSpeedMin - 1e-6f || row.speed > rig::kClipSpeedMax + 1e-6f) {
            ++result.rejected;
            continue;
        }
        Strip strip;
        strip.uid = row.uid;
        strip.clip_id = row.clip_id;
        strip.start = row.start;
        strip.length = row.length;
        strip.trim_in = row.trim_in;
        strip.speed = row.speed;
        strip.loop = (row.flags & kStripLoop) != 0;
        strip.in_place = (row.flags & kStripInPlace) != 0;
        strip.mask = strip_mask_from_flags(row.flags);
        strip.additive = (row.flags & kStripAdditive) != 0;
        strip.additive_ref = strip_additive_ref_from_flags(row.flags);
        strip.weight = strip_weight_from_flags(row.flags);
        result.strips.push_back(strip);
    }
    // A key's easing word: a preset (0..2) or, from ABI 4, Bezier handles.
    const bool handles = header.abi >= kWireAbi;
    auto easing_ok = [&](std::uint32_t word) {
        BezierEase bezier;
        return word < std::uint32_t(Easing::Count) || (handles && unpack_bezier(word, bezier));
    };
    auto set_easing = [](std::uint32_t word, Easing& easing, BezierEase& bezier) {
        if (unpack_bezier(word, bezier)) {
            easing = Easing::Smooth;
            return;
        }
        bezier = BezierEase{};
        easing = Easing(word);
    };
    auto scratch = std::make_unique<rig::RigWireBlock>();
    for (std::uint32_t i = 0; i < header.pose_count; ++i) {
        const WirePoseKey& row = block.poses[i];
        PoseKey key;
        if (!row.uid || !easing_ok(row.easing) ||
            !time_ok(row.time, kDurationMax) || row.first > header.row_count ||
            row.count > header.row_count - row.first ||
            !decode_payload(block.rows + row.first, row.count, *scratch, key.pose, key.cloth)) {
            ++result.rejected;
            continue;
        }
        key.uid = row.uid;
        key.time = row.time;
        set_easing(row.easing, key.easing, key.bezier);
        result.poses.push_back(std::move(key));
    }
    for (std::uint32_t i = 0; i < header.move_count; ++i) {
        const WireMoveKey& row = block.moves[i];
        bool ok = row.uid && easing_ok(row.easing) &&
                  !(row.flags & ~kMoveFlags) && time_ok(row.time, kDurationMax) &&
                  finite(row.scale) && row.scale >= 0.05f && row.scale <= 20.0f;
        for (int axis = 0; axis < 3 && ok; ++axis)
            ok = finite(row.position[axis]) && std::abs(row.position[axis]) <= 1.0e6f &&
                 finite(row.angles[axis]) && std::abs(row.angles[axis]) <= 1.0e5f;
        if (ok && (row.flags & kMoveLight)) {
            ok = finite(row.intensity) && row.intensity >= 0.0f && row.intensity <= 100.0f;
            for (int axis = 0; axis < 3 && ok; ++axis)
                ok = finite(row.color[axis]) && row.color[axis] >= 0.0f && row.color[axis] <= 1.0f;
            ok = ok && finite(row.radius) && row.radius >= kRadiusMin && row.radius <= kRadiusMax &&
                 finite(row.inner_cone) && row.inner_cone >= 0.0f &&
                 row.inner_cone <= kInnerConeMax && finite(row.outer_cone) &&
                 row.outer_cone >= kOuterConeMin && row.outer_cone <= kOuterConeMax &&
                 finite(row.softness) && row.softness >= 0.0f && row.softness <= 1.0f;
        }
        if (!ok) {
            ++result.rejected;
            continue;
        }
        MoveKey key;
        key.uid = row.uid;
        key.time = row.time;
        set_easing(row.easing, key.easing, key.bezier);
        key.light = (row.flags & kMoveLight) != 0;
        key.visible = !(row.flags & kMoveHidden);
        for (int axis = 0; axis < 3; ++axis) {
            key.position[axis] = row.position[axis];
            key.angles[axis] = row.angles[axis];
            key.color[axis] = key.light ? row.color[axis] : 1.0f;
        }
        key.scale = row.scale;
        key.intensity = key.light ? row.intensity : 1.0f;
        key.radius = key.light ? row.radius : 0.0f;
        key.inner_cone = key.light ? row.inner_cone : 0.0f;
        key.outer_cone = key.light ? row.outer_cone : 0.0f;
        key.softness = key.light ? row.softness : 0.0f;
        result.moves.push_back(key);
    }
    out = std::move(result);
    return true;
}

float ease(Easing easing, float u) noexcept {
    if (!finite(u))
        return 0.0f;
    u = std::clamp(u, 0.0f, 1.0f);
    switch (easing) {
    case Easing::Linear:
        return u;
    case Easing::Smooth:
        return u * u * (3.0f - 2.0f * u);
    case Easing::Step:
    case Easing::Count:
        break;
    }
    return u >= 1.0f ? 1.0f : 0.0f;
}

namespace {
constexpr double kBezierXSteps = 127.0, kBezierYSteps = 127.0, kBezierYZero = 64.0;
// Round half up (as the Python side does); the y grid keeps to steps 1..254 so
// every grid point lies inside -0.5..1.5 and re-quantizes to itself.
std::uint32_t grid_x(double x) noexcept {
    return std::uint32_t(std::floor(std::clamp(x, 0.0, 1.0) * kBezierXSteps + 0.5));
}
std::uint32_t grid_y(double y) noexcept {
    const double clamped = std::clamp(y, double(kBezierYMin), double(kBezierYMax));
    return std::uint32_t(
        std::clamp(std::floor(clamped * kBezierYSteps + kBezierYZero + 0.5), 1.0, 254.0));
}
float from_grid_x(std::uint32_t k) noexcept {
    return float(double(k) / kBezierXSteps);
}
float from_grid_y(std::uint32_t k) noexcept {
    const std::uint32_t clamped = std::clamp<std::uint32_t>(k, 1u, 254u);
    return float(std::clamp((double(clamped) - kBezierYZero) / kBezierYSteps, double(kBezierYMin),
                            double(kBezierYMax)));
}
}

BezierEase quantize_bezier(double x1, double y1, double x2, double y2) noexcept {
    BezierEase result;
    result.on = true;
    if (!std::isfinite(x1) || !std::isfinite(y1) || !std::isfinite(x2) || !std::isfinite(y2)) {
        x1 = y1 = 0.0;
        x2 = y2 = 1.0;
    }
    result.x1 = from_grid_x(grid_x(x1));
    result.y1 = from_grid_y(grid_y(y1));
    result.x2 = from_grid_x(grid_x(x2));
    result.y2 = from_grid_y(grid_y(y2));
    return result;
}

std::uint32_t pack_bezier(const BezierEase& ease) noexcept {
    return kEasingBezier | grid_x(ease.x1) | (grid_y(ease.y1) << 7) | (grid_x(ease.x2) << 15) |
           (grid_y(ease.y2) << 22);
}

bool unpack_bezier(std::uint32_t word, BezierEase& out) noexcept {
    if ((word & 0xC0000000u) != kEasingBezier)
        return false;
    out.on = true;
    out.x1 = from_grid_x(word & 0x7Fu);
    out.y1 = from_grid_y((word >> 7) & 0xFFu);
    out.x2 = from_grid_x((word >> 15) & 0x7Fu);
    out.y2 = from_grid_y((word >> 22) & 0xFFu);
    return true;
}

BezierEase bezier_preset(Easing easing) noexcept {
    return easing == Easing::Linear ? quantize_bezier(1.0 / 3.0, 1.0 / 3.0, 2.0 / 3.0, 2.0 / 3.0)
                                    : quantize_bezier(1.0 / 3.0, 0.0, 2.0 / 3.0, 1.0);
}

bool bezier_linear(const BezierEase& ease) noexcept {
    return ease.x1 == ease.y1 && ease.x2 == ease.y2;
}

double bezier_ease(double x1, double y1, double x2, double y2, double u) noexcept {
    if (!std::isfinite(u))
        return 0.0;
    u = std::clamp(u, 0.0, 1.0);
    x1 = std::clamp(std::isfinite(x1) ? x1 : 0.0, 0.0, 1.0);
    x2 = std::clamp(std::isfinite(x2) ? x2 : 1.0, 0.0, 1.0);
    if (!std::isfinite(y1))
        y1 = 0.0;
    if (!std::isfinite(y2))
        y2 = 1.0;
    auto curve = [](double p1, double p2, double t) {
        const double v = 1.0 - t;
        return 3.0 * v * v * t * p1 + 3.0 * v * t * t * p2 + t * t * t;
    };
    auto slope = [](double p1, double p2, double t) {
        const double v = 1.0 - t;
        return 3.0 * v * v * p1 + 6.0 * v * t * (p2 - p1) + 3.0 * t * t * (1.0 - p2);
    };
    constexpr double kEpsilon = 1e-9;
    double t = u;
    bool solved = false;
    for (int step = 0; step < 8; ++step) {
        const double error = curve(x1, x2, t) - u;
        if (std::abs(error) < kEpsilon) {
            solved = true;
            break;
        }
        const double d = slope(x1, x2, t);
        if (std::abs(d) < 1e-6)
            break;
        t -= error / d;
        if (t < 0.0 || t > 1.0)
            break;
    }
    if (!solved) {
        double low = 0.0, high = 1.0;
        t = u;
        for (int step = 0; step < 60; ++step) {
            const double x = curve(x1, x2, t);
            if (std::abs(x - u) < kEpsilon)
                break;
            if (x < u)
                low = t;
            else
                high = t;
            t = 0.5 * (low + high);
        }
    }
    return curve(y1, y2, t);
}

float ease(Easing easing, const BezierEase& bezier, float u) noexcept {
    if (!bezier.on)
        return ease(easing, u);
    if (!finite(u))
        return 0.0f;
    return float(bezier_ease(bezier.x1, bezier.y1, bezier.x2, bezier.y2, double(u)));
}

float lerp_angle(float a, float b, float u) noexcept {
    float delta = std::fmod(b - a, 360.0f);
    if (delta > 180.0f)
        delta -= 360.0f;
    else if (delta < -180.0f)
        delta += 360.0f;
    return a + delta * u;
}

rig::Quat slerp(const rig::Quat& a, const rig::Quat& b_in, float u) noexcept {
    rig::Quat b = b_in;
    float cosine = dot(a, b);
    if (cosine < 0.0f) {
        b = {-b.x, -b.y, -b.z, -b.w};
        cosine = -cosine;
    }
    float wa = 1.0f - u, wb = u;
    if (cosine < 0.9995f) {
        const float angle = std::acos(std::min(1.0f, cosine));
        const float sine = std::sin(angle);
        wa = std::sin((1.0f - u) * angle) / sine;
        wb = std::sin(u * angle) / sine;
    }
    return normalized(
        {a.x * wa + b.x * wb, a.y * wa + b.y * wb, a.z * wa + b.z * wb, a.w * wa + b.w * wb});
}

rig::BoneTransform blend(const rig::BoneTransform& a, const rig::BoneTransform& b,
                         float u) noexcept {
    if (u <= 0.0f)
        return a;
    if (u >= 1.0f)
        return b;
    rig::BoneTransform out;
    for (int axis = 0; axis < 3; ++axis)
        out.position[axis] = lerp(a.position[axis], b.position[axis], u);
    out.scale = lerp(a.scale, b.scale, u);
    out.rotation = slerp(a.rotation, b.rotation, u);
    return out;
}

bool blend_frames(const rig::BoneTransform* a, const rig::BoneTransform* b, std::size_t count,
                  float u, rig::BoneTransform* out) noexcept {
    if (!a || !b || !out || !finite(u))
        return false;
    for (std::size_t bone = 0; bone < count; ++bone)
        out[bone] = blend(a[bone], b[bone], u);
    return true;
}

bool bone_in_strip_mask(const rig::BoneClass& cls, StripMask mask) noexcept {
    switch (mask) {
    case StripMask::Full:
        return true;
    case StripMask::UpperBody:
        return cls.region == rig::Region::Head || cls.region == rig::Region::Torso ||
               cls.region == rig::Region::LeftArm || cls.region == rig::Region::RightArm ||
               cls.region == rig::Region::Extras;
    case StripMask::LowerBody:
        return cls.region == rig::Region::LeftLeg || cls.region == rig::Region::RightLeg ||
               cls.role == rig::Role::Pelvis;
    case StripMask::Arms:
        return cls.region == rig::Region::LeftArm || cls.region == rig::Region::RightArm;
    case StripMask::Head:
        return cls.region == rig::Region::Head;
    case StripMask::Count:
        break;
    }
    return true;
}

bool blend_frames_masked(const rig::BoneTransform* base, const rig::BoneTransform* overlay,
                         const rig::BoneTransform* rest, const rig::BoneClass* classes,
                         std::size_t count, StripMask mask, bool additive, float weight,
                         rig::BoneTransform* out) noexcept {
    if (!base || !overlay || !out || !finite(weight))
        return false;
    const float w = std::clamp(weight, 0.0f, 1.0f);
    for (std::size_t bone = 0; bone < count; ++bone) {
        const bool in_mask =
            mask == StripMask::Full || !classes || bone_in_strip_mask(classes[bone], mask);
        if (!in_mask || w <= 0.0f) {
            out[bone] = base[bone];
            continue;
        }
        if (additive) {
            rig::BoneTransform res = base[bone];
            const rig::BoneTransform identity{};
            const rig::BoneTransform& ref = rest ? rest[bone] : identity;
            for (int axis = 0; axis < 3; ++axis)
                res.position[axis] += (overlay[bone].position[axis] - ref.position[axis]) * w;
            res.scale = std::max(0.01f, res.scale + (overlay[bone].scale - ref.scale) * w);
            const rig::Quat r = ref.rotation;
            const rig::Quat inv_r{-r.x, -r.y, -r.z, r.w};
            const rig::Quat ov = overlay[bone].rotation;
            const rig::Quat delta = normalized({
                inv_r.w * ov.x + inv_r.x * ov.w + inv_r.y * ov.z - inv_r.z * ov.y,
                inv_r.w * ov.y - inv_r.x * ov.z + inv_r.y * ov.w + inv_r.z * ov.x,
                inv_r.w * ov.z + inv_r.x * ov.y - inv_r.y * ov.x + inv_r.z * ov.w,
                inv_r.w * ov.w - inv_r.x * ov.x - inv_r.y * ov.y - inv_r.z * ov.z,
            });
            const rig::Quat scaled = slerp(rig::Quat{0.0f, 0.0f, 0.0f, 1.0f}, delta, w);
            const rig::Quat b = base[bone].rotation;
            res.rotation = normalized({
                b.w * scaled.x + b.x * scaled.w + b.y * scaled.z - b.z * scaled.y,
                b.w * scaled.y - b.x * scaled.z + b.y * scaled.w + b.z * scaled.x,
                b.w * scaled.z + b.x * scaled.y - b.y * scaled.x + b.z * scaled.w,
                b.w * scaled.w - b.x * scaled.x - b.y * scaled.y - b.z * scaled.z,
            });
            out[bone] = res;
        } else {
            out[bone] = blend(base[bone], overlay[bone], w);
        }
    }
    return true;
}

double wrap_time(double time, double duration, bool loop) noexcept {
    if (!std::isfinite(time) || !std::isfinite(duration) || duration <= 0.0)
        return 0.0;
    if (!loop)
        return std::clamp(time, 0.0, duration);
    double wrapped = std::fmod(time, duration);
    if (wrapped < 0.0)
        wrapped += duration;
    return wrapped;
}

double seek_time(double time, double duration, bool loop) noexcept {
    if (std::isfinite(time) && std::isfinite(duration) && duration > 0.0 && time >= 0.0 &&
        time <= duration)
        return time;
    return wrap_time(time, duration, loop);
}

double content_end(const Timeline& timeline) noexcept {
    double end = 0.0;
    for (const Strip& strip : timeline.strips) {
        const double value = double(strip.end());
        if (std::isfinite(value))
            end = std::max(end, value);
    }
    for (const PoseKey& key : timeline.poses) {
        const double value = double(key.time);
        if (std::isfinite(value))
            end = std::max(end, value);
    }
    for (const MoveKey& key : timeline.moves) {
        const double value = double(key.time);
        if (std::isfinite(value))
            end = std::max(end, value);
    }
    if (std::isfinite(timeline.fx_end))
        end = std::max(end, double(timeline.fx_end));
    if (std::isfinite(timeline.cuts_end))
        end = std::max(end, double(timeline.cuts_end));
    const double duration = std::isfinite(timeline.duration) ? double(timeline.duration) : 0.0;
    return std::clamp(end, 0.0, std::max(0.0, duration));
}

double playback_end(const Timeline& timeline) noexcept {
    const double end = content_end(timeline);
    if (end > kPlaybackEndMin)
        return end;
    return std::isfinite(timeline.duration) && timeline.duration > 0.0f ? double(timeline.duration)
                                                                       : 0.0;
}

double advance_playback(double time, double step, double play_end, double duration, bool loop,
                        bool& ended) noexcept {
    ended = false;
    if (!std::isfinite(duration) || duration <= 0.0)
        return 0.0;
    if (!std::isfinite(play_end) || play_end <= 0.0 || play_end > duration)
        play_end = duration;
    if (!std::isfinite(time))
        time = 0.0;
    const double next = time + (std::isfinite(step) ? std::max(0.0, step) : 0.0);
    if (loop)
        return next >= play_end || next < 0.0 ? wrap_time(next, play_end, true) : next;
    if (time <= play_end && next >= play_end) {
        ended = true;
        return play_end;
    }
    if (next >= duration) {
        ended = true;
        return duration;
    }
    return std::max(0.0, next);
}

double advance_playback_range(double time, double step, double loop_start, double loop_end,
                              double duration, bool loop, bool& ended) noexcept {
    if (!loop || !std::isfinite(loop_start) || loop_start <= 0.0)
        return advance_playback(time, step, loop_end, duration, loop, ended);
    ended = false;
    if (!std::isfinite(duration) || duration <= 0.0)
        return 0.0;
    const double lo = std::clamp(loop_start, 0.0, duration);
    const double hi = std::isfinite(loop_end) ? std::clamp(loop_end, 0.0, duration) : duration;
    const double span = hi - lo;
    if (span <= kPlaybackEndMin)
        return advance_playback(time, step, hi > kPlaybackEndMin ? hi : duration, duration, true,
                                ended);
    if (!std::isfinite(time))
        time = lo;
    const double next = time + (std::isfinite(step) ? std::max(0.0, step) : 0.0);
    if (next < lo || next >= hi)
        return lo + wrap_time(next - lo, span, true);
    return next;
}

std::vector<double> snap_landmarks(const Timeline& timeline) {
    std::vector<double> marks;
    marks.reserve(3 + timeline.strips.size() * 2 + timeline.poses.size() + timeline.moves.size());
    marks.push_back(0.0);
    marks.push_back(playback_end(timeline));
    marks.push_back(double(timeline.duration));
    for (const Strip& strip : timeline.strips) {
        marks.push_back(double(strip.start));
        marks.push_back(double(strip.end()));
    }
    for (const PoseKey& key : timeline.poses)
        marks.push_back(double(key.time));
    for (const MoveKey& key : timeline.moves)
        marks.push_back(double(key.time));
    return marks;
}

bool snap_time(const std::vector<double>& landmarks, double time, double px_per_second,
               double radius_px, double duration, double& out) noexcept {
    if (!std::isfinite(time) || !std::isfinite(px_per_second) || px_per_second <= 0.0 ||
        !std::isfinite(radius_px) || !(radius_px >= 0.0))
        return false;
    double best = radius_px;
    bool found = false;
    double pick = 0.0;
    for (const double mark : landmarks) {
        if (!std::isfinite(mark))
            continue;
        const double distance = std::abs(mark - time) * px_per_second;
        if (distance <= best) {
            best = distance;
            pick = mark;
            found = true;
        }
    }
    if (found)
        out = std::clamp(pick, 0.0, std::max(0.0, duration));
    return found;
}

double strip_clip_time(const Strip& strip, double t) noexcept {
    return double(strip.trim_in) + std::max(0.0, t - double(strip.start)) * double(strip.speed);
}

float crossfade_weight(const Strip& a, const Strip& b, double t) noexcept {
    const double begin = b.start;
    const double end = std::min(a.end(), b.end());
    if (!(end > begin))
        return 1.0f;
    return ease(Easing::Smooth, float((t - begin) / (end - begin)));
}

double hold_clip_time(const Strip& strip) noexcept {
    const double lead = std::min(kHoldLead, double(strip.length) * 0.5);
    return strip_clip_time(strip, double(strip.end()) - lead);
}

std::size_t clip_layers(const Timeline& timeline, std::uint32_t uid, double t,
                        ClipLayer* out, std::size_t cap) noexcept {
    if (!out || !cap)
        return 0;
    const Strip* ended = nullptr;
    const Strip* active[kMaxStrips]{};
    std::size_t active_count = 0;
    const Strip* const first = timeline.strips.data();
    for (const Strip& strip : timeline.strips) {
        if (strip.uid != uid || t < strip.start)
            continue;
        if (t >= strip.end()) {
            if (!ended || strip.end() > ended->end() ||
                (strip.end() == ended->end() && strip.start >= ended->start))
                ended = &strip;
            continue;
        }
        if (active_count < kMaxStrips)
            active[active_count++] = &strip;
    }
    if (!active_count) {
        if (!ended)
            return 0;
        out[0] = {ended, hold_clip_time(*ended), 1.0f, std::size_t(ended - first), true};
        return 1;
    }
    // Stable sort active strips chronologically by start time (preserving wire order on ties).
    for (std::size_t i = 1; i < active_count; ++i) {
        const Strip* key = active[i];
        std::size_t j = i;
        while (j > 0 && active[j - 1]->start > key->start) {
            active[j] = active[j - 1];
            --j;
        }
        active[j] = key;
    }
    const std::size_t keep = std::min(active_count, cap);
    const std::size_t skip = active_count - keep;
    for (std::size_t i = 0; i < keep; ++i) {
        const Strip* s = active[skip + i];
        out[i] = {s, strip_clip_time(*s, t), 1.0f, std::size_t(s - first), false};
    }
    if (keep == 2) {
        const float weight = crossfade_weight(*out[0].strip, *out[1].strip, t);
        out[0].weight = 1.0f - weight;
        out[1].weight = weight;
    } else if (keep > 2) {
        // Crossfade consecutive overlapping full-body override strips while keeping
        // masked/additive overlay strips at full weight.
        for (std::size_t i = 1; i < keep; ++i) {
            const Strip& cur = *out[i].strip;
            if (cur.mask != StripMask::Full || cur.additive)
                continue;
            for (std::size_t j = i; j > 0; --j) {
                const Strip& prev = *out[j - 1].strip;
                if (prev.mask == StripMask::Full && !prev.additive) {
                    const float w = crossfade_weight(prev, cur, t);
                    out[j - 1].weight *= (1.0f - w);
                    out[i].weight = w;
                    break;
                }
            }
        }
    }
    return keep;
}

float chain_blend(float blend, float previous_length, float length) noexcept {
    if (!finite(blend) || !finite(previous_length) || !finite(length))
        return 0.0f;
    blend = std::clamp(blend, 0.0f, kChainBlendMax);
    return std::max(0.0f, std::min({blend, previous_length * kChainBlendShare,
                                    length * kChainBlendShare}));
}

std::vector<std::size_t> chain_order(const Timeline& timeline, std::uint32_t uid) {
    std::vector<std::size_t> order;
    for (std::size_t i = 0; i < timeline.strips.size(); ++i)
        if (timeline.strips[i].uid == uid)
            order.push_back(i);
    std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        return timeline.strips[a].start < timeline.strips[b].start;
    });
    return order;
}

ChainPlan plan_chain(const Timeline& timeline, std::uint32_t uid, float length,
                     float blend, float at_time) noexcept {
    ChainPlan plan;
    plan.duration = timeline.duration;
    if (!finite(length) || length < kStripMinLength)
        length = kStripMinLength;
    const Strip* last = nullptr;
    const bool at_playhead = finite(at_time);
    if (at_playhead) {
        const float at = std::round(std::clamp(at_time, 0.0f, kDurationMax) * 10000.0f) / 10000.0f;
        for (std::size_t i = 0; i < timeline.strips.size(); ++i) {
            const Strip& strip = timeline.strips[i];
            if (strip.uid == uid && strip.start - 1e-4f <= at && at <= strip.end() + 1e-4f
                && (!last || strip.end() >= last->end())) {
                last = &strip;
                plan.after = i;
            }
        }
        while (last) {
            const float reach = last->end();
            const Strip* next = nullptr;
            std::size_t next_index = 0;
            for (std::size_t i = 0; i < timeline.strips.size(); ++i) {
                const Strip& strip = timeline.strips[i];
                if (strip.uid == uid && strip.start <= reach + 1e-4f && strip.end() > reach + 1e-4f
                    && (!next || strip.end() > next->end())) {
                    next = &strip;
                    next_index = i;
                }
            }
            if (!next)
                break;
            last = next;
            plan.after = next_index;
        }
        if (!last)
            plan.start = at;
    } else {
        for (std::size_t i = 0; i < timeline.strips.size(); ++i) {
            const Strip& strip = timeline.strips[i];
            if (strip.uid == uid && (!last || strip.end() >= last->end())) {
                last = &strip;
                plan.after = i;
            }
        }
    }
    if (last) {
        plan.chained = true;
        plan.blend = chain_blend(blend, last->length, length);
        plan.start = std::round(std::max(0.0f, last->end() - plan.blend) * 10000.0f) / 10000.0f;
        plan.blend = std::max(0.0f, last->end() - plan.start);
    }
    if (plan.start > kDurationMax - kStripMinLength)
        return plan;
    plan.length = std::min(length, kDurationMax - plan.start);
    const float end = plan.start + plan.length;
    if (end > plan.duration)
        plan.duration = std::min(kDurationMax, std::ceil(end - 1e-4f));
    plan.duration = std::max(plan.duration, kDurationMin);
    plan.ok = true;
    return plan;
}

Planar compose(const Planar& a, const Planar& b) noexcept {
    const float c = std::cos(a.yaw), s = std::sin(a.yaw);
    Planar out;
    out.x = a.x + c * b.x - s * b.y;
    out.y = a.y + s * b.x + c * b.y;
    out.yaw = a.yaw + b.yaw;
    return out;
}

Planar inverse(const Planar& a) noexcept {
    const float c = std::cos(a.yaw), s = std::sin(a.yaw);
    Planar out;
    out.x = -(c * a.x + s * a.y);
    out.y = -(-s * a.x + c * a.y);
    out.yaw = -a.yaw;
    return out;
}

Planar planar_of(const rig::BoneTransform& transform) noexcept {
    const rig::Quat q = normalized(transform.rotation);
    Planar out;
    out.x = transform.position[0];
    out.y = transform.position[1];
    out.yaw = std::atan2(2.0f * (q.w * q.z + q.x * q.y), 1.0f - 2.0f * (q.y * q.y + q.z * q.z));
    if (!finite(out.x) || !finite(out.y) || !finite(out.yaw))
        return Planar{};
    return out;
}

rig::BoneTransform planar_transform(const Planar& planar) noexcept {
    rig::BoneTransform out;
    out.position[0] = planar.x;
    out.position[1] = planar.y;
    out.position[2] = 0.0f;
    out.scale = 1.0f;
    out.rotation = {0.0f, 0.0f, std::sin(planar.yaw * 0.5f), std::cos(planar.yaw * 0.5f)};
    return out;
}

bool chain_offset(const Timeline& timeline, std::size_t index, RootMotion motion, void* context,
                  Planar& out) {
    out = Planar{};
    if (index >= timeline.strips.size() || !motion)
        return false;
    const std::vector<std::size_t> order = chain_order(timeline, timeline.strips[index].uid);
    Planar offset;
    bool travelled = false;
    for (std::size_t at = 1; at < order.size() && order[at - 1] != index; ++at) {
        const Strip& before = timeline.strips[order[at - 1]];
        const Strip& strip = timeline.strips[order[at]];
        if (!travelled && before.in_place && strip.in_place)
            continue;
        travelled = true;
        const double handoff = strip.start < before.end() ? strip_clip_time(before, strip.start)
                                                          : hold_clip_time(before);
        Planar from, to;
        if (!motion(context, before, handoff, from) ||
            !motion(context, strip, strip_clip_time(strip, strip.start), to))
            return false;
        offset = compose(compose(offset, from), inverse(to));
    }
    out = offset;
    return true;
}

rig::ClothSettings blend_cloth(const rig::ClothSettings& a, const rig::ClothSettings& b,
                               float u) noexcept {
    if (!(u > 0.0f))
        return a;
    if (u >= 1.0f)
        return b;
    rig::ClothSettings result = u < 0.5f ? a : b;
    result.stiffness = lerp(a.stiffness, b.stiffness, u);
    result.damping = lerp(a.damping, b.damping, u);
    result.gravity = lerp(a.gravity, b.gravity, u);
    result.wind = lerp(a.wind, b.wind, u);
    return result;
}

rig::Pose blend_pose(const rig::Pose& a, const rig::Pose& b, float u) {
    if (!(u > 0.0f))
        return a;
    if (u >= 1.0f) {
        rig::Pose result = b;
        result.preset = a.preset;
        result.clip = a.clip;
        result.cloth = a.cloth;
        result.mesh = a.mesh;
        result.attach = a.attach;
        return result;
    }
    rig::Pose result = a;
    for (std::size_t control = 0; control < rig::kControlCount; ++control)
        result.controls[control] = rig::clamp_control(
            rig::Control(control), lerp(a.controls[control], b.controls[control], u));
    for (std::size_t index = 0; index < rig::kDetailCount; ++index) {
        const auto detail = rig::Detail(index);
        const bool stepped = detail == rig::Detail::HandPresetL ||
                             detail == rig::Detail::HandPresetR || detail == rig::Detail::LookAt ||
                             detail == rig::Detail::FacePreset;
        if (stepped)
            result.details[index] = u < 0.5f ? a.details[index] : b.details[index];
        else
            result.details[index] = std::int8_t(rig::clamp_detail(
                detail,
                std::floor(lerp(float(a.details[index]), float(b.details[index]), u) + 0.5f)));
    }
    result.bones.clear();
    auto turn = [&](std::uint32_t key, const rig::BoneAngles& from, const rig::BoneAngles& to) {
        const rig::Quat q = slerp(rig::angles_quat(from), rig::angles_quat(to), u);
        result.set_bone(key, rig::quat_angles(q));
    };
    for (const rig::BoneOverride& bone : a.bones) {
        const rig::BoneAngles* other = b.find(bone.key);
        turn(bone.key, bone.angles, other ? *other : rig::BoneAngles{});
    }
    for (const rig::BoneOverride& bone : b.bones)
        if (!a.find(bone.key))
            turn(bone.key, rig::BoneAngles{}, bone.angles);
    for (std::size_t limb = 0; limb < rig::kLimbCount; ++limb) {
        const rig::LimbTarget& from = a.ik.limbs[limb];
        const rig::LimbTarget& to = b.ik.limbs[limb];
        rig::LimbTarget& into = result.ik.limbs[limb];
        if (from.enabled && to.enabled) {
            into.enabled = true;
            for (int axis = 0; axis < 3; ++axis)
                into.target[axis] = lerp(from.target[axis], to.target[axis], u);
            into.roll = rig::quantize_ik_roll(lerp(from.roll, to.roll, u));
        } else {
            into = u < 0.5f ? from : to;
        }
    }
    result.ik.pelvis_z = rig::quantize_pelvis(lerp(a.ik.pelvis_z, b.ik.pelvis_z, u));
    result.ik.stretch = u < 0.5f ? a.ik.stretch : b.ik.stretch;
    for (std::size_t axis = 0; axis < 3; ++axis) {
        result.root_pos[axis] = std::clamp(lerp(a.root_pos[axis], b.root_pos[axis], u),
                                           -rig::kRootPositionLimit, rig::kRootPositionLimit);
        result.root_rot[axis] = std::clamp(lerp(a.root_rot[axis], b.root_rot[axis], u),
                                           -rig::kRootAngleLimit, rig::kRootAngleLimit);
    }
    return result;
}

bool evaluate_pose(const Timeline& timeline, std::uint32_t uid, double t, rig::Pose& out) {
    const PoseKey* before = nullptr;
    const PoseKey* after = nullptr;
    bracket(timeline.poses, uid, t, before, after);
    if (!before && !after)
        return false;
    if (!before) {
        out = after->pose;
        return true;
    }
    if (!after) {
        out = before->pose;
        return true;
    }
    const double span = double(after->time) - double(before->time);
    const float u = span > 0.0
                        ? ease(before->easing, before->bezier, float((t - before->time) / span))
                        : 1.0f;
    out = blend_pose(before->pose, after->pose, u);
    return true;
}

bool evaluate_cloth(const Timeline& timeline, std::uint32_t uid, double t,
                    rig::ClothSettings& out) noexcept {
    const PoseKey* before = nullptr;
    const PoseKey* after = nullptr;
    for (const PoseKey& key : timeline.poses) {
        if (key.uid != uid || !key.cloth)
            continue;
        if (key.time <= t) {
            if (!before || key.time >= before->time)
                before = &key;
        } else if (!after || key.time < after->time) {
            after = &key;
        }
    }
    if (!before && !after)
        return false;
    if (!before || !after) {
        out = (before ? before : after)->pose.cloth;
        return true;
    }
    const double span = double(after->time) - double(before->time);
    const float u = span > 0.0
                        ? ease(before->easing, before->bezier, float((t - before->time) / span))
                        : 1.0f;
    out = blend_cloth(before->pose.cloth, after->pose.cloth, u);
    return true;
}

bool MoveSample::same(const MoveSample& other) const noexcept {
    for (int axis = 0; axis < 3; ++axis)
        if (position[axis] != other.position[axis] || angles[axis] != other.angles[axis] ||
            color[axis] != other.color[axis])
            return false;
    return scale == other.scale && visible == other.visible && light == other.light &&
           intensity == other.intensity && radius == other.radius &&
           inner_cone == other.inner_cone && outer_cone == other.outer_cone &&
           softness == other.softness;
}

bool move_row(const Timeline* timeline, std::uint32_t uid, double t, double row[7]) noexcept {
    if (!timeline || !uid || !row || !std::isfinite(t))
        return false;
    MoveSample sample;
    if (!evaluate_move(*timeline, uid, t, sample))
        return false;
    for (int axis = 0; axis < 3; ++axis) {
        row[axis] = sample.position[axis];
        row[axis + 3] = sample.angles[axis];
    }
    row[6] = sample.scale;
    return true;
}

bool evaluate_move(const Timeline& timeline, std::uint32_t uid, double t,
                   MoveSample& out) noexcept {
    const MoveKey* before = nullptr;
    const MoveKey* after = nullptr;
    bracket(timeline.moves, uid, t, before, after);
    if (!before && !after)
        return false;
    const MoveKey& a = before ? *before : *after;
    const MoveKey& b = after ? *after : *before;
    float u = 0.0f;
    if (before && after) {
        const double span = double(b.time) - double(a.time);
        u = span > 0.0 ? ease(a.easing, a.bezier, float((t - a.time) / span)) : 1.0f;
    }
    for (int axis = 0; axis < 3; ++axis) {
        out.position[axis] = lerp(a.position[axis], b.position[axis], u);
        out.angles[axis] = lerp_angle(a.angles[axis], b.angles[axis], u);
        out.color[axis] = lerp(a.color[axis], b.color[axis], u);
    }
    out.scale = lerp(a.scale, b.scale, u);
    out.visible = u < 0.5f ? a.visible : b.visible;
    out.light = a.light || b.light;
    out.intensity = lerp(a.intensity, b.intensity, u);
    out.radius = lerp(a.radius, b.radius, u);
    out.inner_cone = lerp(a.inner_cone, b.inner_cone, u);
    out.outer_cone = lerp(a.outer_cone, b.outer_cone, u);
    out.softness = lerp(a.softness, b.softness, u);
    return true;
}

bool valid_action(unsigned kind, double value, const double pose[7]) noexcept {
    if (!pose || !std::isfinite(value) || value < 0 || value != std::floor(value))
        return false;
    for (int i = 0; i < 7; ++i)
        if (!std::isfinite(pose[i]))
            return false;
    const double op = pose[0];
    if (op < 0 || op != std::floor(op))
        return false;
    const bool dense_timeline_op = (kind == 0 && (op == 4.0 || op == 5.0));
    if (!dense_timeline_op && value >= double(kActionTargets))
        return false;
    if (dense_timeline_op && (value < 1.0 || value > 4294967295.0))
        return false;
    auto zero = [&](int from, int to) {
        for (int i = from; i <= to; ++i)
            if (pose[i] != 0.0)
                return false;
        return true;
    };
    auto in_time = [](double t) { return t >= 0.0 && t <= double(kDurationMax); };
    auto merge_ok = [](double m) { return m == 0.0 || m == 1.0; };
    auto flags_ok = [](double f) {
        if (f < 0 || f > double(kStripFlags) || f != std::floor(f))
            return false;
        const std::uint32_t bits = std::uint32_t(f);
        if (bits & ~kStripFlags)
            return false;
        if (((bits & kStripMaskBits) >> kStripMaskShift) >= std::uint32_t(StripMask::Count))
            return false;
        const std::uint32_t add_ref_raw = (bits & kStripAdditiveRefBits) >> kStripAdditiveRefShift;
        if (add_ref_raw >= std::uint32_t(AdditiveRef::Count) ||
            (add_ref_raw != 0u && !(bits & kStripAdditive)))
            return false;
        if (((bits & kStripWeightBits) >> kStripWeightShift) > 101u)
            return false;
        return true;
    };
    auto speed_ok = [](double v) {
        return v >= double(rig::kClipSpeedMin) - 1e-6 && v <= double(rig::kClipSpeedMax) + 1e-6;
    };
    auto length_ok = [](double v) {
        return v >= double(kStripMinLength) - 1e-6 && v <= double(kDurationMax);
    };
    auto blend_ok = [](double v) { return v >= 0.0 && v <= double(kChainBlendMax); };
    switch (kind) {
    case 0:
        if (op == 4)
            return value >= 1.0 && value <= 4294967295.0 && zero(1, 6);
        if (op == 5)
            return value >= 1.0 && value <= 4294967295.0 && in_time(pose[1]) && zero(2, 6);
        if (value != 0)
            return false;
        if (op == 0)
            return pose[1] >= double(kDurationMin) && pose[1] <= double(kDurationMax) &&
                   zero(2, 6);
        if (op == 1)
            return in_time(pose[1]) && zero(2, 6);
        if (op == 2 || op == 3)
            return (pose[1] == 0.0 || pose[1] == 1.0) && zero(2, 6);
        return false;
    case 1:
        if (op == 0)
            return pose[1] >= 1 && pose[1] <= 4294967295.0 && pose[1] == std::floor(pose[1]) &&
                   in_time(pose[2]) && length_ok(pose[3]) && speed_ok(pose[4]) &&
                   flags_ok(pose[5]) && pose[6] == 0.0;
        if (op == 1)
            return in_time(pose[1]) && length_ok(pose[2]) && pose[3] >= 0.0 &&
                   pose[3] <= double(kTrimMax) && speed_ok(pose[4]) && flags_ok(pose[5]) &&
                   merge_ok(pose[6]);
        if (op == 2)
            return zero(1, 6);
        if (op == 3)
            return pose[1] >= 1 && pose[1] <= 4294967295.0 && pose[1] == std::floor(pose[1]) &&
                   length_ok(pose[2]) && blend_ok(pose[3]) && speed_ok(pose[4]) &&
                   flags_ok(pose[5]) && (pose[6] == 0.0 || length_ok(pose[6]));
        if (op == 4)
            return blend_ok(pose[1]) && zero(2, 6);
        if (op == 5)
            return zero(1, 6);
        return false;
    case 2:
    case 3:
        if (op == 0)
            return in_time(pose[1]) &&
                   (kind == 2
                        ? (pose[2] == 0.0 || pose[2] == 1.0) && zero(3, 6)
                        : pose[2] == 0.0 &&
                              (pose[3] == 0.0 || pose[3] == 1.0 || pose[3] == 2.0 ||
                               pose[3] == 3.0) &&
                              zero(4, 6));
        if (op == 1)
            return in_time(pose[1]) && zero(2, 5) && merge_ok(pose[6]);
        if (op == 2)
            return pose[1] >= 0 && pose[1] < double(Easing::Count) &&
                   pose[1] == std::floor(pose[1]) && zero(2, 6);
        if (op == 3)
            return pose[1] == 0.0 && (kind == 2 ? pose[2] == 0.0 || pose[2] == 1.0
                                                : pose[2] == 0.0) &&
                   zero(3, 6);
        if (op == 4)
            return pose[1] == std::floor(pose[1]) &&
                   (kind == 3 ? pose[1] >= 0 && pose[1] < double(kMoveCurveChannels)
                              : face_curve_channel(pose[1]) >= 0) &&
                   std::abs(pose[2]) <= 1.0e6 && (pose[3] == 0.0 || pose[3] == 1.0) &&
                   (pose[3] == 1.0 ? in_time(pose[4]) : pose[4] == 0.0) && pose[5] == 0.0 &&
                   merge_ok(pose[6]);
        if (op == 5) {
            auto x_ok = [](double x) { return x >= 0.0 && x <= 1.0; };
            auto y_ok = [](double y) {
                return y >= double(kBezierYMin) && y <= double(kBezierYMax);
            };
            return x_ok(pose[1]) && y_ok(pose[2]) && x_ok(pose[3]) && y_ok(pose[4]) &&
                   zero(5, 6);
        }
        return false;
    default:
        return false;
    }
}

std::vector<Overlap> overlaps(const Timeline& timeline) {
    std::vector<Overlap> result;
    const auto& strips = timeline.strips;
    for (std::size_t i = 0; i < strips.size(); ++i)
        for (std::size_t j = i + 1; j < strips.size(); ++j) {
            if (strips[i].uid != strips[j].uid)
                continue;
            const bool i_first = strips[i].start <= strips[j].start;
            const std::size_t a = i_first ? i : j, b = i_first ? j : i;
            const float start = strips[b].start;
            const float end = std::min(strips[a].end(), strips[b].end());
            if (end > start)
                result.push_back({a, b, start, end});
        }
    return result;
}

int face_curve_channel(double detail) noexcept {
    if (!std::isfinite(detail) || detail != std::floor(detail))
        return -1;
    for (unsigned slot = 0; slot < kFaceCurveChannels; ++slot)
        if (double(unsigned(kFaceCurveDetails[slot])) == detail)
            return int(slot);
    static constexpr rig::Detail kFaceLrDetails[8]{
        rig::Detail::BlinkDelta,  rig::Detail::SmileDelta, rig::Detail::BrowsDelta,
        rig::Detail::SquintDelta, rig::Detail::CheekL,     rig::Detail::CheekR,
        rig::Detail::UpperLip,    rig::Detail::LowerLip};
    for (unsigned slot = 0; slot < 8; ++slot)
        if (double(unsigned(kFaceLrDetails[slot])) == detail)
            return int(kFaceCurveChannels + slot);
    return -1;
}

namespace {
template <class T>
float move_channel_of(const T& key, unsigned channel) noexcept {
    if (channel < 3)
        return key.position[channel];
    if (channel < 6)
        return key.angles[channel - 3];
    switch (channel) {
    case 6: return key.scale;
    case 7: return key.intensity;
    case 8: return key.softness;
    case 9: return key.color[0];
    case 10: return key.color[1];
    case 11: return key.color[2];
    case 12: return key.radius;
    case 13: return key.inner_cone;
    case 14: return key.outer_cone;
    default: return 0.0f;
    }
}
}

float move_channel(const MoveKey& key, unsigned channel) noexcept {
    return move_channel_of(key, channel);
}
float move_channel(const MoveSample& sample, unsigned channel) noexcept {
    return move_channel_of(sample, channel);
}

bool set_move_channel(MoveKey& key, unsigned channel, float value) noexcept {
    if (!finite(value) || channel >= kMoveCurveChannels || (channel >= 7 && !key.light))
        return false;
    if (channel < 3)
        key.position[channel] = std::clamp(value, -1.0e6f, 1.0e6f);
    else if (channel < 6)
        key.angles[channel - 3] = std::clamp(value, -1.0e5f, 1.0e5f);
    else if (channel == 6)
        key.scale = std::clamp(value, 0.05f, 20.0f);
    else if (channel == 7)
        key.intensity = std::clamp(value, 0.0f, 100.0f);
    else if (channel == 8)
        key.softness = std::clamp(value, 0.0f, 1.0f);
    else if (channel >= 9 && channel <= 11)
        key.color[channel - 9] = std::clamp(value, 0.0f, 1.0f);
    else if (channel == 12)
        key.radius = std::clamp(value, kRadiusMin, kRadiusMax);
    else if (channel == 13)
        key.inner_cone = std::clamp(value, 0.0f, kInnerConeMax);
    else if (channel == 14)
        key.outer_cone = std::clamp(value, kOuterConeMin, kOuterConeMax);
    return true;
}

float face_channel(const rig::Pose& pose, unsigned slot) noexcept {
    return slot < kFaceCurveChannels ? float(pose.detail(kFaceCurveDetails[slot])) : 0.0f;
}

bool set_face_channel(rig::Pose& pose, unsigned slot, float value) noexcept {
    if (slot >= kFaceCurveChannels || !finite(value))
        return false;
    const rig::Detail detail = kFaceCurveDetails[slot];
    pose.details[std::size_t(detail)] = std::int8_t(rig::clamp_detail(detail, value));
    return true;
}

bool sample_curve(const Timeline& timeline, bool face, std::uint32_t uid, unsigned channel,
                  double t, float& out) {
    if (face) {
        if (channel >= kFaceCurveChannels)
            return false;
        const PoseKey* before = nullptr;
        const PoseKey* after = nullptr;
        bracket(timeline.poses, uid, t, before, after);
        if (!before && !after)
            return false;
        if (!before) {
            out = face_channel(after->pose, channel);
            return true;
        }
        if (!after) {
            out = face_channel(before->pose, channel);
            return true;
        }
        const double span = double(after->time) - double(before->time);
        const float u =
            span > 0.0 ? ease(before->easing, before->bezier, float((t - before->time) / span))
                       : 1.0f;
        out = lerp(face_channel(before->pose, channel), face_channel(after->pose, channel), u);
        return true;
    }
    if (channel >= kMoveCurveChannels)
        return false;
    MoveSample sample;
    if (!evaluate_move(timeline, uid, t, sample))
        return false;
    out = move_channel(sample, channel);
    return true;
}

const char* curve_unit(bool face, unsigned channel) noexcept {
    if (face)
        return "";
    if ((channel >= 3 && channel < 6) || channel == 13 || channel == 14)
        return "\xC2\xB0";
    if (channel == 6)
        return "x";
    return "";
}

CurveRange curve_range(double min_value, double max_value, double flat_pad) noexcept {
    CurveRange range;
    if (!std::isfinite(min_value) || !std::isfinite(max_value))
        return range;
    if (min_value > max_value)
        std::swap(min_value, max_value);
    const double pad = std::isfinite(flat_pad) && flat_pad > 0 ? flat_pad : 1.0;
    if (max_value - min_value < 1e-9) {
        range.low = min_value - pad;
        range.high = max_value + pad;
    } else {
        range.low = min_value;
        range.high = max_value;
    }
    return range;
}

double curve_normalize(const CurveRange& range, double value) noexcept {
    const double span = range.high - range.low;
    if (!std::isfinite(value) || !(span > 0))
        return 0.5;
    return (value - range.low) / span;
}

double curve_denormalize(const CurveRange& range, double unit) noexcept {
    const double span = range.high - range.low;
    if (!std::isfinite(unit) || !(span > 0))
        return range.low;
    return range.low + unit * span;
}

}
