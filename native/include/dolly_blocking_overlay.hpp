#pragma once
// 3D blocking overlays for the Anim dock: the selected object's Move track as
// a speed-colored motion trail with a tick at each key, and the onion-skin
// ghosts of a character's previous / next Pose keys (else Move keys, else its
// clip a quarter second either side of the playhead).
//
// Engine-free and allocation-bounded: sampling reads the decoded DLYANM01
// timeline (anim::evaluate_move), projection reuses the path guides' clipped
// projection (near plane plus the four viewport planes). The overlay draws the
// result; the game thread solves the ghost skeletons
// (scene_sandbox_runtime::onion_skin).
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>
#include "dolly_anim_timeline.hpp"
#include "dolly_clip_browse.hpp"
#include "dolly_visualization.hpp"

namespace dolly::blocking {

// About 24 samples per second of the track, never more than 240 segments.
inline constexpr double kTrailRate = 24.0;
inline constexpr std::size_t kMaxTrailSegments = 240;
inline constexpr std::size_t kMaxTrailTicks = 64;
// Stick-figure links of one ghost (clip_browse::kMaxStickBones bones at most).
inline constexpr std::size_t kMaxGhostLinks = 160;

// World samples of one object's Move track between its first and last key.
struct TrailSamples {
    std::uint32_t uid = 0;
    std::array<std::array<double, 3>, kMaxTrailSegments + 1> points{};
    std::array<double, kMaxTrailSegments + 1> times{};
    std::size_t count = 0;  // points (segments + 1); 0 without a trail
    // Each move key of the object: its world position and timeline index.
    std::array<std::array<double, 3>, kMaxTrailTicks> keys{};
    std::array<int, kMaxTrailTicks> key_index{};
    std::size_t key_count = 0;
    // The fastest segment (world units per second), the heat scale.
    double peak_speed = 0.0;
};

// World units per second of segment i - 1 -> i.
inline double segment_speed(const TrailSamples& samples, std::size_t i) noexcept {
    if (i == 0 || i >= samples.count)
        return 0.0;
    const double dt = samples.times[i] - samples.times[i - 1];
    if (!(dt > 0.0))
        return 0.0;
    double length = 0.0;
    for (std::size_t axis = 0; axis < 3; ++axis) {
        const double d = samples.points[i][axis] - samples.points[i - 1][axis];
        length += d * d;
    }
    return std::sqrt(length) / dt;
}

// Samples the Move track of `uid`. False (count 0) without at least two move
// keys at distinct times, or a uid of 0.
inline bool sample_trail(const anim::Timeline& timeline, std::uint32_t uid,
                         TrailSamples& out) noexcept {
    out.uid = uid;
    out.count = out.key_count = 0;
    out.peak_speed = 0.0;
    if (!uid)
        return false;
    double first = 0.0, last = 0.0;
    bool any = false;
    for (std::size_t i = 0; i < timeline.moves.size(); ++i) {
        const anim::MoveKey& key = timeline.moves[i];
        if (key.uid != uid || !std::isfinite(key.time))
            continue;
        const double time = double(key.time);
        first = any ? std::min(first, time) : time;
        last = any ? std::max(last, time) : time;
        any = true;
        if (out.key_count < kMaxTrailTicks) {
            for (int axis = 0; axis < 3; ++axis)
                out.keys[out.key_count][std::size_t(axis)] = double(key.position[axis]);
            out.key_index[out.key_count] = int(i);
            ++out.key_count;
        }
    }
    if (!any || last - first < 1e-4) {
        out.count = 0;
        return false;
    }
    const auto segments = std::size_t(std::clamp(
        std::ceil((last - first) * kTrailRate), 1.0, double(kMaxTrailSegments)));
    for (std::size_t i = 0; i <= segments; ++i) {
        const double time = i == segments ? last : first + (last - first) * double(i) / segments;
        anim::MoveSample sample;
        if (!anim::evaluate_move(timeline, uid, time, sample)) {
            out.count = 0;
            return false;
        }
        for (int axis = 0; axis < 3; ++axis)
            out.points[i][std::size_t(axis)] = double(sample.position[axis]);
        out.times[i] = time;
    }
    out.count = segments + 1;
    for (std::size_t i = 1; i < out.count; ++i)
        out.peak_speed = std::max(out.peak_speed, segment_speed(out, i));
    return true;
}

// Speed heat 0..1: the segment against the trail's own fastest one, so a slow
// drift and a sprint both read from cool to warm.
inline float segment_heat(const TrailSamples& samples, std::size_t i) noexcept {
    if (!(samples.peak_speed > 1e-6))
        return 0.0f;
    return float(std::clamp(segment_speed(samples, i) / samples.peak_speed, 0.0, 1.0));
}

// Cool blue-silver (slow) to warm amber-gold (fast), 0..1 channels.
struct Rgb {
    float r = 0, g = 0, b = 0;
};
inline Rgb heat_color(float heat) noexcept {
    const float u = std::clamp(std::isfinite(heat) ? heat : 0.0f, 0.0f, 1.0f);
    constexpr Rgb kCool{.62f, .74f, .90f};  // blue-silver
    constexpr Rgb kWarm{1.0f, .72f, .26f};  // amber-gold
    return {kCool.r + (kWarm.r - kCool.r) * u, kCool.g + (kWarm.g - kCool.g) * u,
            kCool.b + (kWarm.b - kCool.b) * u};
}

struct TrailLine {
    VisualizationPoint a{}, b{};
    float heat = 0.0f;
};
struct TrailTick {
    VisualizationPoint at{};
    bool selected = false;
};
struct TrailGeometry {
    std::array<TrailLine, kMaxTrailSegments> lines{};
    std::array<TrailTick, kMaxTrailTicks> ticks{};
    std::size_t line_count = 0, tick_count = 0;
};

// Projects the samples (each segment clipped like every other guide) and the
// key ticks; `selected_key` is the timeline index of the dock's selected move
// key (-1 none). False when nothing lands on screen.
inline bool project_trail(const TrailSamples& samples, const VisualizationView& view,
                          int selected_key, TrailGeometry& out) noexcept {
    out.line_count = out.tick_count = 0;
    for (std::size_t i = 1; i < samples.count && out.line_count < out.lines.size(); ++i) {
        TrailLine& line = out.lines[out.line_count];
        if (!project_visualization_line(view, samples.points[i - 1], samples.points[i], line.a,
                                        line.b))
            continue;
        line.heat = segment_heat(samples, i);
        ++out.line_count;
    }
    for (std::size_t i = 0; i < samples.key_count && out.tick_count < out.ticks.size(); ++i) {
        TrailTick& tick = out.ticks[out.tick_count];
        if (!project_visualization_point(view, samples.keys[i], tick.at))
            continue;
        tick.selected = samples.key_index[i] == selected_key;
        ++out.tick_count;
    }
    return out.line_count > 0 || out.tick_count > 0;
}

// The Pose keys of `uid` either side of `time`: `previous` the latest strictly
// before it, `next` the earliest strictly after it (timeline indices, -1 for
// none). A key sitting on the playhead is the pose already on screen, so it is
// neither.
inline void pose_key_neighbors(const anim::Timeline& timeline, std::uint32_t uid, double time,
                               int& previous, int& next) noexcept {
    previous = next = -1;
    constexpr double kOn = 1e-4;
    for (std::size_t i = 0; i < timeline.poses.size(); ++i) {
        const anim::PoseKey& key = timeline.poses[i];
        if (key.uid != uid || !std::isfinite(key.time))
            continue;
        const double at = double(key.time);
        if (at < time - kOn &&
            (previous < 0 || at > double(timeline.poses[std::size_t(previous)].time)))
            previous = int(i);
        if (at > time + kOn && (next < 0 || at < double(timeline.poses[std::size_t(next)].time)))
            next = int(i);
    }
}

// The Move keys of `uid` either side of `time`, exactly like
// pose_key_neighbors (a key on the playhead is neither).
inline void move_key_neighbors(const anim::Timeline& timeline, std::uint32_t uid, double time,
                               int& previous, int& next) noexcept {
    previous = next = -1;
    constexpr double kOn = 1e-4;
    for (std::size_t i = 0; i < timeline.moves.size(); ++i) {
        const anim::MoveKey& key = timeline.moves[i];
        if (key.uid != uid || !std::isfinite(key.time))
            continue;
        const double at = double(key.time);
        if (at < time - kOn &&
            (previous < 0 || at > double(timeline.moves[std::size_t(previous)].time)))
            previous = int(i);
        if (at > time + kOn && (next < 0 || at < double(timeline.moves[std::size_t(next)].time)))
            next = int(i);
    }
}

// Where one onion-skin ghost samples the character: a Pose key, a Move key
// or (blocking a clip) a fixed offset from the playhead.
enum class GhostSource : std::uint8_t { None = 0, Pose = 1, Move = 2, Clip = 3 };
struct GhostTarget {
    GhostSource source = GhostSource::None;
    int key = -1;       // the pose / move key's timeline index (-1 for Clip)
    double time = 0.0;  // the timeline time the ghost shows
    bool valid() const noexcept { return source != GhostSource::None; }
    bool same(const GhostTarget& other) const noexcept {
        return source == other.source && key == other.key && time == other.time;
    }
};
// The clip fallback's offset either side of the playhead (seconds).
inline constexpr double kClipGhostOffset = 0.25;
// The previous (cyan) and next (amber) ghosts of `uid` around `time`, each
// side on its own: the bracketing Pose key first, else the bracketing Move
// key, else, while the character has clip strips, the playhead -/+ 0.25 s
// clamped to [0, duration] (none when the clamp lands on the playhead).
inline void ghost_targets(const anim::Timeline& timeline, std::uint32_t uid, double time,
                          GhostTarget& previous, GhostTarget& next) noexcept {
    previous = next = GhostTarget{};
    if (!uid || !std::isfinite(time))
        return;
    int before = -1, after = -1;
    pose_key_neighbors(timeline, uid, time, before, after);
    if (before >= 0)
        previous = {GhostSource::Pose, before, double(timeline.poses[std::size_t(before)].time)};
    if (after >= 0)
        next = {GhostSource::Pose, after, double(timeline.poses[std::size_t(after)].time)};
    if (!previous.valid() || !next.valid()) {
        move_key_neighbors(timeline, uid, time, before, after);
        if (!previous.valid() && before >= 0)
            previous = {GhostSource::Move, before,
                        double(timeline.moves[std::size_t(before)].time)};
        if (!next.valid() && after >= 0)
            next = {GhostSource::Move, after, double(timeline.moves[std::size_t(after)].time)};
    }
    if ((previous.valid() && next.valid()) || !timeline.has_strips(uid))
        return;
    constexpr double kOn = 1e-4;
    const double duration = std::isfinite(timeline.duration) && timeline.duration > 0.0f
                                ? double(timeline.duration)
                                : double(anim::kDurationDefault);
    const double early = std::max(0.0, time - kClipGhostOffset);
    const double late = std::min(duration, time + kClipGhostOffset);
    if (!previous.valid() && early < time - kOn)
        previous = {GhostSource::Clip, -1, early};
    if (!next.valid() && late > time + kOn)
        next = {GhostSource::Clip, -1, late};
}
// Whether `uid` has anything the ghosts can show: Pose keys, Move keys or
// clip strips.
inline bool ghost_track(const anim::Timeline& timeline, std::uint32_t uid) noexcept {
    return uid && (timeline.has_poses(uid) || timeline.has_moves(uid) || timeline.has_strips(uid));
}

// Bone index pairs (child, parent) of the character's stick figure: its
// anatomical chain, or every non-helper bone of a creature.
inline std::vector<std::uint16_t> ghost_links(const std::vector<std::int16_t>& parents,
                                              const std::vector<rig::BoneClass>& classes) {
    std::vector<std::uint16_t> links;
    const clip_browse::StickRig stick = clip_browse::build_stick_rig(parents, classes);
    for (std::size_t i = 0; i < stick.bones.size() && links.size() / 2 < kMaxGhostLinks; ++i) {
        const int parent = stick.parent[i];
        if (parent < 0)
            continue;
        links.push_back(std::uint16_t(stick.bones[i]));
        links.push_back(std::uint16_t(stick.bones[std::size_t(parent)]));
    }
    return links;
}

struct GhostGeometry {
    std::array<VisualizationLine, kMaxGhostLinks> lines{};
    std::size_t line_count = 0;
};
// One ghost's bones on screen: `origins` holds x, y, z per skeleton bone and
// `links` the stick figure's bone pairs. Links past the origins are skipped.
inline bool project_ghost(const std::vector<float>& origins,
                          const std::vector<std::uint16_t>& links, const VisualizationView& view,
                          GhostGeometry& out) noexcept {
    out.line_count = 0;
    const std::size_t bones = origins.size() / 3;
    for (std::size_t i = 0; i + 1 < links.size() && out.line_count < out.lines.size(); i += 2) {
        const std::size_t a = links[i], b = links[i + 1];
        if (a >= bones || b >= bones)
            continue;
        const std::array<double, 3> pa{origins[a * 3], origins[a * 3 + 1], origins[a * 3 + 2]};
        const std::array<double, 3> pb{origins[b * 3], origins[b * 3 + 1], origins[b * 3 + 2]};
        VisualizationLine& line = out.lines[out.line_count];
        if (!project_visualization_line(view, pa, pb, line.a, line.b))
            continue;
        line.kind = VisualizationKind::Path;
        ++out.line_count;
    }
    return out.line_count > 0;
}

}  // namespace dolly::blocking
