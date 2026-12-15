// AnimGraph2 clips: quantization, the KV3 clip schema, frame interpolation,
// loops, in-place root motion, +non_additive folding, names and categories,
// bone-name retargeting, corrupt data, the LRU decode cache, the index cache
// and allocation-free sampling (synthetic, always run). With Deadlock
// installed it also indexes real heroes, times the cold index and checks
// decoded first frames against the bundled idle presets.
#include "dolly_source2_kv3.hpp"
#include "dolly_vnmclip.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <new>
#include <random>
#include <stdexcept>
#include <string>
#include <thread>

// Counts heap allocations while `g_count_allocs` is set.
namespace {
std::atomic<long> g_allocs{0};
std::atomic<bool> g_count_allocs{false};
}  // namespace

void* operator new(std::size_t size) {
    if (g_count_allocs)
        ++g_allocs;
    if (void* p = std::malloc(size ? size : 1))
        return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }

using namespace dolly;
using rig::BoneTransform;
using rig::Quat;
namespace s2 = dolly::source2;
namespace vc = dolly::vnmclip;

namespace {

void require(bool value, const std::string& message) {
    if (!value)
        throw std::runtime_error(message);
}

bool near(double a, double b, double eps) { return std::fabs(a - b) <= eps; }

// Rotation between two unit quaternions (either sign), stable near zero.
double angle(const Quat& a, const Quat& b) {
    const double d = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
    const double s = d < 0 ? -1.0 : 1.0;
    const double e = std::sqrt(std::pow(a.x - s * b.x, 2) + std::pow(a.y - s * b.y, 2) +
                               std::pow(a.z - s * b.z, 2) + std::pow(a.w - s * b.w, 2));
    return 4.0 * std::asin(std::min(1.0, e / 2.0));
}

double distance(const float a[3], const float b[3]) {
    return std::sqrt(std::pow(a[0] - b[0], 2) + std::pow(a[1] - b[1], 2) +
                     std::pow(a[2] - b[2], 2));
}

Quat unit(Quat q) {
    const float n = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    return {q.x / n, q.y / n, q.z / n, q.w / n};
}

Quat axis_angle(float x, float y, float z, float radians) {
    const float axis[3]{x, y, z};
    return rig::quat_axis_angle(axis, radians);
}

// ----- an in-memory KV3 clip document ---------------------------------------------

s2::Kv3 number(double v) {
    s2::Kv3 k;
    k.type = s2::Kv3::Type::Double;
    k.d = v;
    return k;
}
s2::Kv3 integer(std::int64_t v) {
    s2::Kv3 k;
    k.type = s2::Kv3::Type::Int;
    k.i = v;
    return k;
}
s2::Kv3 boolean(bool v) {
    s2::Kv3 k;
    k.type = s2::Kv3::Type::Bool;
    k.b = v;
    return k;
}
s2::Kv3 text(const std::string& v) {
    s2::Kv3 k;
    k.type = s2::Kv3::Type::String;
    k.s = v;
    return k;
}
s2::Kv3 array(std::vector<s2::Kv3> items) {
    s2::Kv3 k;
    k.type = s2::Kv3::Type::Array;
    k.arr = std::move(items);
    return k;
}
s2::Kv3 object(std::vector<std::pair<std::string, s2::Kv3>> members) {
    s2::Kv3 k;
    k.type = s2::Kv3::Type::Object;
    k.obj = std::move(members);
    return k;
}
s2::Kv3 floats(std::initializer_list<double> values) {
    std::vector<s2::Kv3> items;
    for (double v : values)
        items.push_back(number(v));
    return array(std::move(items));
}
s2::Kv3 transform(const BoneTransform& t) {
    return floats({t.position[0], t.position[1], t.position[2], t.scale, t.rotation.x,
                   t.rotation.y, t.rotation.z, t.rotation.w});
}
s2::Kv3 range(float start, float length) {
    return object({{"m_flRangeStart", number(start)}, {"m_flRangeLength", number(length)}});
}

// Logical clip: per track, a value per frame (equal frames make it static).
struct Synth {
    std::uint32_t frames = 0;
    float duration = 0.0f;
    bool additive = false;
    std::vector<std::vector<BoneTransform>> tracks;  // [track][frame]
    std::vector<BoneTransform> root_motion;          // per frame (may be empty)
};

bool same_rotation(const std::vector<BoneTransform>& f) {
    for (const auto& t : f)
        if (angle(t.rotation, f[0].rotation) > 1e-7)
            return false;
    return true;
}

// Encodes `synth` the way the clip compiler does and returns the KV3 document.
s2::Kv3Doc encode(const Synth& synth) {
    s2::Kv3Doc doc;
    std::vector<s2::Kv3> settings;
    struct Layout {
        bool rs, ts, ss;
        float start[3], length[3], sstart, slength;
        std::uint32_t offset;
    };
    std::vector<Layout> layouts;
    std::uint32_t stride = 0;
    for (const auto& frames : synth.tracks) {
        Layout l{};
        l.rs = same_rotation(frames);
        l.ts = true;
        l.ss = true;
        for (int a = 0; a < 3; ++a) {
            float lo = frames[0].position[a], hi = lo;
            for (const auto& t : frames) {
                lo = std::min(lo, t.position[a]);
                hi = std::max(hi, t.position[a]);
            }
            l.ts &= hi == lo;
            l.start[a] = lo;
            l.length[a] = hi > lo ? hi - lo : 0.1f;
        }
        float slo = frames[0].scale, shi = slo;
        for (const auto& t : frames) {
            slo = std::min(slo, t.scale);
            shi = std::max(shi, t.scale);
        }
        l.ss = shi == slo;
        l.sstart = slo;
        l.slength = shi > slo ? shi - slo : 0.1f;
        const std::uint32_t words = (l.rs ? 0 : 3) + (l.ts ? 0 : 3) + (l.ss ? 0 : 1);
        l.offset = words ? stride : 0;
        stride += words;
        layouts.push_back(l);
    }
    std::vector<std::uint16_t> data;
    std::vector<s2::Kv3> offsets;
    for (std::uint32_t f = 0; f < synth.frames; ++f) {
        offsets.push_back(integer(std::int64_t(data.size())));
        for (std::size_t t = 0; t < synth.tracks.size(); ++t) {
            const auto& l = layouts[t];
            const auto& v = synth.tracks[t][f];
            if (!l.rs) {
                std::uint16_t q[3];
                vc::encode_quat48(v.rotation, q);
                data.insert(data.end(), q, q + 3);
            }
            if (!l.ts)
                for (int a = 0; a < 3; ++a)
                    data.push_back(vc::encode_float(v.position[a], {l.start[a], l.length[a]}));
            if (!l.ss)
                data.push_back(vc::encode_float(v.scale, {l.sstart, l.slength}));
        }
    }
    for (std::size_t t = 0; t < synth.tracks.size(); ++t) {
        const auto& l = layouts[t];
        const Quat c = synth.tracks[t][0].rotation;
        settings.push_back(object({
            {"m_translationRangeX", range(l.start[0], l.length[0])},
            {"m_translationRangeY", range(l.start[1], l.length[1])},
            {"m_translationRangeZ", range(l.start[2], l.length[2])},
            {"m_scaleRange", range(l.sstart, l.slength)},
            // Like the compiler: a fully static track points past the frame.
            {"m_nTrackReadOffset", integer(l.rs && l.ts && l.ss ? stride : l.offset)},
            {"m_constantRotation", floats({c.x, c.y, c.z, c.w})},
            {"m_bIsRotationStatic", boolean(l.rs)},
            {"m_bIsTranslationStatic", boolean(l.ts)},
            {"m_bIsScaleStatic", boolean(l.ss)},
        }));
    }
    doc.blobs_storage.resize(data.size() * 2);
    if (!data.empty())
        std::memcpy(doc.blobs_storage.data(), data.data(), data.size() * 2);
    s2::Kv3 blob;
    blob.type = s2::Kv3::Type::Blob;
    blob.blob_offset = 0;
    blob.blob_length = std::uint32_t(doc.blobs_storage.size());
    std::vector<s2::Kv3> motion;
    for (const auto& t : synth.root_motion)
        motion.push_back(transform(t));
    const BoneTransform total = synth.root_motion.empty() ? BoneTransform{} : synth.root_motion.back();
    doc.root = object({
        {"m_skeleton", text("models/test/test.vnmskel")},
        {"m_nNumFrames", integer(synth.frames)},
        {"m_flDuration", number(synth.duration)},
        {"m_compressedPoseData", blob},
        {"m_trackCompressionSettings", array(settings)},
        {"m_compressedPoseOffsets", array(offsets)},
        {"m_secondaryAnimations", array({})},
        {"m_floatChannelData", array({})},
        {"m_rootMotion", object({{"m_transforms", array(motion)},
                                 {"m_nNumFrames", integer(synth.frames)},
                                 {"m_flAverageLinearVelocity", number(10.0)},
                                 {"m_flAverageAngularVelocityRadians", number(0.0)},
                                 {"m_totalDelta", transform(total)}})},
        {"m_bIsAdditive", boolean(synth.additive)},
        {"m_modelSpaceSamplingChain", array({})},
        {"m_modelSpaceBoneSamplingIndices", array({})},
        {"m_events", array({})},
    });
    return doc;
}

BoneTransform make(float x, float y, float z, Quat q = {}, float scale = 1.0f) {
    BoneTransform t;
    t.position[0] = x;
    t.position[1] = y;
    t.position[2] = z;
    t.rotation = q;
    t.scale = scale;
    return t;
}

// root_motion -> pelvis -> spine -> arm_L, plus a static prop on the root.
std::shared_ptr<rig::Skeleton> test_skeleton() {
    auto s = std::make_shared<rig::Skeleton>();
    s->names = {"root_motion", "pelvis", "spine_0", "arm_upper_L", "prop"};
    s->parents = {-1, 0, 1, 2, 0};
    s->bind_local = {make(0, 0, 0), make(0, 0, 40), make(10, 0, 0), make(8, 2, 0),
                     make(5, 5, 5)};
    return s;
}

// Three frames, one second: the pelvis bobs and turns, the spine bends.
Synth test_synth() {
    Synth s;
    s.frames = 3;
    s.duration = 1.0f;
    const Quat spine[3]{axis_angle(0, 0, 1, 0.0f), axis_angle(0, 0, 1, 0.4f),
                        axis_angle(0, 0, 1, 0.8f)};
    s.tracks.resize(5);
    for (std::uint32_t f = 0; f < 3; ++f) {
        s.tracks[0].push_back(make(0, 0, 0));
        s.tracks[1].push_back(make(1.0f * f, 0.5f, 40.0f + 2.0f * f, axis_angle(1, 0, 0, 0.1f * f)));
        s.tracks[2].push_back(make(10, 0, 0, spine[f]));
        s.tracks[3].push_back(make(8, 2, 0, axis_angle(0, 1, 0, -0.3f), 1.0f + 0.25f * f));
        s.tracks[4].push_back(make(5, 5, 5));
        s.root_motion.push_back(make(30.0f * f, 0, 4.0f * f, axis_angle(0, 0, 1, 0.25f * f)));
    }
    return s;
}

std::shared_ptr<vc::DecodedClip> decode(const Synth& synth,
                                        std::shared_ptr<rig::Skeleton> skeleton = test_skeleton()) {
    auto clip = std::make_shared<vc::DecodedClip>();
    std::string error;
    const bool parsed = vc::parse_clip_document(encode(synth), *clip, &error);
    require(parsed, "parse: " + error);
    const bool bound = vc::bind_skeleton(*clip, skeleton, &error);
    require(bound, "bind: " + error);
    return clip;
}

// ----- synthetic tests -------------------------------------------------------------------

void quantization() {
    // Abrams' hideout idle, pelvis, frame 0: the words in pak01 and the
    // rotation that clip's first frame gives the pelvis.
    const Quat pelvis = vc::decode_quat48(0x61F5, 0xE5A1, 0x0B71);
    require(angle(pelvis, unit({-0.37521f, -0.59088f, -0.41578f, 0.58069f})) < 1e-4,
            "48-bit quaternion layout");
    require(near(vc::decode_float(0xC87C, {-0.974053f, 0.048316f}), -0.936, 5e-4),
            "16-bit translation");
    std::mt19937 rng(7);
    std::uniform_real_distribution<float> u(-1.0f, 1.0f);
    int seen[4]{};
    for (int i = 0; i < 4000; ++i) {
        const Quat q = unit({u(rng), u(rng), u(rng), u(rng)});
        std::uint16_t w[3];
        vc::encode_quat48(q, w);
        ++seen[((w[0] >> 15) << 1) | (w[1] >> 15)];
        require(angle(vc::decode_quat48(w[0], w[1], w[2]), q) < 2e-4, "quaternion round trip");
    }
    for (int i = 0; i < 4; ++i)
        require(seen[i] > 500, "every dropped component index occurs");
    // Axis-aligned extremes.
    for (const Quat q : {Quat{1, 0, 0, 0}, Quat{0, -1, 0, 0}, Quat{0, 0, 1, 0}, Quat{0, 0, 0, 1},
                         Quat{0.5f, 0.5f, 0.5f, 0.5f}}) {
        std::uint16_t w[3];
        vc::encode_quat48(q, w);
        require(angle(vc::decode_quat48(w[0], w[1], w[2]), q) < 2e-4, "axis quaternion");
    }
    const vc::QuantRange r{-3.0f, 9.0f};
    for (float v : {-3.0f, 0.0f, 1.234f, 6.0f})
        require(near(vc::decode_float(vc::encode_float(v, r), r), v, 9.0 / 65535 + 1e-6),
                "float round trip");
    require(vc::encode_float(100.0f, r) == 65535 && vc::encode_float(-100.0f, r) == 0,
            "float clamps to the range");
    require(vc::encode_float(std::nanf(""), r) == 0, "NaN encodes to the range start");
}

void parsing() {
    const auto clip = decode(test_synth());
    require(clip->frame_count == 3 && near(clip->duration, 1.0, 1e-6), "frames and duration");
    require(clip->tracks.size() == 5 && clip->valid(), "tracks");
    require(clip->tracks[0].words() == 0 && clip->tracks[4].words() == 0, "static tracks read nothing");
    require(clip->tracks[1].words() == 6 && clip->tracks[2].words() == 3 &&
                clip->tracks[3].words() == 1,
            "animated words");
    require(clip->root_motion.size() == 3, "root motion per frame");
    require(near(clip->average_speed, 10.0, 1e-6), "root speed");
    require(clip->find_track(rig::bone_key("PELVIS")) == 1, "lookup ignores case");
    require(clip->find_track(rig::bone_key("tail")) == -1, "unknown bone");
    const Synth synth = test_synth();
    for (std::uint32_t f = 0; f < 3; ++f)
        for (std::uint32_t t = 0; t < 5; ++t) {
            const auto got = clip->frame_track(f, t);
            const auto& want = synth.tracks[t][f];
            require(angle(got.rotation, want.rotation) < 2e-4, "decoded rotation");
            require(distance(got.position, want.position) < 1e-3, "decoded translation");
            require(near(got.scale, want.scale, 1e-4), "decoded scale");
        }
    require(!clip->seamless, "a turning clip is not seamless");
    Synth still = test_synth();
    still.tracks[2][2] = still.tracks[2][0];
    still.tracks[1][2] = still.tracks[1][0];
    still.tracks[3][2] = still.tracks[3][0];
    require(decode(still)->seamless, "first frame repeated: seamless");
}

void root_motion_flags() {
    // A travelling clip: root motion and its total delta.
    const auto travel = decode(test_synth());
    require(travel->has_root_motion, "a travelling clip has root motion");
    require(near(travel->root_total.position[0], 60.0, 1e-3), "total delta read");
    // No m_totalDelta: the last root transform is the clip's travel.
    s2::Kv3Doc doc = encode(test_synth());
    for (auto& [key, value] : doc.root.obj)
        if (key == "m_rootMotion") {
            auto& members = value.obj;
            for (std::size_t i = 0; i < members.size(); ++i)
                if (members[i].first == "m_totalDelta") {
                    members.erase(members.begin() + std::ptrdiff_t(i));
                    break;
                }
        }
    vc::DecodedClip missing;
    std::string error;
    require(vc::parse_clip_document(doc, missing, &error), "clip without m_totalDelta parses");
    require(near(missing.root_total.position[0], 60.0, 1e-3) &&
                near(missing.root_total.position[2], 8.0, 1e-3),
            "missing m_totalDelta falls back to the last root transform");
    require(missing.has_root_motion, "missing total delta keeps root motion");
    // An in-place clip: a still root and no average speed.
    Synth still = test_synth();
    for (auto& t : still.root_motion)
        t = make(0, 0, 0);
    s2::Kv3Doc in_place = encode(still);
    for (auto& [key, value] : in_place.root.obj)
        if (key == "m_rootMotion")
            for (auto& [name, item] : value.obj)
                if (name == "m_flAverageLinearVelocity")
                    item.d = 0.0;
    vc::DecodedClip planted;
    require(vc::parse_clip_document(in_place, planted, &error), "in-place clip parses");
    require(!planted.has_root_motion, "an in-place clip has no root motion");
    // Vertical bob alone is not travel; average speed alone is.
    Synth bob = still;
    for (std::uint32_t f = 0; f < bob.frames; ++f)
        bob.root_motion[f] = make(0, 0, 5.0f * f);
    s2::Kv3Doc bob_doc = encode(bob);
    vc::DecodedClip bobbing;
    require(vc::parse_clip_document(bob_doc, bobbing, &error), "bobbing clip parses");
    require(bobbing.has_root_motion, "average speed above 1 u/s counts as root motion");
}

void interpolation_and_loops() {
    const auto clip = decode(test_synth());
    const auto skeleton = clip->skeleton;
    std::vector<BoneTransform> out(skeleton->size());
    // Halfway between frames 0 and 1 (t = 0.25 s): slerp and lerp.
    require(vc::sample_clip(*clip, *skeleton, 0.25, false, true, out.data(), out.size()),
            "sample");
    require(angle(out[2].rotation, axis_angle(0, 0, 1, 0.2f)) < 3e-4, "slerp halfway");
    require(near(out[3].scale, 1.125, 1e-3), "scale lerp");
    // In place: pelvis keeps its sway and bob; root motion keeps height and turn only.
    const BoneTransform motion = clip->root_motion_at(0.25);
    require(near(motion.position[0], 15.0, 1e-3), "root motion lerp");
    require(near(out[0].position[0], 0.0, 1e-4) && near(out[0].position[2], 2.0, 1e-3),
            "in place drops XY travel, keeps Z");
    require(angle(out[0].rotation, axis_angle(0, 0, 1, 0.125f)) < 3e-4, "in place keeps turning");
    require(near(out[1].position[0], 0.5, 1e-3) && near(out[1].position[2], 41.0, 1e-3),
            "pelvis keeps its own sway and bob");
    // Travelling: root motion applies, and accumulates over whole loops.
    std::vector<BoneTransform> travel(skeleton->size());
    vc::sample_clip(*clip, *skeleton, 0.25, true, false, travel);
    require(near(travel[0].position[0], 15.0, 1e-3), "root motion applied");
    vc::sample_clip(*clip, *skeleton, 2.25, true, false, travel);
    const auto two_loops = rig::concat(rig::concat(clip->root_total, clip->root_total), motion);
    require(distance(travel[0].position, two_loops.position) < 1e-2 &&
                angle(travel[0].rotation, two_loops.rotation) < 1e-3,
            "root motion accumulates over loops");
    // Loop wrap and clamp.
    require(near(vc::clip_time(*clip, 1.25, true), 0.25, 1e-9), "wrap");
    require(near(vc::clip_time(*clip, -0.25, true), 0.75, 1e-9), "negative wrap");
    require(near(vc::clip_time(*clip, 7.0, false), 1.0, 1e-9), "clamp at the end");
    require(near(vc::clip_time(*clip, -1.0, false), 0.0, 1e-9), "clamp at the start");
    std::vector<BoneTransform> a(skeleton->size()), b(skeleton->size());
    vc::sample_clip(*clip, *skeleton, 0.4, true, true, a);
    vc::sample_clip(*clip, *skeleton, 3.4, true, true, b);
    for (std::size_t i = 0; i < a.size(); ++i)
        require(angle(a[i].rotation, b[i].rotation) < 1e-5 &&
                    distance(a[i].position, b[i].position) < 1e-4,
                "looping in place repeats exactly");
    vc::sample_clip(*clip, *skeleton, 50.0, false, true, a);
    require(angle(a[2].rotation, axis_angle(0, 0, 1, 0.8f)) < 3e-4, "clamped to the last frame");
    // A one-frame pose ignores time.
    Synth pose = test_synth();
    pose.frames = 1;
    pose.duration = 0.0f;
    for (auto& track : pose.tracks)
        track.resize(1);
    pose.root_motion.resize(1);
    const auto single = decode(pose);
    vc::sample_clip(*single, *skeleton, 123.0, true, true, a);
    require(angle(a[2].rotation, Quat{}) < 1e-4, "single frame");
    // The session clock seam.
    vc::ClipBinding binding;
    require(vc::make_binding(*clip, *skeleton, binding) && binding.same_skeleton &&
                binding.matched == 5,
            "binding to its own skeleton");
    vc::SessionClock clock{1.25, true, true};
    vc::sample_clip(*clip, binding, *skeleton, clock, true, b.data(), b.size());
    vc::sample_clip(*clip, *skeleton, 0.25, false, true, a);
    for (std::size_t i = 0; i < a.size(); ++i)
        require(angle(a[i].rotation, b[i].rotation) < 1e-5, "clock samples like a time");
}

void additive() {
    Synth delta = test_synth();
    delta.additive = true;
    for (auto& frames : delta.tracks)
        for (auto& t : frames)
            t = make(0, 0, 1, axis_angle(0, 1, 0, 0.2f), 0.0f);
    const auto clip = decode(delta);
    std::vector<BoneTransform> out;
    vc::sample_clip(*clip, *clip->skeleton, 0.0, true, true, out);
    const BoneTransform& bind = clip->skeleton->bind_local[3];
    const Quat want = rig::quat_multiply(bind.rotation, axis_angle(0, 1, 0, 0.2f));
    require(angle(out[3].rotation, want) < 3e-4, "additive rotation composes on the base");
    require(near(out[3].position[2], bind.position[2] + 1.0, 1e-3), "additive translation adds");
    require(near(out[3].scale, 1.0, 1e-4), "zero scale delta keeps the base scale");
}

void naming() {
    require(vc::display_name("ability_charge_start") == "Ability Charge Start", "display name");
    require(vc::display_name("item_crouch_run_nw") == "Item Crouch Run NW", "compass headings");
    require(vc::display_name("ui_hero_select") == "UI Hero Select", "UI");
    require(vc::display_name("__mantle_32_") == "Mantle 32", "separators");
    using C = vc::Category;
    const std::pair<const char*, C> cases[]{
        {"hideout_stand_idle", C::HideoutUi}, {"ui_shop_idle", C::HideoutUi},
        {"respawn_countdown_idle", C::HideoutUi}, {"melee_quick_1", C::Melee},
        {"parry_success", C::Melee}, {"ability_charge_start", C::Ability},
        {"cast_channeling_loop", C::Ability}, {"shoot_idle", C::Combat},
        {"reload_idle_round", C::Combat}, {"aim_weapon_idle", C::Combat},
        {"flinch_back", C::Combat}, {"out_of_combat_run_n", C::Move},
        {"jump_ground", C::Move}, {"mantle_64", C::Move}, {"turn_left", C::Move},
        {"weapon_stand_idle", C::Idle}, {"item_crouch_idle", C::Idle},
        {"sleep_idle", C::Idle}, {"pigeon_transform", C::Other}};
    for (const auto& [stem, category] : cases)
        require(vc::classify_category(stem) == category, std::string("category of ") + stem);
    require(std::string(vc::category_label(C::HideoutUi)) == "Hideout / UI", "category label");
    // FNV-1a 32: stable ids across runs and builds.
    require(vc::clip_id("") == 2166136261u && vc::clip_id("a") == 0xE40C292Cu, "FNV-1a");
    require(vc::clip_id("Models/X.vnmclip_c") == vc::clip_id("models/x.vnmclip_c"),
            "ids ignore case");
    require(vc::loops_by_name("weapon_stand_idle") && vc::loops_by_name("out_of_combat_run_n") &&
                !vc::loops_by_name("run_to_stop_stand") && !vc::loops_by_name("slide_start") &&
                !vc::loops_by_name("melee_quick_1"),
            "looping by name");
    require(vc::clip_stem("a/b/foo.vnmclip+non_additive.vnmclip_c") == "foo", "stem");
}

void folding() {
    const std::string dir = "models/heroes_wip/abrams/clips/";
    const auto entry = [&](const std::string& name, bool additive) {
        vc::ClipEntry e;
        e.path = dir + name;
        e.frames = 10;
        e.duration = 0.3f;
        e.additive = additive;
        return e;
    };
    std::vector<vc::ClipEntry> raw{
        entry("aim_weapon_idle.vnmclip_c", true),
        entry("aim_weapon_idle.vnmclip+non_additive.vnmclip_c", false),
        entry("shoot_idle.vnmclip_c", true),  // additive without a variant
        entry("weapon_stand_idle.vnmclip_c", false),
        entry("weapon_stand_idle.vnmclip+non_additive.vnmclip_c", false),  // base not additive
        entry("orphan.vnmclip+non_additive.vnmclip_c", false)};
    require(vc::is_non_additive_variant(raw[1].path) && !vc::is_non_additive_variant(raw[0].path),
            "variant detection");
    require(vc::base_clip_path(raw[1].path) == raw[0].path, "variant base path");
    const auto out = vc::fold_non_additive(raw);
    require(out.size() == 4, "variants with a base are hidden");
    std::map<std::string, const vc::ClipEntry*> by;
    for (const auto& e : out)
        by[e.stem] = &e;
    require(by["aim_weapon_idle"]->play_path == raw[1].path &&
                by["aim_weapon_idle"]->has_non_additive,
            "an additive clip plays its variant");
    require(by["shoot_idle"]->play_path == raw[2].path && !by["shoot_idle"]->has_non_additive,
            "an additive clip without a variant plays itself");
    require(by["weapon_stand_idle"]->play_path == raw[3].path &&
                by["weapon_stand_idle"]->has_non_additive,
            "a full clip keeps itself");
    require(by.count("orphan") && by["orphan"]->play_path == raw[5].path, "orphans stay");
    require(by["aim_weapon_idle"]->name == "Aim Weapon Idle" &&
                by["aim_weapon_idle"]->id == vc::clip_id(raw[0].path) &&
                by["aim_weapon_idle"]->category == vc::Category::Combat &&
                by["aim_weapon_idle"]->looping,
            "entry fields");
    for (std::size_t i = 1; i < out.size(); ++i)
        require(out[i - 1].category < out[i].category ||
                    (out[i - 1].category == out[i].category && out[i - 1].name <= out[i].name),
                "sorted by category then name");
}

void retargeting() {
    const auto clip = decode(test_synth());
    // Another character: different order and case, a missing bone, an extra
    // bone, a pelvis-rooted hierarchy and longer proportions.
    rig::Skeleton other;
    other.names = {"Pelvis", "tail", "SPINE_0", "root_motion"};
    other.parents = {-1, 0, 0, -1};
    other.bind_local = {make(0, 0, 60), make(-3, 0, 0, axis_angle(0, 1, 0, 1.0f)),
                        make(15, 0, 0), make(0, 0, 0)};
    vc::ClipBinding binding;
    require(vc::make_binding(*clip, other, binding), "binding");
    require(binding.matched == 3 && !binding.same_skeleton, "matched by name, other proportions");
    require(binding.track[0] == 1 && binding.track[1] == -1 && binding.track[2] == 2 &&
                binding.track[3] == 0,
            "bone -> track");
    std::vector<BoneTransform> out(other.size());
    require(vc::sample_clip(*clip, binding, other, 0.5, true, true, out.data(), out.size()),
            "retarget sample");
    require(distance(out[1].position, other.bind_local[1].position) < 1e-6 &&
                angle(out[1].rotation, other.bind_local[1].rotation) < 1e-6,
            "unmatched bones keep the base");
    require(angle(out[2].rotation, axis_angle(0, 0, 1, 0.4f)) < 3e-4, "rotations come from the clip");
    require(distance(out[2].position, other.bind_local[2].position) < 1e-6,
            "deeper bones keep the target's offsets");
    // The pelvis (a root here) keeps the clip's offset scaled by 60 / 40, under
    // the root motion's height (in place).
    require(near(out[0].position[2], 4.0 + 42.0 * 1.5, 1e-2), "root child offsets scale");
    // The unbound sampler agrees with the binding.
    std::vector<BoneTransform> loose(other.size());
    vc::sample_clip(*clip, other, 0.5, true, true, loose);
    for (std::size_t i = 0; i < out.size(); ++i)
        require(distance(out[i].position, loose[i].position) < 1e-5 &&
                    angle(out[i].rotation, loose[i].rotation) < 1e-6,
                "bound and unbound sampling agree");
    // A skeleton with nothing in common.
    rig::Skeleton none;
    none.names = {"wing"};
    none.parents = {-1};
    none.bind_local = {make(1, 2, 3)};
    require(!vc::make_binding(*clip, none, binding), "no shared bones");
    require(vc::sample_clip(*clip, none, 0.1, true, true, out) &&
                distance(out[0].position, none.bind_local[0].position) < 1e-6,
            "nothing matched keeps the base");

    // Deadlock model skeletons store `root_motion` rotated 120 deg about (1,1,1)
    // ({0.5, 0.5, 0.5, 0.5}) while `.vnmskel` stores identity. Retargeting onto
    // a model skeleton with undriven `$cloth` roots must NOT swing those
    // `$cloth` roots 120 deg off the body.
    {
        Synth rest_synth = test_synth();
        const auto src = test_skeleton();
        for (std::size_t t = 0; t < rest_synth.tracks.size(); ++t)
            for (auto& v : rest_synth.tracks[t])
                v = src->bind_local[t];
        for (auto& m : rest_synth.root_motion)
            m = make(0, 0, 0);
        const auto rest_clip = decode(rest_synth);

        rig::Skeleton model_tgt;
        model_tgt.names = {"root_motion", "pelvis", "spine_0", "$cloth_coat_0"};
        model_tgt.parents = {-1, 0, 1, -1};
        const Quat turn120{0.5f, 0.5f, 0.5f, 0.5f};
        model_tgt.bind_local = {make(0, 0, 0, turn120), make(0, 0, 50), make(15, 0, 0),
                                make(10, -5, 30)};
        vc::ClipBinding mb;
        require(vc::make_binding(*rest_clip, model_tgt, mb) && !mb.same_skeleton,
                "model target retarget binding");
        std::vector<BoneTransform> mout(model_tgt.size());
        require(vc::sample_clip(*rest_clip, mb, model_tgt, 0.0, true, true, mout.data(), mout.size()),
                "retarget sample on model skeleton with turned root_motion");
        require(distance(mout[3].position, model_tgt.bind_local[3].position) < 1e-4 &&
                    angle(mout[3].rotation, model_tgt.bind_local[3].rotation) < 1e-4,
                "undriven $cloth root stays on body when root_motion has 120 deg model bind");
    }
}

void corrupt() {
    const auto reject = [](s2::Kv3Doc doc, const char* what) {
        vc::DecodedClip clip;
        std::string error;
        require(!vc::parse_clip_document(doc, clip, &error) && !error.empty(),
                std::string("rejects ") + what);
    };
    const auto mutate = [](auto&& edit) {
        s2::Kv3Doc doc = encode(test_synth());
        edit(doc);
        return doc;
    };
    const auto member = [](s2::Kv3& object, const char* key) -> s2::Kv3& {
        for (auto& [k, v] : object.obj)
            if (k == key)
                return v;
        throw std::runtime_error(std::string("no member ") + key);
    };
    reject(mutate([&](s2::Kv3Doc& d) { member(d.root, "m_nNumFrames") = integer(0); }),
           "zero frames");
    reject(mutate([&](s2::Kv3Doc& d) { member(d.root, "m_nNumFrames") = integer(4); }),
           "frame count mismatch");
    reject(mutate([&](s2::Kv3Doc& d) { member(d.root, "m_flDuration") = number(NAN); }),
           "NaN duration");
    reject(mutate([&](s2::Kv3Doc& d) {
               auto& track = member(d.root, "m_trackCompressionSettings").arr[1];
               member(member(track, "m_translationRangeX"), "m_flRangeLength") =
                   number(INFINITY);
           }),
           "infinite range");
    reject(mutate([&](s2::Kv3Doc& d) {
               member(d.root, "m_compressedPoseOffsets").arr[2] = integer(1 << 20);
           }),
           "frame offset past the data");
    reject(mutate([&](s2::Kv3Doc& d) { d.blobs_storage.resize(5); }), "truncated pose data");
    reject(mutate([&](s2::Kv3Doc& d) {
               auto& track = member(d.root, "m_trackCompressionSettings").arr[0];
               member(track, "m_constantRotation") = floats({0, 0, 0, 0});
           }),
           "degenerate constant rotation");
    reject(mutate([&](s2::Kv3Doc& d) {
               member(member(d.root, "m_rootMotion"), "m_transforms").arr.pop_back();
           }),
           "root motion length");
    reject(mutate([&](s2::Kv3Doc& d) {
               member(member(d.root, "m_rootMotion"), "m_transforms").arr[1] =
                   floats({0, 0, NAN, 1, 0, 0, 0, 1});
           }),
           "NaN root motion");
    reject(mutate([&](s2::Kv3Doc& d) { member(d.root, "m_trackCompressionSettings") = array({}); }),
           "no tracks");
    reject(s2::Kv3Doc{}, "an empty document");
    // A NaN that only appears once decoded: a range start of NaN on an animated track.
    reject(mutate([&](s2::Kv3Doc& d) {
               auto& track = member(d.root, "m_trackCompressionSettings").arr[1];
               member(member(track, "m_translationRangeZ"), "m_flRangeStart") = number(NAN);
           }),
           "NaN range start");
    // Skeleton mismatch.
    vc::DecodedClip clip;
    std::string error;
    require(vc::parse_clip_document(encode(test_synth()), clip, &error), "parses");
    auto short_skeleton = test_skeleton();
    short_skeleton->names.pop_back();
    short_skeleton->parents.pop_back();
    short_skeleton->bind_local.pop_back();
    require(!vc::bind_skeleton(clip, short_skeleton, &error), "skeleton size mismatch");
    require(!clip.valid(), "unbound clip is not valid");
    std::vector<BoneTransform> out(8);
    require(!vc::sample_clip(clip, *test_skeleton(), 0.0, true, true, out.data(), out.size()),
            "an unbound clip does not sample");
    // Raw bytes: garbage and truncations never crash.
    std::mt19937 rng(11);
    for (int round = 0; round < 300; ++round) {
        std::vector<std::uint8_t> bytes(std::size_t(rng() % 512));
        for (auto& b : bytes)
            b = std::uint8_t(rng());
        if (bytes.size() > 8 && round % 2) {  // plausible header
            const std::uint32_t size = std::uint32_t(bytes.size());
            std::memcpy(bytes.data(), &size, 4);
            bytes[4] = 12;
            bytes[5] = 0;
        }
        vc::DecodedClip junk;
        require(!vc::parse_clip(bytes.data(), bytes.size(), junk, nullptr), "garbage rejected");
        std::string id;
        rig::Skeleton sk;
        require(!vc::parse_skeleton(bytes.data(), bytes.size(), id, sk, nullptr),
                "garbage skeleton rejected");
    }
    // Sampling guards.
    const auto good = decode(test_synth());
    require(!vc::sample_clip(*good, *good->skeleton, NAN, true, true, out.data(), out.size()),
            "NaN time");
    require(!vc::sample_clip(*good, *good->skeleton, 0.0, true, true, out.data(), 2),
            "short output");
}

void lru() {
    std::atomic<int> loads{0};
    const auto loader = [&](const std::string& path, std::string* error) {
        ++loads;
        if (path == "missing") {
            if (error)
                *error = "missing";
            return std::shared_ptr<const vc::DecodedClip>();
        }
        auto clip = std::make_shared<vc::DecodedClip>();
        clip->path = path;
        return std::shared_ptr<const vc::DecodedClip>(clip);
    };
    vc::ClipCache cache(loader, 3);
    const auto a = cache.get("a");
    cache.get("b");
    cache.get("c");
    require(cache.size() == 3 && loads == 3 && cache.misses() == 3, "three misses");
    require(cache.get("a") == a && cache.hits() == 1, "hit returns the same clip");
    cache.get("d");  // evicts b, the least recently used
    require(cache.evictions() == 1 && !cache.peek("b") && cache.peek("a") && cache.peek("c") &&
                cache.peek("d"),
            "least recently used evicted");
    require(a->path == "a", "an evicted clip stays alive for its holders");
    std::string error;
    require(!cache.get("missing", &error) && error == "missing" && cache.size() == 3,
            "failed loads are not cached");
    cache.clear();
    require(cache.size() == 0 && !cache.peek("a"), "clear");
    // Default capacity is 32.
    vc::ClipCache big(loader);
    for (int i = 0; i < 40; ++i)
        big.get("clip" + std::to_string(i));
    require(big.capacity() == 32 && big.size() == 32 && big.evictions() == 8, "32-clip cache");
    // Concurrent readers.
    vc::ClipCache shared(loader, 4);
    std::vector<std::thread> threads;
    std::atomic<int> nulls{0};
    for (int t = 0; t < 6; ++t)
        threads.emplace_back([&, t] {
            for (int i = 0; i < 500; ++i)
                if (!shared.get("k" + std::to_string((i * 7 + t) % 9)))
                    ++nulls;
        });
    for (auto& thread : threads)
        thread.join();
    require(nulls == 0 && shared.size() <= 4 && shared.hits() + shared.misses() == 3000,
            "thread-safe cache");
}

void index_cache() {
    const auto dir = std::filesystem::temp_directory_path() / "dolly_vnmclip_test_cache";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    vc::ClipIndex index;
    index.owner = "models/heroes_wip/abrams/abrams.vmdl";
    index.dirs = {"models/heroes_wip/abrams/clips"};
    index.skeleton_id = "models/heroes_wip/abrams/abrams.vnmskel";
    index.files = 3;
    index.content_hash = 0x1234;
    vc::ClipEntry e;
    e.path = "models/heroes_wip/abrams/clips/aim_weapon_idle.vnmclip_c";
    e.play_path = "models/heroes_wip/abrams/clips/aim_weapon_idle.vnmclip+non_additive.vnmclip_c";
    e.frames = 51;
    e.duration = 1.666675f;
    e.additive = true;
    e.has_non_additive = true;
    index.clips.push_back(e);
    const auto file = dir / "x.dclipidx";
    require(vc::save_index_cache(file, index), "save index cache");
    vc::ClipIndex loaded;
    require(vc::load_index_cache(file, 0x1234, loaded), "load index cache");
    require(loaded.from_cache && loaded.clips.size() == 1 && loaded.owner == index.owner &&
                loaded.dirs == index.dirs && loaded.files == 3,
            "index cache round trip");
    const auto& c = loaded.clips[0];
    require(c.play_path == e.play_path && c.frames == 51 && c.additive && c.has_non_additive &&
                c.name == "Aim Weapon Idle" && c.id == vc::clip_id(e.path),
            "cached entry");
    require(!vc::load_index_cache(file, 0x9999, loaded), "stale content is rejected");
    {
        std::fstream f(file, std::ios::in | std::ios::out | std::ios::binary);
        f.seekp(-3, std::ios::end);
        f.put('\x7f');
    }
    vc::ClipIndex broken;
    vc::load_index_cache(file, 0x1234, broken);  // must not crash
    std::filesystem::resize_file(file, 20, ec);
    require(!vc::load_index_cache(file, 0x1234, broken), "truncated cache rejected");
    std::filesystem::remove_all(dir, ec);
}

void zero_alloc() {
    const auto clip = decode(test_synth());
    rig::Skeleton other;
    other.names = {"pelvis", "spine_0", "root_motion", "arm_upper_L"};
    other.parents = {-1, 0, -1, 1};
    other.bind_local = {make(0, 0, 50), make(12, 0, 0), make(0, 0, 0), make(9, 1, 0)};
    vc::ClipBinding binding;
    vc::make_binding(*clip, other, binding);
    std::vector<BoneTransform> out(8);
    vc::SessionClock clock{0.0, true, true};
    g_allocs = 0;
    g_count_allocs = true;
    bool ok = true;
    for (int i = 0; i < 1000; ++i) {
        ok &= vc::sample_clip(*clip, binding, other, i * 0.013, true, i % 2 == 0, out.data(),
                              out.size());
        ok &= vc::sample_clip(*clip, *clip->skeleton, i * 0.013, i % 3 != 0, true, out.data(),
                              out.size());
        ok &= vc::sample_clip(*clip, other, -i * 0.021, true, false, out);
        clock.time_s = i * 0.031;
        ok &= vc::sample_clip(*clip, binding, other, clock, true, out.data(), out.size());
    }
    g_count_allocs = false;
    require(ok, "samples");
    require(g_allocs == 0, "sampling allocates nothing (" + std::to_string(g_allocs.load()) + ")");
}

// ----- installed game ---------------------------------------------------------------------

std::filesystem::path game_pak() {
#ifdef _WIN32
    wchar_t* env = nullptr;
    std::size_t length = 0;
    if (_wdupenv_s(&env, &length, L"DOLLY_DEADLOCK_PAK") == 0 && env) {
        const std::filesystem::path path(env);
        std::free(env);
        if (!path.empty())
            return path;
    }
#else
    if (const char* env = std::getenv("DOLLY_DEADLOCK_PAK"))
        return env;
#endif
    return R"(B:\SteamLibrary\steamapps\common\Deadlock\game\citadel\pak01_dir.vpk)";
}

int game_build(const std::filesystem::path& pak) {
    std::ifstream inf(pak.parent_path() / "steam.inf");
    std::string line;
    while (std::getline(inf, line))
        if (line.rfind("ClientVersion=", 0) == 0)
            return std::atoi(line.c_str() + 14);
    return 0;
}

struct Accuracy {
    int bones = 0, root_convention = 0;
    double rotation = 0, translation = 0;
    std::string worst;  // bone with the largest error
    // Helpers whose preset frame hangs off a differently turned legacy root,
    // compared after both roots (looser: the legacy capture rounds them).
    int rerooted = 0;
    double rerooted_rotation = 0, rerooted_translation = 0;
};

// Frame 0 of `clip` against a bundled idle preset. A preset bone hanging off a
// root whose preset frame differs from the clip's (Lash's legacy root is
// turned 120 degrees about (1,1,1)) is compared after both roots.
Accuracy first_frame(const vc::DecodedClip& clip, const rig::PresetEntry& preset) {
    Accuracy acc;
    const auto* bones = rig::preset_bones(preset);
    const auto preset_of = [&](std::uint32_t key) -> const rig::PresetBone* {
        for (std::uint32_t i = 0; i < preset.count; ++i)
            if (bones[i].key == key)
                return &bones[i];
        return nullptr;
    };
    const auto as_transform = [](const rig::PresetBone& b) {
        return make(b.position[0], b.position[1], b.position[2],
                    unit({b.rotation[0], b.rotation[1], b.rotation[2], b.rotation[3]}));
    };
    for (std::uint32_t i = 0; i < preset.count; ++i) {
        const int track = clip.find_track(bones[i].key);
        if (track < 0)
            continue;
        BoneTransform got = clip.frame_track(0, std::uint32_t(track));
        BoneTransform want = as_transform(bones[i]);
        const int parent = clip.track_parents[std::size_t(track)];
        if (parent < 0) {
            if (angle(got.rotation, want.rotation) > 1e-3) {
                ++acc.root_convention;
                continue;
            }
        } else if (clip.track_parents[std::size_t(parent)] < 0) {
            const auto* root = preset_of(clip.track_keys[std::size_t(parent)]);
            const BoneTransform clip_root = clip.frame_track(0, std::uint32_t(parent));
            if (root && angle(as_transform(*root).rotation, clip_root.rotation) > 1e-3 &&
                (angle(got.rotation, want.rotation) > 1e-3 ||
                 distance(got.position, want.position) > 1e-2)) {
                got = rig::concat(clip_root, got);
                want = rig::concat(as_transform(*root), want);
                acc.rerooted_rotation =
                    std::max(acc.rerooted_rotation, angle(got.rotation, want.rotation));
                acc.rerooted_translation =
                    std::max(acc.rerooted_translation, distance(got.position, want.position));
                ++acc.rerooted;
                continue;
            }
        }
        const double r = angle(got.rotation, want.rotation);
        const double d = distance(got.position, want.position);
        if (r > acc.rotation || d > acc.translation)
            acc.worst = clip.skeleton ? clip.skeleton->names[std::size_t(track)] : std::string();
        acc.rotation = std::max(acc.rotation, r);
        acc.translation = std::max(acc.translation, d);
        ++acc.bones;
    }
    return acc;
}

// Model-space FK of local transforms in parent-first order.
std::vector<BoneTransform> model_of(const rig::Skeleton& s, const BoneTransform* local) {
    std::vector<BoneTransform> out(s.size());
    for (std::size_t i = 0; i < s.size(); ++i)
        out[i] = s.parents[i] < 0 ? local[i]
                                  : rig::concat(out[std::size_t(s.parents[i])], local[i]);
    return out;
}

int bone_of(const rig::Skeleton& s, const char* name) {
    const std::uint32_t key = rig::bone_key(name);
    for (std::size_t i = 0; i < s.size(); ++i)
        if (rig::bone_key(s.names[i]) == key)
            return int(i);
    return -1;
}

// Unit direction a -> b of two model-space bones.
bool direction(const std::vector<BoneTransform>& m, int a, int b, float out[3]) {
    if (a < 0 || b < 0)
        return false;
    float l = 0.0f;
    for (int k = 0; k < 3; ++k) {
        out[k] = m[std::size_t(b)].position[k] - m[std::size_t(a)].position[k];
        l += out[k] * out[k];
    }
    l = std::sqrt(l);
    if (!(l > 1e-3f))
        return false;
    for (int k = 0; k < 3; ++k)
        out[k] /= l;
    return true;
}

double between(const float a[3], const float b[3]) {
    const double c = std::clamp(double(a[0] * b[0] + a[1] * b[1] + a[2] * b[2]), -1.0, 1.0);
    return std::acos(c) * 180.0 / 3.14159265358979;
}

// Other heroes' clips on Abrams (model-space bind-delta retargeting): a clip
// holding its own bind pose lands exactly on Abrams' bind; real clips keep
// every Abrams bone length, put the pelvis at Abrams' height and aim each
// limb segment as the source does (up to the two binds' own difference).
void model_space_retargeting(const vc::ClipLibrary& library) {
    std::string error;
    const auto abrams = library.skeleton("models/heroes_wip/abrams/abrams.vnmskel", &error);
    require(abrams != nullptr, "Abrams skeleton: " + error);
    const std::vector<BoneTransform> abrams_bind = model_of(*abrams, abrams->bind_local.data());
    struct Source {
        const char* slug;
        const char* model;
    } sources[]{
        {"haze", "models/heroes_staging/haze/haze.vmdl_c"},
        {"ivy", "models/heroes_wip/ivy/ivy.vmdl_c"},
        {"lash", "models/heroes_wip/lash/lash.vmdl_c"},
        {"viscous", "models/heroes_staging/viscous/viscous.vmdl_c"},
        {"yamato", "models/heroes_staging/yamato_v2/yamato.vmdl_c"},
        {"lady_geist", "models/heroes_wip/geist/geist.vmdl_c"},
    };
    const char* segments[][2]{{"arm_upper_L", "arm_lower_L"}, {"arm_lower_L", "hand_L"},
                              {"arm_upper_R", "arm_lower_R"}, {"arm_lower_R", "hand_R"},
                              {"leg_upper_L", "leg_lower_L"}, {"leg_lower_L", "ankle_L"},
                              {"leg_upper_R", "leg_lower_R"}, {"leg_lower_R", "ankle_R"},
                              {"pelvis", "neck_0"}};
    std::size_t checked = 0;
    for (const Source& source : sources) {
        const auto dirs = vc::hero_clip_dirs(library, source.model);
        std::vector<std::string> clips;
        for (const auto& dir : dirs)
            if (const auto* files = library.clips_in(dir))
                for (const auto& f : *files)
                    if (f.name.find("+non_additive") == std::string::npos)
                        clips.push_back(dir + "/" + f.name);
        if (clips.empty()) {
            std::printf("  %s: no clips in this build; skipped\n", source.slug);
            continue;
        }
        std::sort(clips.begin(), clips.end());
        // A run, a melee, an ability and an emote when the hero has them.
        std::vector<std::string> picked;
        for (const char* want : {"run_n", "melee_quick", "ability", "emote", "idle"}) {
            for (const auto& path : clips)
                if (path.find(want) != std::string::npos) {
                    picked.push_back(path);
                    break;
                }
        }
        if (picked.empty())
            picked.push_back(clips.front());
        double worst_bind = 0.0, worst_bind_pos = 0.0, worst_aim = 0.0, worst_length = 0.0;
        double worst_bind_gap = 0.0, worst_pelvis = 0.0, worst_spine = 0.0;
        bool bind_checked = false;
        for (const auto& path : picked) {
            const auto clip = vc::load_clip(library, path, &error);
            if (!clip || clip->additive)
                continue;
            vc::ClipBinding binding;
            if (!vc::make_binding(*clip, *abrams, binding) || binding.same_skeleton)
                continue;
            require(binding.target_bind.size() == abrams->size(), "retarget keeps Abrams' bind");
            const rig::Skeleton& src = *clip->skeleton;
            const std::vector<BoneTransform> src_bind = model_of(src, src.bind_local.data());
            if (!bind_checked) {
                // The clip holding its own bind pose, without root motion.
                vc::DecodedClip still = *clip;
                for (std::size_t t = 0; t < still.tracks.size(); ++t) {
                    vc::TrackSettings& track = still.tracks[t];
                    track.rotation_static = track.translation_static = track.scale_static = true;
                    track.constant_rotation = src.bind_local[t].rotation;
                    for (int k = 0; k < 3; ++k)
                        track.translation[k] = {src.bind_local[t].position[k], 0.0f};
                    track.scale = {src.bind_local[t].scale, 0.0f};
                }
                still.root_motion.assign(1, BoneTransform{});
                still.root_total = BoneTransform{};
                std::vector<BoneTransform> local(abrams->size());
                require(vc::sample_clip(still, binding, *abrams, 0.0, true, false, local.data(),
                                        local.size()),
                        "sample a bind clip");
                const auto model = model_of(*abrams, local.data());
                for (std::size_t i = 0; i < abrams->size(); ++i) {
                    worst_bind = std::max(worst_bind,
                                          angle(model[i].rotation, abrams_bind[i].rotation) * 57.29578);
                    worst_bind_pos = std::max(worst_bind_pos,
                                              distance(model[i].position, abrams_bind[i].position));
                }
                bind_checked = true;
            }
            for (double share : {0.2, 0.5, 0.8}) {
                const double t = double(clip->duration) * share;
                std::vector<BoneTransform> local(abrams->size()), own(src.size());
                require(vc::sample_clip(*clip, binding, *abrams, t, true, true, local.data(),
                                        local.size()),
                        "sample a retargeted clip");
                require(vc::sample_clip(*clip, src, t, true, true, own.data(), own.size()),
                        "sample the clip on its own skeleton");
                const auto target = model_of(*abrams, local.data());
                const auto source_pose = model_of(src, own.data());
                for (std::size_t i = 0; i < abrams->size(); ++i) {
                    require(std::isfinite(local[i].position[0]) && std::isfinite(local[i].rotation.w),
                            "finite retargeted pose");
                    if (abrams->parents[i] < 0 || binding.track[i] < 0)
                        continue;
                    // A deeper bone keeps Abrams' own offset: no joint stretches.
                    const int tr = binding.track[i];
                    const int tp = clip->track_parents[std::size_t(tr)];
                    if (tp >= 0 && clip->track_parents[std::size_t(tp)] >= 0)
                        worst_length = std::max(
                            worst_length, distance(local[i].position, abrams->bind_local[i].position));
                }
                for (const auto& seg : segments) {
                    const int ta = bone_of(*abrams, seg[0]), tb = bone_of(*abrams, seg[1]);
                    const int sa = bone_of(src, seg[0]), sb = bone_of(src, seg[1]);
                    float at[3], as[3], bt[3], bs[3];
                    if (!direction(target, ta, tb, at) || !direction(source_pose, sa, sb, as) ||
                        !direction(abrams_bind, ta, tb, bt) || !direction(src_bind, sa, sb, bs))
                        continue;
                    // The two binds' own difference bounds the aim error.
                    const double gap = between(bt, bs);
                    const double aim = between(at, as) - gap;
                    if (std::string(seg[0]) == "pelvis") {
                        // The spine spans several bones (their counts and
                        // offsets differ by hero): looser.
                        worst_spine = std::max(worst_spine, aim);
                        continue;
                    }
                    worst_bind_gap = std::max(worst_bind_gap, gap);
                    worst_aim = std::max(worst_aim, aim);
                }
                const int tp = bone_of(*abrams, "pelvis"), sp = bone_of(src, "pelvis");
                if (tp >= 0 && sp >= 0 && src_bind[std::size_t(sp)].position[2] > 1.0f) {
                    const double ratio = std::clamp(double(abrams_bind[std::size_t(tp)].position[2]) /
                                                        src_bind[std::size_t(sp)].position[2],
                                                    0.4, 2.5);
                    worst_pelvis = std::max(
                        worst_pelvis,
                        std::fabs(target[std::size_t(tp)].position[2] -
                                  source_pose[std::size_t(sp)].position[2] * ratio));
                }
            }
            ++checked;
        }
        std::printf("  %s -> abrams (%zu clips): bind pose %.4f deg / %.4f u off Abrams' bind; "
                    "limb aim within %.2f deg of the source beyond the binds' %.1f deg, spine "
                    "%.2f deg; joints moved %.1e u; pelvis height off %.2f u\n",
                    source.slug, picked.size(), worst_bind, worst_bind_pos, worst_aim,
                    worst_bind_gap, worst_spine, worst_length, worst_pelvis);
        if (bind_checked) {
            require(worst_bind < 0.01 && worst_bind_pos < 1e-2,
                    std::string("a bind pose retargets onto Abrams' bind exactly: ") + source.slug);
        }
        require(worst_length < 1e-5, std::string("retargeting never stretches a joint: ") + source.slug);
        // A source that also moves a joint (an arm extended by its clip) aims
        // that segment a few degrees off; Abrams keeps his own bone lengths.
        require(worst_aim < 6.0, std::string("limbs aim with the source: ") + source.slug);
        require(worst_spine < 15.0, std::string("the spine leans with the source: ") + source.slug);
        require(worst_pelvis < 0.5, std::string("pelvis at Abrams' height: ") + source.slug);
    }
    require(checked >= 8, "retargeted clips checked");
}

void installed_game() {
    const auto pak = game_pak();
    if (!std::filesystem::is_regular_file(pak)) {
        std::printf("Deadlock pak01_dir.vpk not present; skipping installed clip checks.\n");
        return;
    }
    const int build = game_build(pak);
    const bool pinned = build == 6891;
    std::string error;
    const auto library = vc::ClipLibrary::open(pak, &error);
    require(library != nullptr, "open pak01: " + error);
    std::printf("build %d: %zu clips in %zu folders, directory %.1f ms\n", build,
                library->clip_count(), library->clip_dirs().size(), library->open_ms());
    if (pinned)
        require(library->clip_count() == 13005, "13,005 clips in build 6891");

    // Cold per-hero indexes (no disk cache), then a cached reopen.
    const auto cache_dir = std::filesystem::temp_directory_path() / "dolly_vnmclip_index_test";
    std::error_code ec;
    std::filesystem::remove_all(cache_dir, ec);
    struct Hero {
        const char* model;
        const char* dir;
        std::uint32_t files, visible;
    } heroes[]{
        {"models/heroes_wip/abrams/abrams.vmdl", "models/heroes_wip/abrams/clips", 274, 238},
        {"models/heroes_staging/haze/haze.vmdl", "models/heroes_staging/haze/clips", 288, 254},
        {"models/heroes_wip/lash/lash.vmdl", "models/heroes_staging/lash_v2/clips", 314, 270},
        {"models/heroes_staging/kelvin_v2/kelvin.vmdl", "models/heroes_staging/kelvin_v2/clip",
         261, 209},
    };
    for (const auto& hero : heroes) {
        vc::IndexOptions options;
        vc::ClipIndex index;
        const bool indexed = vc::build_hero_index(*library, hero.model, options, index, &error);
        require(indexed, std::string("index ") + hero.model + ": " + error);
        std::size_t variants = 0;
        for (const auto& c : index.clips)
            variants += c.has_non_additive ? 1 : 0;
        std::size_t raw_variants = 0;
        for (const auto& f : *library->clips_in(index.dirs.at(0)))
            raw_variants += vc::is_non_additive_variant(f.name) ? 1 : 0;
        std::printf("  %s: %s, %u files -> %zu clips, cold index %.1f ms\n", hero.model,
                    index.dirs.at(0).c_str(), index.files, index.clips.size(), index.build_ms);
        require(index.dirs.size() == 1 && index.dirs[0] == hero.dir, "hero clip folder");
        require(index.clips.size() + raw_variants == index.files, "variants fold away");
        require(variants == raw_variants, "every variant lands on its clip");
        require(index.build_ms < 100.0, "cold per-hero index under 100 ms");
        if (pinned)
            require(index.files == hero.files && index.clips.size() == hero.visible,
                    "build 6891 clip counts");
        for (const auto& c : index.clips)
            require(!vc::is_non_additive_variant(c.path) && c.frames >= 1 &&
                        std::isfinite(c.duration) && !c.name.empty() &&
                        (!c.additive || !c.has_non_additive || c.play_path != c.path),
                    "index entry " + c.path);
        vc::IndexOptions cached{cache_dir, 0};
        vc::ClipIndex first, second;
        require(vc::build_hero_index(*library, hero.model, cached, first, &error) &&
                    !first.from_cache,
                "cache fill");
        require(vc::build_hero_index(*library, hero.model, cached, second, &error) &&
                    second.from_cache && second.clips.size() == first.clips.size(),
                "cache hit");
        for (std::size_t i = 0; i < first.clips.size(); ++i)
            require(first.clips[i].id == second.clips[i].id &&
                        first.clips[i].play_path == second.clips[i].play_path &&
                        first.clips[i].frames == second.clips[i].frames,
                    "cached index matches");
    }
    std::filesystem::remove_all(cache_dir, ec);

    // Decoded first frames against the bundled idle presets (extracted from the
    // same stand-idle clips).
    struct Check {
        const char* slug;
        const char* clip;
    } checks[]{
        {"abrams", "models/heroes_wip/abrams/clips/hideout_stand_idle.vnmclip_c"},
        {"lash", "models/heroes_staging/lash_v2/clips/weapon_stand_idle.vnmclip_c"},
        {"paige", "models/heroes_wip/bookworm/clips/out_of_combat_idle.vnmclip_c"},
        {"the_doorman", "models/heroes_wip/doorman_v2/clips/out_of_combat_stand_idle.vnmclip_c"},
        {"apollo", "models/heroes_wip/fencer/clips/out_of_combat_stand_idle.vnmclip_c"},
        {"infernus", "models/heroes_wip/inferno/clips/weapon_stand_idle.vnmclip_c"},
        {"celeste", "models/heroes_wip/unicorn/clips/weapon_stand_idle.vnmclip_c"},
        {"amber_trooper",
         "models/npc_units/troopers/amber_trooper_01/clips/primary_idle_no_target.vnmclip_c"},
    };
    std::size_t preset_count = 0;
    const auto* presets = rig::idle_presets(preset_count);
    for (const auto& check : checks) {
        const rig::PresetEntry* preset = nullptr;
        for (std::size_t i = 0; i < preset_count; ++i)
            if (std::strcmp(presets[i].slug, check.slug) == 0)
                preset = &presets[i];
        require(preset != nullptr, std::string("preset ") + check.slug);
        const auto started = std::chrono::steady_clock::now();
        const auto clip = vc::load_clip(*library, check.clip, &error);
        const double ms = std::chrono::duration<double, std::milli>(
                              std::chrono::steady_clock::now() - started)
                              .count();
        if (!clip && !pinned) {
            std::printf("  %s: %s not in this build\n", check.slug, check.clip);
            continue;
        }
        require(clip != nullptr, std::string("decode ") + check.clip + ": " + error);
        const Accuracy acc = first_frame(*clip, *preset);
        std::printf("  %s frame 0 vs idle preset: %d bones, max %.2e rad, %.2e u (%s)%s, "
                    "decode %.2f ms\n",
                    check.slug, acc.bones, acc.rotation, acc.translation, acc.worst.c_str(),
                    acc.root_convention ? ", legacy root frame skipped" : "", ms);
        if (acc.rerooted)
            std::printf("    %d helpers through the legacy root: max %.2e rad, %.2e u\n",
                        acc.rerooted, acc.rerooted_rotation, acc.rerooted_translation);
        if (pinned) {
            require(acc.bones >= int(preset->count) * 2 / 3, "most preset bones are in the clip");
            require(acc.rerooted_rotation < 2e-3 && acc.rerooted_translation < 5e-2,
                    std::string("legacy-root helpers agree: ") + check.slug);
            require(acc.rotation < 1e-3 && acc.translation < 1e-2,
                    std::string("frame 0 matches the idle preset: ") + check.slug);
            require(acc.root_convention <= 1, "at most the root differs");
        }
        // Sampling at t = 0 onto the clip's own skeleton reproduces frame 0.
        std::vector<BoneTransform> out;
        require(vc::sample_clip(*clip, *clip->skeleton, 0.0, true, true, out), "sample frame 0");
        for (std::uint32_t t = 0; t < clip->tracks.size(); ++t) {
            if (clip->track_parents[t] < 0)
                continue;
            const auto direct = clip->frame_track(0, t);
            require(angle(out[t].rotation, direct.rotation) < 1e-5 &&
                        distance(out[t].position, direct.position) < 1e-4,
                    "sample_clip(t = 0) equals frame 0");
        }
    }
    // Haze: the presets' Haze idle came from the model's legacy sequences; build
    // 6891's reworked Haze clips no longer contain that pose (19 of its bones
    // are gone from the clip skeleton), so here the idle only has to decode.
    {
        const auto haze = vc::load_clip(
            *library, "models/heroes_staging/haze/clips/hideout_stand_idle.vnmclip_c", &error);
        if (haze || pinned) {
            require(haze != nullptr, "decode Haze idle: " + error);
            std::printf("  haze hideout_stand_idle: %u frames, %.2f s, %zu tracks, seamless %d\n",
                        haze->frame_count, haze->duration, haze->tracks.size(), haze->seamless);
            require(haze->frame_count > 1 && haze->valid(), "Haze idle decodes");
        }
    }

    // Cross-character: a Haze clip on Abrams' skeleton, by bone name.
    {
        const auto abrams = library->skeleton("models/heroes_wip/abrams/abrams.vnmskel", &error);
        const auto haze_run = vc::load_clip(
            *library, "models/heroes_staging/haze/clips/out_of_combat_run_n.vnmclip_c", &error);
        if (abrams && haze_run) {
            vc::ClipBinding binding;
            require(vc::make_binding(*haze_run, *abrams, binding), "Haze -> Abrams binding");
            std::vector<BoneTransform> out(abrams->size());
            require(vc::sample_clip(*haze_run, binding, *abrams, 0.3, true, true, out.data(),
                                    out.size()),
                    "Haze clip on Abrams");
            std::size_t kept_offsets = 0, deep = 0;
            const int pelvis = [&] {
                for (std::size_t i = 0; i < abrams->size(); ++i)
                    if (abrams->names[i] == "pelvis")
                        return int(i);
                return -1;
            }();
            for (std::size_t i = 0; i < abrams->size(); ++i) {
                const int track = binding.track[i];
                require(std::isfinite(out[i].position[0]) && std::isfinite(out[i].rotation.w),
                        "finite retargeted pose");
                if (track < 0) {
                    require(distance(out[i].position, abrams->bind_local[i].position) < 1e-6,
                            "unmatched Abrams bones stay at bind");
                    continue;
                }
                const int parent = haze_run->track_parents[std::size_t(track)];
                if (!binding.same_skeleton && parent >= 0 &&
                    haze_run->track_parents[std::size_t(parent)] >= 0 && abrams->parents[i] >= 0) {
                    ++deep;
                    kept_offsets +=
                        distance(out[i].position, abrams->bind_local[i].position) < 1e-6;
                }
            }
            std::printf("  haze run on abrams: %zu of %zu bones matched, same skeleton %d\n",
                        binding.matched, abrams->size(), binding.same_skeleton);
            require(binding.matched > 60 && !binding.same_skeleton, "cross-hero match");
            require(deep > 0 && kept_offsets == deep, "Abrams keeps its proportions");
            require(pelvis >= 0 && out[std::size_t(pelvis)].position[2] > 40.0f &&
                        out[std::size_t(pelvis)].position[2] < 90.0f,
                    "pelvis height scaled to Abrams");
        }
    }

    model_space_retargeting(*library);

    // The LRU decode cache over the real library.
    {
        vc::ClipCache cache(vc::library_loader(library), 32);
        const auto a = cache.get("models/heroes_wip/abrams/clips/hideout_stand_idle.vnmclip_c");
        const auto b = cache.get("models/heroes_wip/abrams/clips/hideout_stand_idle.vnmclip_c");
        require(a && a == b && cache.hits() == 1 && cache.misses() == 1, "library cache");
        require(!cache.get("models/none.vnmclip_c", &error), "missing clip");
    }
    // Clip folders: own folder, skeleton-matched elsewhere, shared folders.
    {
        const auto lash = vc::hero_clip_dirs(*library, "models/heroes_wip/lash/lash.vmdl_c");
        require(lash.size() == 1 && lash[0] == "models/heroes_staging/lash_v2/clips",
                "Lash's clips by skeleton");
        const auto shared = vc::shared_clip_dirs(*library, {"models/heroes_wip/abrams/clips"});
        require(!shared.empty() && shared[0].rfind("models/animgraph2", 0) == 0 &&
                    std::find(shared.begin(), shared.end(), "models/heroes_wip/abrams/clips") ==
                        shared.end(),
                "shared folders, animgraph2 first");
        vc::ClipIndex trooper;
        require(vc::build_dir_index(*library, {shared[0]}, "shared", {}, trooper, &error) &&
                    !trooper.clips.empty(),
                "shared folder index");
        std::printf("  shared %s: %zu clips, %.1f ms\n", shared[0].c_str(), trooper.clips.size(),
                    trooper.build_ms);
    }
    // Tied motion on real Vyper clips: foot-plant stride on zero-RM weapon_run_n,
    // cardinal sanitizer on Valve's diagonal out_of_combat_crouch_run_w, velocity
    // fallback on slide_loop, and stationary weapon_stand_idle.
    {
        vc::ClipCache vcache(vc::library_loader(library), 8);
        const auto run_n = vcache.get("models/heroes_staging/viper/clips/weapon_run_n.vnmclip_c");
        require(run_n && run_n->has_root_motion && run_n->locomotion_default_tie &&
                    run_n->root_total.position[0] > 40.0f &&
                    std::fabs(run_n->root_total.position[1]) < 25.0f,
                "Vyper weapon_run_n synthesizes forward tied motion");
        const auto crouch_w =
            vcache.get("models/heroes_staging/viper/clips/out_of_combat_crouch_run_w.vnmclip_c");
        require(crouch_w && crouch_w->has_root_motion && crouch_w->locomotion_default_tie &&
                    std::fabs(crouch_w->root_total.position[0]) < 1.0f &&
                    crouch_w->root_total.position[1] > 40.0f,
                "Vyper out_of_combat_crouch_run_w sanitized from NW diagonal to West (+Y)");
        const auto slide = vcache.get("models/heroes_staging/viper/clips/slide_loop.vnmclip_c");
        require(slide && slide->has_root_motion && slide->locomotion_default_tie &&
                    slide->root_motion_source == vc::RootMotionSource::VelocityFallback &&
                    slide->root_total.position[0] > 100.0f,
                "Vyper slide_loop gets forward slide velocity fallback");
        const auto idle =
            vcache.get("models/heroes_staging/viper/clips/weapon_stand_idle.vnmclip_c");
        require(idle && !idle->has_root_motion && !idle->locomotion_default_tie &&
                    idle->root_motion_source == vc::RootMotionSource::None,
                "Vyper weapon_stand_idle stays stationary");
        std::printf("  viper tied motion: run_n=%.1f u/s (src=%d), crouch_w=(%.1f,%.1f), slide=%.1f u/s\n",
                    double(run_n->average_speed), int(run_n->root_motion_source),
                    double(crouch_w->root_total.position[0]), double(crouch_w->root_total.position[1]),
                    double(slide->average_speed));
        // Multi-hero tied motion: Rem (familiar flight-phase bridging), Celeste (bogus
        // 2 u/s NW jitter rejection), Billy/Venator ground dashes, Silver transformed wolf,
        // and non-loco overlays (shoot_slide, out_of_combat_run_c) staying stationary.
        const auto rem_run = vcache.get("models/heroes_wip/familiar/clips/weapon_run_n.vnmclip_c");
        require(rem_run && rem_run->has_root_motion && rem_run->locomotion_default_tie &&
                    rem_run->root_motion_source == vc::RootMotionSource::FootPlant &&
                    rem_run->average_speed >= 100.0f && rem_run->root_total.position[0] > 60.0f &&
                    std::fabs(rem_run->root_total.position[1]) < 5.0f,
                "Rem (familiar) weapon_run_n bridges flight phase cleanly forward");
        const auto rem_w = vcache.get("models/heroes_wip/familiar/clips/weapon_run_w.vnmclip_c");
        require(rem_w && rem_w->has_root_motion && rem_w->locomotion_default_tie &&
                    std::fabs(rem_w->root_total.position[0]) < 5.0f &&
                    rem_w->root_total.position[1] > 55.0f,
                "Rem (familiar) weapon_run_w moves cleanly West (+Y)");
        const auto celeste_nw = vcache.get("models/heroes_wip/unicorn/clips/weapon_run_nw.vnmclip_c");
        require(celeste_nw && celeste_nw->has_root_motion && celeste_nw->locomotion_default_tie &&
                    celeste_nw->root_total.position[0] > 50.0f &&
                    celeste_nw->root_total.position[1] > 50.0f,
                "Celeste (unicorn) weapon_run_nw rejects bogus 2 u/s jitter and moves NW");
        const auto billy_dash = vcache.get("models/heroes_wip/punkgoat/clips/dash_ground.vnmclip_c");
        require(billy_dash && billy_dash->has_root_motion && billy_dash->locomotion_default_tie &&
                    billy_dash->root_total.position[0] > 200.0f,
                "Billy (punkgoat) dash_ground moves forward instead of -4u jitter");
        const auto wolf_n =
            vcache.get("models/heroes_wip/werewolf/transform/clips/weapon_run_n.vnmclip_c");
        require(wolf_n && wolf_n->has_root_motion && wolf_n->locomotion_default_tie &&
                    wolf_n->root_total.position[0] > 100.0f,
                "Silver (transformed) weapon_run_n moves forward");
        const auto shoot_slide =
            vcache.get("models/heroes_staging/astro/clips/shoot_slide.vnmclip+non_additive.vnmclip_c");
        require(shoot_slide && !shoot_slide->locomotion_default_tie,
                "shoot_slide non_additive overlay does not default-tie");

        // True hero player velocities from scripts/heroes.vdata_c: Paige (6.9 m/s = 271.7 u/s)
        // vs Rem (7.2 m/s = 283.5 u/s) run at true Deadlock speeds side-by-side instead of
        // raw foot-plant extremes (382.5 vs 120.5 u/s).
        vc::HeroMoveSpeeds paige_spd, rem_spd, frank_spd, orion_spd;
        require(library->hero_speeds_for_clip("models/heroes_wip/bookworm/clips/item_run_n.vnmclip_c",
                                              paige_spd),
                "heroes.vdata_c lookup for Paige (bookworm)");
        require(library->hero_speeds_for_clip("models/heroes_wip/familiar/clips/item_run_n.vnmclip_c",
                                              rem_spd),
                "heroes.vdata_c lookup for Rem (familiar)");
        require(library->hero_speeds_for_clip("models/heroes_wip/frank/clips/weapon_run_n.vnmclip_c",
                                              frank_spd),
                "heroes.vdata_c lookup for Frank");
        require(library->hero_speeds_for_clip("models/heroes_staging/archer/clips/weapon_run_n.vnmclip_c",
                                              orion_spd),
                "heroes.vdata_c lookup for Grey Talon (archer)");
        const auto paige_run = vcache.get("models/heroes_wip/bookworm/clips/item_run_n.vnmclip_c");
        const auto rem_item = vcache.get("models/heroes_wip/familiar/clips/item_run_n.vnmclip_c");
        const auto paige_ooc =
            vcache.get("models/heroes_wip/bookworm/clips/out_of_combat_run_n.vnmclip_c");
        const auto rem_crouch =
            vcache.get("models/heroes_wip/familiar/clips/weapon_crouch_run_n.vnmclip_c");
        const auto frank_run = vcache.get("models/heroes_wip/frank/clips/weapon_run_n.vnmclip_c");
        const auto orion_run =
            vcache.get("models/heroes_staging/archer/clips/weapon_run_n.vnmclip_c");
        require(paige_run && std::fabs(paige_run->average_speed - paige_spd.move_u) < 0.5f &&
                    std::fabs(paige_run->root_total.position[0] / paige_run->duration -
                              paige_spd.move_u) < 0.5f &&
                    std::fabs(paige_run->root_total.position[1]) < 0.5f,
                "Paige item_run_n matches true heroes.vdata_c move speed");
        require(rem_item && std::fabs(rem_item->average_speed - rem_spd.move_u) < 0.5f &&
                    std::fabs(rem_item->root_total.position[0] / rem_item->duration -
                              rem_spd.move_u) < 0.5f &&
                    std::fabs(rem_item->root_total.position[1]) < 0.5f,
                "Rem item_run_n matches true heroes.vdata_c move speed");
        require(paige_ooc && std::fabs(paige_ooc->average_speed - paige_spd.ooc_u) < 0.5f,
                "Paige out_of_combat_run_n matches true heroes.vdata_c sprint speed");
        require(rem_crouch && std::fabs(rem_crouch->average_speed - rem_spd.crouch_u) < 0.5f,
                "Rem weapon_crouch_run_n matches true heroes.vdata_c crouch speed");
        require(frank_run && std::fabs(frank_run->average_speed - frank_spd.move_u) < 0.5f,
                "Frank weapon_run_n calibrated from 482 u/s to true move speed");
        require(orion_run && std::fabs(orion_run->average_speed - orion_spd.move_u) < 0.5f,
                "Grey Talon weapon_run_n calibrated from 445 u/s to true move speed");
        std::printf(
            "  vdata speeds: paige item_run_n=%.1f (ooc=%.1f), rem item_run_n=%.1f (crouch=%.1f), "
            "frank=%.1f, orion=%.1f u/s\n",
            double(paige_run->average_speed), double(paige_ooc->average_speed),
            double(rem_item->average_speed), double(rem_crouch->average_speed),
            double(frank_run->average_speed), double(orion_run->average_speed));
    }
}

void tied_motion_synthesis_and_sanitizer() {
    // 1) Sanitizer fixes a diagonal _run_w onto pure West (+Y).
    {
        Synth spec = test_synth();
        spec.root_motion.clear();
        for (std::uint32_t f = 0; f < spec.frames; ++f)
            spec.root_motion.push_back(make(25.0f * f, 25.0f * f, 0.0f));  // 45 deg NW bug
        vc::DecodedClip clip;
        std::string error;
        require(vc::parse_clip_document(encode(spec), clip, &error), "parse diag _run_w");
        clip.path = "models/heroes_staging/test/clips/out_of_combat_crouch_run_w.vnmclip_c";
        require(vc::bind_skeleton(clip, test_skeleton(), &error), "bind diag _run_w");
        require(clip.has_root_motion && clip.root_motion_source == vc::RootMotionSource::Native &&
                    clip.locomotion_default_tie,
                "sanitized _run_w keeps native source and default tie");
        require(std::fabs(clip.root_total.position[0]) < 1e-2f &&
                    std::fabs(clip.root_total.position[1] - std::hypot(50.0f, 50.0f)) < 1e-1f,
                "sanitized _run_w rotates onto pure West (+Y)");
    }
    // 2) Velocity fallback on slide_loop and stationary on stand_idle.
    {
        Synth spec = test_synth();
        spec.root_motion.clear();
        s2::Kv3Doc doc = encode(spec);
        for (auto& [key, value] : doc.root.obj)
            if (key == "m_rootMotion")
                for (auto& [rk, rv] : value.obj)
                    if (rk == "m_flAverageLinearVelocity")
                        rv.d = 0.0;
        vc::DecodedClip slide;
        std::string error;
        require(vc::parse_clip_document(doc, slide, &error), "parse slide");
        slide.path = "models/heroes_staging/test/clips/slide_loop.vnmclip_c";
        require(vc::bind_skeleton(slide, test_skeleton(), &error), "bind slide");
        require(slide.has_root_motion &&
                    slide.root_motion_source == vc::RootMotionSource::VelocityFallback &&
                    slide.locomotion_default_tie && slide.root_total.position[0] > 200.0f,
                "slide_loop gets velocity fallback");
        vc::DecodedClip idle;
        require(vc::parse_clip_document(doc, idle, &error), "parse idle");
        idle.path = "models/heroes_staging/test/clips/weapon_stand_idle.vnmclip_c";
        require(vc::bind_skeleton(idle, test_skeleton(), &error), "bind idle");
        require(!idle.has_root_motion && !idle.locomotion_default_tie &&
                    idle.root_motion_source == vc::RootMotionSource::None,
                "stand_idle remains stationary");
    }
    // 3) Cyclic non-seamless run clips enable loop_blend_seam and blend cleanly toward frame 0
    //    at the end of each loop while leaving single-play (loop=false) untouched.
    {
        Synth spec = test_synth();
        spec.frames = 10;
        spec.duration = 0.9f;
        spec.root_motion.clear();
        for (auto& track : spec.tracks)
            track.resize(spec.frames);
        for (std::uint32_t f = 0; f < spec.frames; ++f) {
            const float a = 0.08f * float(f);
            spec.tracks[0][f] = make(0, 0, 0);
            spec.tracks[1][f] = make(0, 0, 40);
            spec.tracks[2][f] = make(0, 0, 10, axis_angle(0, 0, 1, a));
            spec.tracks[3][f] = make(0, 0, 5);
            spec.tracks[4][f] = make(0, 0, 5);
        }
        vc::DecodedClip run;
        std::string error;
        require(vc::parse_clip_document(encode(spec), run, &error), "parse non-seamless run");
        run.path = "models/heroes_staging/test/clips/weapon_run_n.vnmclip_c";
        require(vc::bind_skeleton(run, test_skeleton(), &error), "bind non-seamless run");
        require(!run.seamless && run.loop_blend_seam,
                "non-seamless cyclic run enables loop_blend_seam");
        std::vector<BoneTransform> f0_pose(run.skeleton->size());
        std::vector<BoneTransform> near_end_loop(run.skeleton->size());
        std::vector<BoneTransform> near_end_once(run.skeleton->size());
        require(vc::sample_clip(run, *run.skeleton, 0.0, true, true, f0_pose), "sample f0");
        require(vc::sample_clip(run, *run.skeleton, 0.899, true, true, near_end_loop),
                "sample near end looped");
        require(vc::sample_clip(run, *run.skeleton, 0.899, false, true, near_end_once),
                "sample near end non-looped");
        require(angle(near_end_loop[2].rotation, f0_pose[2].rotation) < 0.02,
                "looped non-seamless run closes seam smoothly toward frame 0");
        require(angle(near_end_once[2].rotation, f0_pose[2].rotation) > 0.5,
                "single-play non-seamless run keeps raw last-frame pose");
    }
    // 4) HeroMoveSpeeds calibrates combat run, OOC sprint, crouch run, and walk to exact
    //    Deadlock speeds while keeping exact compass direction.
    {
        vc::HeroMoveSpeeds hs;
        hs.move_u = 271.7f;
        hs.ooc_u = 409.4f;
        hs.crouch_u = 187.0f;
        hs.walk_u = 157.5f;
        struct Case {
            const char* name;
            float expect_speed;
            float expect_ux;
            float expect_uy;
        };
        const Case cases[] = {
            {"item_run_n.vnmclip_c", hs.move_u, 1.0f, 0.0f},
            {"out_of_combat_run_w.vnmclip_c", hs.ooc_u, 0.0f, 1.0f},
            {"out_of_combat_crouch_run_s.vnmclip_c", hs.crouch_u, -1.0f, 0.0f},
            {"weapon_walk_n.vnmclip_c", hs.walk_u, 1.0f, 0.0f},
        };
        for (const auto& tc : cases) {
            Synth spec = test_synth();
            spec.duration = 0.5f;
            spec.root_motion.clear();
            for (std::uint32_t f = 0; f < spec.frames; ++f)
                spec.root_motion.push_back(make(tc.expect_ux * 40.0f * f, tc.expect_uy * 40.0f * f,
                                                0.0f));
            vc::DecodedClip clip;
            std::string error;
            require(vc::parse_clip_document(encode(spec), clip, &error), "parse hero_speed case");
            clip.path = std::string("models/heroes_wip/test/clips/") + tc.name;
            require(vc::bind_skeleton(clip, test_skeleton(), &error, &hs), "bind hero_speed case");
            require(near(clip.average_speed, tc.expect_speed, 0.1), "calibrated average_speed");
            const double expect_dist =
                static_cast<double>(tc.expect_speed) * static_cast<double>(clip.duration);
            require(near(clip.root_total.position[0],
                         static_cast<double>(tc.expect_ux) * expect_dist, 0.2) &&
                        near(clip.root_total.position[1],
                             static_cast<double>(tc.expect_uy) * expect_dist, 0.2),
                    "calibrated root_total matches direction and true speed");
        }
    }
}

void audit_full_roster() {
    const auto pak = game_pak();
    std::string error;
    const auto library = vc::ClipLibrary::open(pak, &error);
    require(library != nullptr, "audit_full_roster open vpk: " + error);
    vc::ClipCache cache(vc::library_loader(library), 64);
    int total = 0, decoded = 0, failed = 0;
    int src_none = 0, src_native = 0, src_foot = 0, src_vel = 0;
    int default_tie = 0, additive_n = 0;
    int loco_still_none = 0;
    std::vector<float> foot_speeds, native_speeds;
    std::vector<std::string> sample_foot, sample_vel, sample_miss;
    for (const auto& dir : library->clip_dirs()) {
        if (dir.rfind("models/heroes", 0) != 0)
            continue;
        const auto* files = library->clips_in(dir);
        if (!files)
            continue;
        for (const auto& f : *files) {
            const std::string path = dir + "/" + f.name;
            ++total;
            const auto c = cache.get(path);
            if (!c) {
                ++failed;
                continue;
            }
            ++decoded;
            if (c->additive)
                ++additive_n;
            if (c->locomotion_default_tie)
                ++default_tie;
            switch (c->root_motion_source) {
                case vc::RootMotionSource::None:
                    ++src_none;
                    if (c->locomotion_default_tie) {
                        ++loco_still_none;
                        if (sample_miss.size() < 20)
                            sample_miss.push_back(path);
                    }
                    break;
                case vc::RootMotionSource::Native:
                    ++src_native;
                    native_speeds.push_back(c->average_speed);
                    break;
                case vc::RootMotionSource::FootPlant:
                    ++src_foot;
                    foot_speeds.push_back(c->average_speed);
                    if (sample_foot.size() < 15) {
                        char buf[256];
                        std::snprintf(buf, sizeof(buf), "%s (%.1f u/s, dx=%.1f, dy=%.1f)",
                                      path.c_str(), double(c->average_speed),
                                      double(c->root_total.position[0]),
                                      double(c->root_total.position[1]));
                        sample_foot.push_back(buf);
                    }
                    break;
                case vc::RootMotionSource::VelocityFallback:
                    ++src_vel;
                    if (sample_vel.size() < 15) {
                        char buf[256];
                        std::snprintf(buf, sizeof(buf), "%s (%.1f u/s)", path.c_str(),
                                      double(c->average_speed));
                        sample_vel.push_back(buf);
                    }
                    break;
            }
        }
    }
    auto pct = [](const std::vector<float>& v, double p) -> float {
        if (v.empty())
            return 0.0f;
        auto copy = v;
        std::sort(copy.begin(), copy.end());
        return copy[std::min(copy.size() - 1, std::size_t(p * double(copy.size() - 1)))];
    };
    std::printf("ROSTER AUDIT: total=%d decoded=%d failed=%d additive=%d\n",
                total, decoded, failed, additive_n);
    std::printf("  Native=%d (p10=%.1f p50=%.1f p90=%.1f u/s)\n",
                src_native, double(pct(native_speeds, 0.1)), double(pct(native_speeds, 0.5)),
                double(pct(native_speeds, 0.9)));
    std::printf("  FootPlant=%d (p10=%.1f p50=%.1f p90=%.1f u/s)\n",
                src_foot, double(pct(foot_speeds, 0.1)), double(pct(foot_speeds, 0.5)),
                double(pct(foot_speeds, 0.9)));
    std::printf("  VelocityFallback=%d\n", src_vel);
    std::printf("  None=%d (default_tie=%d, loco_still_none=%d)\n",
                src_none, default_tie, loco_still_none);
    std::printf("  Sample FootPlant:\n");
    for (const auto& s : sample_foot)
        std::printf("    %s\n", s.c_str());
    std::printf("  Sample VelocityFallback:\n");
    for (const auto& s : sample_vel)
        std::printf("    %s\n", s.c_str());
    if (!sample_miss.empty()) {
        std::printf("  Sample loco_still_none:\n");
        for (const auto& s : sample_miss)
            std::printf("    %s\n", s.c_str());
    }
}

void audit_all_heroes(std::string_view focus_hero) {
    const auto pak = game_pak();
    std::string error;
    const auto library = vc::ClipLibrary::open(pak, &error);
    require(library != nullptr, "audit_all_heroes open vpk: " + error);
    vc::ClipCache cache(vc::library_loader(library), 64);

    auto lower_s = [](std::string_view p) {
        std::string out;
        out.reserve(p.size());
        for (char c : p)
            out.push_back(char(std::tolower(static_cast<unsigned char>(c))));
        return out;
    };
    auto has_tok = [](std::string_view s, std::string_view tok) {
        return s.find(tok) != std::string_view::npos;
    };
    auto clean_stem = [&](std::string_view name) {
        std::string s = lower_s(name);
        if (s.size() > 23 && s.substr(s.size() - 23) == ".vnmclip+non_additive.vnmclip_c")
            s.resize(s.size() - 23);
        if (s.size() > 10 && s.substr(s.size() - 10) == ".vnmclip_c")
            s.resize(s.size() - 10);
        const std::size_t plus = s.find(".vnmclip+");
        if (plus != std::string::npos)
            s.resize(plus);
        return s;
    };
    auto looks_loco = [&](std::string_view st) {
        return has_tok(st, "run") || has_tok(st, "walk") || has_tok(st, "sprint") ||
               has_tok(st, "jog") || has_tok(st, "strafe") || has_tok(st, "dash") ||
               has_tok(st, "slide") || has_tok(st, "roll") || has_tok(st, "lope") ||
               has_tok(st, "trot") || has_tok(st, "fly") || has_tok(st, "hover") ||
               has_tok(st, "glide") || has_tok(st, "swim") || has_tok(st, "crawl") ||
               has_tok(st, "slither") || has_tok(st, "charge") || has_tok(st, "mantle") ||
               has_tok(st, "vault") || has_tok(st, "lunge") || has_tok(st, "leap") ||
               has_tok(st, "zipline") || has_tok(st, "march") || has_tok(st, "creep") ||
               has_tok(st, "sneak") || has_tok(st, "hop") || has_tok(st, "bound") ||
               has_tok(st, "move") || has_tok(st, "float") || has_tok(st, "skate");
    };

    for (const auto& dir : library->clip_dirs()) {
        if (dir.rfind("models/heroes", 0) != 0)
            continue;
        if (!focus_hero.empty() && dir.find(focus_hero) == std::string::npos)
            continue;
        const auto* files = library->clips_in(dir);
        if (!files || files->empty())
            continue;
        int n_total = 0, n_nat = 0, n_foot = 0, n_vel = 0, n_none = 0;
        int n_loco_none = 0, n_tie = 0, n_weird_spd = 0;
        bool printed_bones = false;
        std::string foot_info = "none";
        std::vector<std::string> issues;
        std::vector<std::string> run_n_summary;
        for (const auto& f : *files) {
            const std::string path = dir + "/" + f.name;
            const auto c = cache.get(path);
            if (!c)
                continue;
            ++n_total;
            if (!printed_bones && c->skeleton) {
                printed_bones = true;
                static constexpr std::pair<const char*, const char*> kFootPairs[] = {
                    {"ball_l", "ball_r"}, {"ankle_l", "ankle_r"},
                    {"foot_l", "foot_r"}, {"toe_l", "toe_r"},
                };
                for (const auto& pair : kFootPairs) {
                    if (c->find_track(rig::bone_key(pair.first)) >= 0 &&
                        c->find_track(rig::bone_key(pair.second)) >= 0) {
                        foot_info = std::string(pair.first) + "/" + pair.second;
                        break;
                    }
                }
                if (foot_info == "none" || !focus_hero.empty()) {
                    std::string leg_bones;
                    for (const auto& bn : c->skeleton->names) {
                        const std::string bl = lower_s(bn);
                        if (has_tok(bl, "foot") || has_tok(bl, "ankle") || has_tok(bl, "ball") ||
                            has_tok(bl, "toe") || has_tok(bl, "leg") || has_tok(bl, "paw") ||
                            has_tok(bl, "hoof") || has_tok(bl, "claw") || has_tok(bl, "knee") ||
                            has_tok(bl, "shin") || has_tok(bl, "pelvis") || has_tok(bl, "root") ||
                            has_tok(bl, "tail") || has_tok(bl, "wing") || has_tok(bl, "hip") ||
                            has_tok(bl, "calf") || has_tok(bl, "heel")) {
                            if (!leg_bones.empty())
                                leg_bones += ",";
                            leg_bones += bn;
                        }
                    }
                    if (!focus_hero.empty()) {
                        std::printf("  BONES(%s, %zu total): %s\n", dir.c_str(),
                                    c->skeleton->names.size(), leg_bones.c_str());
                    } else {
                        foot_info = "MISSING_STD [" + leg_bones.substr(0, 120) + "]";
                    }
                }
            }
            const std::string st = clean_stem(f.name);
            if (c->locomotion_default_tie)
                ++n_tie;
            switch (c->root_motion_source) {
                case vc::RootMotionSource::None:
                    ++n_none;
                    if (!c->additive && looks_loco(st) && !has_tok(st, "idle") &&
                        !has_tok(st, "center") && !has_tok(st, "turn") && !has_tok(st, "aim_") &&
                        !has_tok(st, "stop") && !has_tok(st, "start") && !has_tok(st, "transition") &&
                        !has_tok(st, "pose")) {
                        ++n_loco_none;
                        if (issues.size() < 12)
                            issues.push_back("NONE:" + f.name + " (dur=" + std::to_string(c->duration) + ")");
                    }
                    break;
                case vc::RootMotionSource::Native:
                    ++n_nat;
                    break;
                case vc::RootMotionSource::FootPlant:
                    ++n_foot;
                    break;
                case vc::RootMotionSource::VelocityFallback:
                    ++n_vel;
                    break;
            }
            if (c->locomotion_default_tie && (c->average_speed < 40.0f || c->average_speed > 650.0f)) {
                ++n_weird_spd;
                if (issues.size() < 12) {
                    char buf[256];
                    std::snprintf(buf, sizeof(buf), "SPD:%.1f(src=%d):%s",
                                  double(c->average_speed), int(c->root_motion_source),
                                  f.name.c_str());
                    issues.push_back(buf);
                }
            }
            if (st == "weapon_run_n" || st == "out_of_combat_run_n" || st == "item_run_n" ||
                st == "ability_run_n" || st == "run_n" || st == "weapon_walk_n" ||
                st == "weapon_crouch_run_n" || st == "slide_loop" || st == "ground_dash" ||
                st == "dash_ground" || !focus_hero.empty()) {
                if (!focus_hero.empty() && !looks_loco(st) && !c->has_root_motion)
                    continue;
                char buf[256];
                std::snprintf(buf, sizeof(buf), "%s[src=%d,tie=%d,spd=%.1f,dx=%.1f,dy=%.1f,dz=%.1f,dur=%.2f,add=%d]",
                              f.name.c_str(), int(c->root_motion_source),
                              int(c->locomotion_default_tie), double(c->average_speed),
                              double(c->root_total.position[0]), double(c->root_total.position[1]),
                              double(c->root_total.position[2]), double(c->duration),
                              int(c->additive));
                run_n_summary.push_back(buf);
            }
        }
        std::printf("HERO %-46s tot=%3d nat=%3d foot=%3d vel=%2d tie=%3d miss=%2d weird=%2d feet=%s\n",
                    dir.c_str(), n_total, n_nat, n_foot, n_vel, n_tie, n_loco_none, n_weird_spd,
                    foot_info.c_str());
        if (!focus_hero.empty()) {
            for (const auto& r : run_n_summary)
                std::printf("    %s\n", r.c_str());
        } else {
            for (const auto& r : run_n_summary)
                if (r.find("src=0") != std::string::npos || r.find("src=3") != std::string::npos ||
                    r.find("dx=-") != std::string::npos)
                    std::printf("    KEY: %s\n", r.c_str());
            for (const auto& is : issues)
                std::printf("    ! %s\n", is.c_str());
        }
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc >= 2 && std::string_view(argv[1]) == "--audit-roster") {
            audit_full_roster();
            return 0;
        }
        if (argc >= 2 && std::string_view(argv[1]) == "--audit-heroes") {
            audit_all_heroes(argc >= 3 ? std::string_view(argv[2]) : std::string_view{});
            return 0;
        }
        quantization();
        parsing();
        root_motion_flags();
        tied_motion_synthesis_and_sanitizer();
        interpolation_and_loops();
        additive();
        naming();
        folding();
        retargeting();
        corrupt();
        lru();
        index_cache();
        zero_alloc();
        installed_game();
    } catch (const std::exception& error) {
        std::cerr << "vnmclip_tests failed: " << error.what() << "\n";
        return 1;
    }
    std::cout << "vnmclip_tests passed\n";
    return 0;
}
