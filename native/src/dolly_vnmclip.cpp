// AnimGraph2 `.vnmclip_c` reader, track decoder, sampler and per-hero clip
// index. The format notes live in dolly_vnmclip.hpp.
#include "dolly_vnmclip.hpp"

#include "dolly_source2_kv3.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <thread>

namespace dolly::vnmclip {
namespace {

using rig::BoneTransform;
using rig::Quat;
namespace s2 = ::dolly::source2;

constexpr float kQuatMin = -0.70710678118654752440f;
constexpr float kQuatRange = 1.41421356237309504880f;
constexpr char kVariantMark[] = ".vnmclip+non_additive";
constexpr char kClipExt[] = ".vnmclip_c";

bool finite(float v) noexcept { return std::isfinite(v); }

bool finite(const BoneTransform& t) noexcept {
    return finite(t.position[0]) && finite(t.position[1]) && finite(t.position[2]) &&
           finite(t.scale) && finite(t.rotation.x) && finite(t.rotation.y) &&
           finite(t.rotation.z) && finite(t.rotation.w);
}

char lower(char c) noexcept { return c >= 'A' && c <= 'Z' ? char(c | 0x20) : c; }

std::string lowered(std::string_view s) {
    std::string out(s);
    for (char& c : out)
        c = lower(c);
    return out;
}

bool ends_with(std::string_view s, std::string_view tail) noexcept {
    return s.size() >= tail.size() && s.substr(s.size() - tail.size()) == tail;
}

bool starts_with(std::string_view s, std::string_view head) noexcept {
    return s.size() >= head.size() && s.substr(0, head.size()) == head;
}

bool contains(std::string_view s, std::string_view part) noexcept {
    return s.find(part) != std::string_view::npos;
}

std::uint64_t fnv64(const void* data, std::size_t size,
                    std::uint64_t hash = 14695981039346656037ull) noexcept {
    const auto* p = static_cast<const std::uint8_t*>(data);
    for (std::size_t i = 0; i < size; ++i) {
        hash ^= p[i];
        hash *= 1099511628211ull;
    }
    return hash;
}

std::uint64_t fnv64_text(std::string_view s, std::uint64_t hash) noexcept {
    hash = fnv64(s.data(), s.size(), hash);
    return fnv64("\0", 1, hash);
}

void set_error(std::string* error, std::string text) {
    if (error)
        *error = std::move(text);
}

// ----- quaternion and transform math ----------------------------------------------

float dot(const Quat& a, const Quat& b) noexcept {
    return a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
}

Quat normalized(const Quat& q) noexcept {
    const float length = std::sqrt(dot(q, q));
    if (!(length > 1e-12f))
        return Quat{};
    return {q.x / length, q.y / length, q.z / length, q.w / length};
}

// Shortest-path spherical interpolation; nlerp when nearly parallel.
Quat slerp(const Quat& a, Quat b, float t) noexcept {
    float cosine = dot(a, b);
    if (cosine < 0.0f) {
        b = {-b.x, -b.y, -b.z, -b.w};
        cosine = -cosine;
    }
    float wa = 1.0f - t, wb = t;
    if (cosine < 0.9995f) {
        const float angle = std::acos(std::min(1.0f, cosine));
        const float sine = std::sin(angle);
        wa = std::sin((1.0f - t) * angle) / sine;
        wb = std::sin(t * angle) / sine;
    }
    return normalized({a.x * wa + b.x * wb, a.y * wa + b.y * wb, a.z * wa + b.z * wb,
                       a.w * wa + b.w * wb});
}

BoneTransform blend(const BoneTransform& a, const BoneTransform& b, float t) noexcept {
    if (t <= 0.0f)
        return a;
    BoneTransform out;
    for (int i = 0; i < 3; ++i)
        out.position[i] = a.position[i] + (b.position[i] - a.position[i]) * t;
    out.scale = a.scale + (b.scale - a.scale) * t;
    out.rotation = slerp(a.rotation, b.rotation, t);
    return out;
}

BoneTransform inverse(const BoneTransform& t) noexcept {
    BoneTransform out;
    out.rotation = rig::quat_conjugate(normalized(t.rotation));
    out.scale = t.scale != 0.0f ? 1.0f / t.scale : 1.0f;
    float moved[3];
    rig::quat_rotate(out.rotation, t.position, moved);
    for (int i = 0; i < 3; ++i)
        out.position[i] = -moved[i] * out.scale;
    return out;
}

// `t` applied `count` times (negative counts apply the inverse).
BoneTransform power(BoneTransform t, long long count) noexcept {
    if (count < 0) {
        t = inverse(t);
        count = -count;
    }
    BoneTransform out{};
    while (count > 0) {
        if (count & 1)
            out = rig::concat(out, t);
        t = rig::concat(t, t);
        count >>= 1;
    }
    return out;
}

float length3(const float v[3]) noexcept {
    return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
}

// ----- KV3 field access -----------------------------------------------------------

bool read_float(const s2::Kv3& v, float& out) noexcept {
    switch (v.type) {
    case s2::Kv3::Type::Double:
    case s2::Kv3::Type::Int:
    case s2::Kv3::Type::UInt:
        out = float(v.number());
        return finite(out);
    default:
        return false;
    }
}

bool read_floats(const s2::Kv3& v, float* out, std::size_t count) noexcept {
    if (v.type != s2::Kv3::Type::Array || v.arr.size() != count)
        return false;
    for (std::size_t i = 0; i < count; ++i)
        if (!read_float(v.arr[i], out[i]))
            return false;
    return true;
}

bool read_bool(const s2::Kv3& v, bool& out) noexcept {
    if (v.type == s2::Kv3::Type::Bool) {
        out = v.b;
        return true;
    }
    if (v.type == s2::Kv3::Type::Int || v.type == s2::Kv3::Type::UInt) {
        out = v.integer() != 0;
        return true;
    }
    return false;
}

bool read_range(const s2::Kv3& v, QuantRange& out) noexcept {
    return v.type == s2::Kv3::Type::Object && read_float(v["m_flRangeStart"], out.start) &&
           read_float(v["m_flRangeLength"], out.length);
}

// [tx, ty, tz, scale, qx, qy, qz, qw].
bool read_transform(const s2::Kv3& v, BoneTransform& out) noexcept {
    float f[8];
    if (!read_floats(v, f, 8))
        return false;
    out.position[0] = f[0];
    out.position[1] = f[1];
    out.position[2] = f[2];
    out.scale = f[3];
    const Quat q{f[4], f[5], f[6], f[7]};
    const float length = std::sqrt(dot(q, q));
    if (!(length > 0.5f && length < 1.5f))
        return false;
    out.rotation = normalized(q);
    return finite(out);
}

// ----- compiled resource prefix (RERL) -----------------------------------------------

struct BlockRef {
    std::uint32_t offset = 0, size = 0;
};

std::uint32_t u32_at(const std::vector<std::uint8_t>& b, std::size_t at) noexcept {
    std::uint32_t v = 0;
    std::memcpy(&v, b.data() + at, 4);
    return v;
}

// The RERL block's place in a compiled resource whose first bytes are `head`.
bool find_rerl(const std::vector<std::uint8_t>& head, BlockRef& out) noexcept {
    if (head.size() < 16)
        return false;
    if ((u32_at(head, 4) & 0xFFFFu) != 12)
        return false;
    const std::size_t table = 8 + std::size_t(u32_at(head, 8));
    const std::uint32_t count = u32_at(head, 12);
    if (count > 1024)
        return false;
    for (std::uint32_t i = 0; i < count; ++i) {
        const std::size_t at = table + std::size_t(i) * 12;
        if (at + 12 > head.size())
            return false;
        if (std::memcmp(head.data() + at, "RERL", 4) == 0) {
            out.offset = std::uint32_t(at + 4 + u32_at(head, at + 4));
            out.size = u32_at(head, at + 8);
            return true;
        }
    }
    return false;
}

// Resource names listed by a RERL block (bytes = the block alone).
std::vector<std::string> rerl_names(const std::vector<std::uint8_t>& block) {
    std::vector<std::string> names;
    if (block.size() < 8)
        return names;
    const std::size_t list = 0 + std::size_t(u32_at(block, 0));
    const std::uint32_t count = u32_at(block, 4);
    for (std::uint32_t i = 0; i < count && i < 4096; ++i) {
        const std::size_t entry = list + std::size_t(i) * 16;
        if (entry + 16 > block.size())
            break;
        const std::size_t name = entry + 8 + std::size_t(u32_at(block, entry + 8));
        if (name >= block.size())
            continue;
        const auto* begin = block.data() + name;
        const auto* end = static_cast<const std::uint8_t*>(
            std::memchr(begin, 0, block.size() - name));
        if (!end)
            continue;
        names.emplace_back(reinterpret_cast<const char*>(begin), std::size_t(end - begin));
    }
    return names;
}

std::string first_skeleton(const std::vector<std::string>& names) {
    for (const auto& name : names)
        if (ends_with(lowered(name), ".vnmskel"))
            return lowered(name);
    return {};
}

}  // namespace

// ----- quantization ------------------------------------------------------------------

float decode_float(std::uint16_t value, const QuantRange& range) noexcept {
    return range.start + (float(value) / 65535.0f) * range.length;
}

std::uint16_t encode_float(float value, const QuantRange& range) noexcept {
    if (!(range.length > 0.0f) || !finite(value))
        return 0;
    const float unit = std::clamp((value - range.start) / range.length, 0.0f, 1.0f);
    return std::uint16_t(std::lround(unit * 65535.0f));
}

Quat decode_quat48(std::uint16_t a, std::uint16_t b, std::uint16_t c) noexcept {
    const unsigned largest = (unsigned(a >> 15) << 1) | unsigned(b >> 15);
    const float v0 = float(a & 0x7FFF) / 32767.0f * kQuatRange + kQuatMin;
    const float v1 = float(b & 0x7FFF) / 32767.0f * kQuatRange + kQuatMin;
    const float v2 = float(c & 0x7FFF) / 32767.0f * kQuatRange + kQuatMin;
    const float big = std::sqrt(std::max(0.0f, 1.0f - (v0 * v0 + v1 * v1 + v2 * v2)));
    Quat q;
    switch (largest) {
    case 0:
        q = {big, v0, v1, v2};
        break;
    case 1:
        q = {v0, big, v1, v2};
        break;
    case 2:
        q = {v0, v1, big, v2};
        break;
    default:
        q = {v0, v1, v2, big};
        break;
    }
    return normalized(q);
}

void encode_quat48(const Quat& input, std::uint16_t out[3]) noexcept {
    Quat q = normalized(input);
    const float c[4]{q.x, q.y, q.z, q.w};
    unsigned largest = 0;
    for (unsigned i = 1; i < 4; ++i)
        if (std::fabs(c[i]) > std::fabs(c[largest]))
            largest = i;
    const float sign = c[largest] < 0.0f ? -1.0f : 1.0f;
    std::uint16_t words[3]{};
    for (unsigned i = 0, k = 0; i < 4; ++i) {
        if (i == largest)
            continue;
        const float unit = std::clamp((c[i] * sign - kQuatMin) / kQuatRange, 0.0f, 1.0f);
        words[k++] = std::uint16_t(std::lround(unit * 32767.0f));
    }
    out[0] = std::uint16_t(words[0] | ((largest >> 1) << 15));
    out[1] = std::uint16_t(words[1] | ((largest & 1u) << 15));
    out[2] = words[2];
}

// ----- decoded clip --------------------------------------------------------------------

bool DecodedClip::valid() const noexcept {
    return frame_count > 0 && frame_offsets.size() == frame_count && !tracks.empty() &&
           track_keys.size() == tracks.size() && track_parents.size() == tracks.size() &&
           lookup.size() == tracks.size() && finite(duration) && duration >= 0.0f &&
           !root_motion.empty();
}

int DecodedClip::find_track(std::uint32_t key) const noexcept {
    const auto it = std::lower_bound(
        lookup.begin(), lookup.end(), key,
        [](const std::pair<std::uint32_t, std::uint32_t>& a, std::uint32_t k) { return a.first < k; });
    return it != lookup.end() && it->first == key ? int(it->second) : -1;
}

BoneTransform DecodedClip::frame_track(std::uint32_t frame, std::uint32_t track) const noexcept {
    const TrackSettings& s = tracks[track];
    BoneTransform out;
    const std::uint16_t* p =
        s.words() ? pose_data.data() + frame_offsets[frame] + s.read_offset : nullptr;
    if (!s.rotation_static) {
        out.rotation = decode_quat48(p[0], p[1], p[2]);
        p += 3;
    } else {
        out.rotation = s.constant_rotation;
    }
    if (!s.translation_static) {
        for (int i = 0; i < 3; ++i)
            out.position[i] = decode_float(p[i], s.translation[i]);
        p += 3;
    } else {
        for (int i = 0; i < 3; ++i)
            out.position[i] = s.translation[i].start;
    }
    out.scale = s.scale_static ? s.scale.start : decode_float(p[0], s.scale);
    return out;
}

namespace {

void frame_pair(const DecodedClip& clip, double t, std::uint32_t& f0, std::uint32_t& f1,
                float& alpha) noexcept {
    const std::uint32_t last = clip.frame_count - 1;
    if (last == 0 || !(clip.duration > 0.0f)) {
        f0 = f1 = 0;
        alpha = 0.0f;
        return;
    }
    const double f = std::clamp(t / double(clip.duration), 0.0, 1.0) * double(last);
    f0 = std::min(last, std::uint32_t(std::floor(f)));
    f1 = std::min(last, f0 + 1);
    alpha = float(f - double(f0));
}

}  // namespace

BoneTransform DecodedClip::root_motion_at(double time_s) const noexcept {
    if (root_motion.size() <= 1 || frame_count <= 1)
        return root_motion.empty() ? BoneTransform{} : root_motion.front();
    std::uint32_t f0, f1;
    float alpha;
    frame_pair(*this, time_s, f0, f1, alpha);
    return blend(root_motion[f0], root_motion[f1], alpha);
}

// ----- parsing ---------------------------------------------------------------------------

bool parse_clip_document(const s2::Kv3Doc& doc, DecodedClip& out, std::string* error) {
    const s2::Kv3& root = doc.root;
    if (root.type != s2::Kv3::Type::Object) {
        set_error(error, "clip DATA is not an object");
        return false;
    }
    out.skeleton_id = lowered(root["m_skeleton"].str());
    const std::int64_t frames = root["m_nNumFrames"].integer(-1);
    if (frames < 1 || frames > std::int64_t(kMaxFrames)) {
        set_error(error, "clip frame count out of range");
        return false;
    }
    out.frame_count = std::uint32_t(frames);
    if (!read_float(root["m_flDuration"], out.duration) || out.duration < 0.0f ||
        out.duration > 3600.0f) {
        set_error(error, "clip duration out of range");
        return false;
    }
    bool additive = false;
    read_bool(root["m_bIsAdditive"], additive);
    out.additive = additive;

    const s2::Kv3& settings = root["m_trackCompressionSettings"];
    if (settings.type != s2::Kv3::Type::Array || settings.arr.empty() ||
        settings.arr.size() > kMaxTracks) {
        set_error(error, "clip has no track settings");
        return false;
    }
    out.tracks.clear();
    out.tracks.reserve(settings.arr.size());
    std::uint32_t stride = 0;
    for (const s2::Kv3& item : settings.arr) {
        TrackSettings track;
        float rotation[4];
        double read_offset = item["m_nTrackReadOffset"].number(-1.0);
        if (!read_range(item["m_translationRangeX"], track.translation[0]) ||
            !read_range(item["m_translationRangeY"], track.translation[1]) ||
            !read_range(item["m_translationRangeZ"], track.translation[2]) ||
            !read_range(item["m_scaleRange"], track.scale) ||
            !read_floats(item["m_constantRotation"], rotation, 4) ||
            !read_bool(item["m_bIsRotationStatic"], track.rotation_static) ||
            !read_bool(item["m_bIsTranslationStatic"], track.translation_static) ||
            !read_bool(item["m_bIsScaleStatic"], track.scale_static) || read_offset < 0.0 ||
            read_offset > 1e7) {
            set_error(error, "malformed track settings");
            return false;
        }
        const Quat q{rotation[0], rotation[1], rotation[2], rotation[3]};
        const float length = std::sqrt(dot(q, q));
        if (track.rotation_static && !(length > 0.5f && length < 1.5f)) {
            set_error(error, "degenerate constant rotation");
            return false;
        }
        track.constant_rotation = normalized(q);
        track.read_offset = std::uint32_t(read_offset);
        if (track.words())
            stride = std::max(stride, track.read_offset + track.words());
        out.tracks.push_back(track);
    }

    const s2::Kv3& offsets = root["m_compressedPoseOffsets"];
    if (offsets.type != s2::Kv3::Type::Array || offsets.arr.size() != out.frame_count) {
        set_error(error, "frame offsets disagree with the frame count");
        return false;
    }
    const s2::Kv3& data = root["m_compressedPoseData"];
    const std::uint8_t* bytes = doc.blob_ptr(data);
    const std::size_t byte_count = bytes ? data.blob_length : 0;
    if (byte_count % 2) {
        set_error(error, "odd pose data length");
        return false;
    }
    out.pose_data.resize(byte_count / 2);
    if (byte_count)
        std::memcpy(out.pose_data.data(), bytes, byte_count);
    out.frame_offsets.resize(out.frame_count);
    for (std::uint32_t f = 0; f < out.frame_count; ++f) {
        const std::int64_t at = offsets.arr[f].integer(-1);
        if (at < 0 || std::uint64_t(at) + stride > out.pose_data.size()) {
            set_error(error, "frame data out of range");
            return false;
        }
        out.frame_offsets[f] = std::uint32_t(at);
    }

    const s2::Kv3& motion = root["m_rootMotion"];
    out.root_motion.clear();
    const s2::Kv3& transforms = motion["m_transforms"];
    if (transforms.type == s2::Kv3::Type::Array) {
        if (transforms.arr.size() > 1 && transforms.arr.size() != out.frame_count) {
            set_error(error, "root motion disagrees with the frame count");
            return false;
        }
        out.root_motion.reserve(transforms.arr.size());
        for (const s2::Kv3& item : transforms.arr) {
            BoneTransform t;
            if (!read_transform(item, t)) {
                set_error(error, "malformed root motion");
                return false;
            }
            out.root_motion.push_back(t);
        }
    }
    if (out.root_motion.empty())
        out.root_motion.push_back(BoneTransform{});
    out.root_total = BoneTransform{};
    // No (or an unreadable) m_totalDelta: the delta from first to last root
    // sample is the whole clip's travel, so a looping clip still carries on each lap.
    if (motion["m_totalDelta"].is_null() || !read_transform(motion["m_totalDelta"], out.root_total))
        out.root_total = rig::concat(out.root_motion.back(), inverse(out.root_motion.front()));
    out.average_speed = 0.0f;
    out.average_turn_rate = 0.0f;
    read_float(motion["m_flAverageLinearVelocity"], out.average_speed);
    read_float(motion["m_flAverageAngularVelocityRadians"], out.average_turn_rate);
    out.has_root_motion = false;
    if (out.root_motion.size() > 1) {
        const BoneTransform& first = out.root_motion.front();
        float reach = 0.0f;
        for (const BoneTransform& t : out.root_motion) {
            const float dx = t.position[0] - first.position[0];
            const float dy = t.position[1] - first.position[1];
            reach = std::max(reach, dx * dx + dy * dy);
        }
        out.has_root_motion = reach > 1.0f;
    }
    if (std::isfinite(out.average_speed) && std::fabs(out.average_speed) > 1.0f)
        out.has_root_motion = true;

    // Every frame of every animated track must decode to finite numbers.
    for (std::uint32_t f = 0; f < out.frame_count; ++f)
        for (std::uint32_t t = 0; t < out.tracks.size(); ++t)
            if (out.tracks[t].words() && !finite(out.frame_track(f, t))) {
                set_error(error, "non-finite track data");
                return false;
            }
    for (const auto& t : out.tracks)
        if (!finite(t.constant_rotation.x) || !finite(t.scale.start))
        {
            set_error(error, "non-finite track data");
            return false;
        }
    return true;
}

bool parse_clip(const std::uint8_t* data, std::size_t size, DecodedClip& out,
                std::string* error) {
    try {
        s2::CompiledResource resource(std::vector<std::uint8_t>(data, data + size));
        const auto* block = resource.find_block("DATA");
        if (!block) {
            set_error(error, "clip has no DATA block");
            return false;
        }
        const s2::Kv3Doc doc = resource.decode_kv3_block(*block);
        return parse_clip_document(doc, out, error);
    } catch (const std::exception& e) {
        set_error(error, e.what());
        return false;
    }
}

bool parse_skeleton(const std::uint8_t* data, std::size_t size, std::string& id,
                    rig::Skeleton& out, std::string* error) {
    try {
        s2::CompiledResource resource(std::vector<std::uint8_t>(data, data + size));
        const auto* block = resource.find_block("DATA");
        if (!block) {
            set_error(error, "skeleton has no DATA block");
            return false;
        }
        const s2::Kv3Doc doc = resource.decode_kv3_block(*block);
        const s2::Kv3& root = doc.root;
        id = lowered(root["m_ID"].str());
        const auto& names = root["m_boneIDs"].arr;
        const auto& parents = root["m_parentIndices"].arr;
        const auto& pose = root["m_parentSpaceReferencePose"].arr;
        if (names.empty() || names.size() > rig::kMaxBones || parents.size() != names.size() ||
            pose.size() != names.size()) {
            set_error(error, "skeleton arrays disagree");
            return false;
        }
        rig::Skeleton skeleton;
        skeleton.names.reserve(names.size());
        for (std::size_t i = 0; i < names.size(); ++i) {
            const std::int64_t parent = parents[i].integer(-2);
            BoneTransform t;
            if (names[i].type != s2::Kv3::Type::String || parent < -1 ||
                parent >= std::int64_t(i) || !read_transform(pose[i], t)) {
                set_error(error, "malformed skeleton bone");
                return false;
            }
            skeleton.names.push_back(names[i].str());
            skeleton.parents.push_back(std::int16_t(parent));
            skeleton.bind_local.push_back(t);
        }
        out = std::move(skeleton);
        return true;
    } catch (const std::exception& e) {
        set_error(error, e.what());
        return false;
    }
}

bool bind_skeleton(DecodedClip& clip, std::shared_ptr<const rig::Skeleton> skeleton,
                   std::string* error) {
    if (!skeleton || skeleton->size() != clip.tracks.size() ||
        skeleton->parents.size() != skeleton->size()) {
        set_error(error, "skeleton bone count differs from the clip's tracks");
        return false;
    }
    clip.track_keys.resize(clip.tracks.size());
    clip.track_parents.assign(skeleton->parents.begin(), skeleton->parents.end());
    clip.lookup.clear();
    for (std::uint32_t t = 0; t < clip.tracks.size(); ++t) {
        clip.track_keys[t] = rig::bone_key(skeleton->names[t]);
        clip.lookup.emplace_back(clip.track_keys[t], t);
    }
    // Duplicate names keep their first track.
    std::stable_sort(clip.lookup.begin(), clip.lookup.end(),
                     [](const auto& a, const auto& b) { return a.first < b.first; });
    clip.skeleton = std::move(skeleton);
    clip.seamless = false;
    if (clip.frame_count > 2) {
        bool same = true;
        const std::uint32_t last = clip.frame_count - 1;
        for (std::uint32_t t = 0; t < clip.tracks.size() && same; ++t) {
            if (!clip.tracks[t].words())
                continue;
            const BoneTransform a = clip.frame_track(0, t), b = clip.frame_track(last, t);
            const float d = std::fabs(dot(a.rotation, b.rotation));
            for (int i = 0; i < 3; ++i)
                same &= std::fabs(a.position[i] - b.position[i]) < 0.05f;
            same &= d > 0.9999f && std::fabs(a.scale - b.scale) < 1e-3f;
        }
        clip.seamless = same;
    }
    return true;
}

// ----- sampling -------------------------------------------------------------------------

double clip_time(const DecodedClip& clip, double time_s, bool loop) noexcept {
    const double duration = clip.duration;
    if (!(duration > 0.0) || clip.frame_count <= 1 || !std::isfinite(time_s))
        return 0.0;
    if (!loop)
        return std::clamp(time_s, 0.0, duration);
    double t = std::fmod(time_s, duration);
    if (t < 0.0)
        t += duration;
    return t >= duration ? 0.0 : t;
}

namespace {

// Share of matched bones whose clip reference offset has the target's length:
// the same character (bind or idle) scores ~1, another one far less.
template <class TrackOf>
bool same_proportions(const DecodedClip& clip, const rig::Skeleton& target,
                      TrackOf&& track_of) noexcept {
    if (!clip.skeleton)
        return true;
    std::size_t matched = 0, agree = 0;
    for (std::size_t i = 0; i < target.size(); ++i) {
        const int track = track_of(i);
        if (track < 0)
            continue;
        ++matched;
        const float a = length3(target.bind_local[i].position);
        const float b = length3(clip.skeleton->bind_local[std::size_t(track)].position);
        agree += std::fabs(a - b) <= std::max(0.05f, 0.02f * std::max(a, b));
    }
    return matched == 0 || agree * 10 >= matched * 8;
}

// Root-child offsets scale with the skeletons' proportions (pelvis height).
float offset_scale(const DecodedClip& clip, std::size_t track, const BoneTransform& target) {
    if (!clip.skeleton)
        return 1.0f;
    const int parent = clip.track_parents[track];
    if (parent >= 0 && clip.track_parents[std::size_t(parent)] >= 0)
        return 0.0f;  // deeper bones keep the target's own offsets
    if (parent < 0)
        return 1.0f;  // a root bone carries the clip's motion
    const float a = length3(target.position);
    const float b = length3(clip.skeleton->bind_local[track].position);
    if (!(b > 1e-3f) || !(a > 1e-3f))
        return 1.0f;
    return std::clamp(a / b, 0.25f, 4.0f);
}

// Additive clips are deltas on top of the base pose (the AnimGraph2 additive
// blend): rotation base * delta, translation base + delta, scale base + delta
// (an additive clip stores a zero scale delta). Shipping clips usually carry a
// ready "+non_additive" variant, which the index plays instead.
BoneTransform apply_additive(const BoneTransform& base, const BoneTransform& delta) noexcept {
    BoneTransform out;
    out.rotation = normalized(rig::quat_multiply(base.rotation, delta.rotation));
    for (int i = 0; i < 3; ++i)
        out.position[i] = base.position[i] + delta.position[i];
    out.scale = base.scale + delta.scale;
    return out;
}

// A root the clip does not drive (a model's cloth sheet roots) follows the
// first driven root rigidly, so with In place off it travels with the body
// instead of staying at the origin.
template <class TrackOf>
void carry_undriven_roots(const DecodedClip& clip, const rig::Skeleton& base, BoneTransform* out,
                          TrackOf&& track_of, bool use_target_rest = false) noexcept {
    std::size_t driven = base.size();
    for (std::size_t i = 0; i < base.size() && driven == base.size(); ++i)
        if ((i >= base.parents.size() || base.parents[i] < 0) && track_of(i) >= 0)
            driven = i;
    if (driven >= base.size())
        return;
    // Carried by the clip's motion away from that root's rest in the clip's
    // own skeleton when the root is a clip root too: a model skeleton may
    // store root_motion turned (Deadlock's keep it a third of a turn about
    // (1, 1, 1) while the clip's is identity), and that turn must not swing
    // the cloth roots off the body. Retargeted sampling already outputs
    // `out[driven]` in the target model skeleton's bind frame, so it always
    // uses `base.bind_local[driven]` (`use_target_rest == true`).
    BoneTransform rest = base.bind_local[driven];
    const int tr = track_of(driven);
    if (!use_target_rest && !clip.additive && clip.skeleton && tr >= 0 &&
        std::size_t(tr) < clip.skeleton->bind_local.size() &&
        clip.track_parents[std::size_t(tr)] < 0)
        rest = clip.skeleton->bind_local[std::size_t(tr)];
    const BoneTransform carry = rig::concat(out[driven], inverse(rest));
    for (std::size_t i = 0; i < base.size(); ++i)
        if ((i >= base.parents.size() || base.parents[i] < 0) && track_of(i) < 0) {
            const BoneTransform s = rig::concat(carry, base.bind_local[i]);
            out[i] = finite(s) ? s : base.bind_local[i];
        }
}

// Per-thread scratch for cross-character sampling: model-space transforms
// of the clip's skeleton (bind, this frame, its first frame) and of the
// target (bind, this frame). Static storage, so sampling never allocates.
struct RetargetScratch {
    std::array<BoneTransform, rig::kMaxBones> source_bind, source_anim, source_first;
    std::array<BoneTransform, rig::kMaxBones> target_bind, target_anim;
};
RetargetScratch& retarget_scratch() noexcept {
    thread_local RetargetScratch scratch;
    return scratch;
}

// Model-space transforms of `skeleton`'s bind pose; false unless every
// parent precedes its child.
bool bind_model(const rig::Skeleton& skeleton, BoneTransform* out) noexcept {
    if (skeleton.size() > rig::kMaxBones || skeleton.parents.size() != skeleton.size() ||
        skeleton.bind_local.size() != skeleton.size())
        return false;
    for (std::size_t i = 0; i < skeleton.size(); ++i) {
        const int parent = skeleton.parents[i];
        if (parent >= int(i))
            return false;
        out[i] = parent < 0 ? skeleton.bind_local[i]
                            : rig::concat(out[std::size_t(parent)], skeleton.bind_local[i]);
    }
    return true;
}

// The pelvis height ratio target / clip skeleton (bind, model space), kept
// within [0.4, 2.5]; 1 when either has no pelvis.
template <class TrackOf>
float pelvis_ratio(const DecodedClip& clip, const rig::Skeleton& base,
                   const BoneTransform* source_bind, const BoneTransform* target_bind,
                   TrackOf&& track_of) noexcept {
    const std::uint32_t key = rig::bone_key("pelvis");
    for (std::size_t i = 0; i < base.size(); ++i) {
        if (rig::bone_key(base.names[i]) != key)
            continue;
        const int tr = track_of(i);
        if (tr < 0)
            return 1.0f;
        const float a = target_bind[i].position[2];
        const float b = source_bind[std::size_t(tr)].position[2];
        if (!(a > 1.0f) || !(b > 1.0f))
            return 1.0f;
        return std::clamp(a / b, 0.4f, 2.5f);
    }
    (void)clip;
    return 1.0f;
}

// A clip on another character: model-space bind-delta retargeting. Each
// matched bone takes the clip's model-space turn away from the clip
// skeleton's bind (D = anim * inverse(bind)) on top of the target's own
// model-space bind rotation, so two skeletons whose bones point or roll
// differently (another bind pose, extra spine or collar bones between)
// still aim every limb the way the clip does. Unmatched bones keep the
// base and carry their parents' turn to matched descendants. Translations:
// a root and a root's child (the pelvis) take the clip's model-space
// displacement from its bind, scaled by the pelvis height ratio; every other
// bone keeps the target's own offset, so no joint is stretched. An additive
// clip turns its local deltas into the target's bind frames. False (caller
// falls back) when a skeleton's parents do not precede their children.
template <class TrackOf>
bool sample_retarget(const DecodedClip& clip, const rig::Skeleton& base,
                     const BoneTransform* target_bind_in, double time_s, bool loop, bool in_place,
                     BoneTransform* out, TrackOf&& track_of) noexcept {
    const rig::Skeleton& source = *clip.skeleton;
    const std::size_t tracks = clip.tracks.size();
    if (tracks > rig::kMaxBones || base.size() > rig::kMaxBones || source.size() != tracks ||
        clip.track_parents.size() != tracks || base.parents.size() != base.size() ||
        base.names.size() != base.size())
        return false;
    RetargetScratch& scratch = retarget_scratch();
    BoneTransform* source_bind = scratch.source_bind.data();
    BoneTransform* source_anim = scratch.source_anim.data();
    BoneTransform* source_first = scratch.source_first.data();
    BoneTransform* target_anim = scratch.target_anim.data();
    if (!bind_model(source, source_bind))
        return false;
    const BoneTransform* target_bind = target_bind_in;
    if (!target_bind) {
        if (!bind_model(base, scratch.target_bind.data()))
            return false;
        target_bind = scratch.target_bind.data();
    }
    for (std::size_t i = 0; i < base.size(); ++i)
        if (base.parents[i] >= int(i))
            return false;
    const double t = clip_time(clip, time_s, loop);
    std::uint32_t f0, f1;
    float alpha;
    frame_pair(clip, t, f0, f1, alpha);
    const BoneTransform motion = root_motion(clip, time_s, loop, in_place);
    // The clip skeleton's pose this frame (and its first frame, for In place).
    auto pose_at = [&](std::uint32_t a, std::uint32_t b, float mix, BoneTransform* model) {
        for (std::size_t tr = 0; tr < tracks; ++tr) {
            BoneTransform local = blend(clip.frame_track(a, std::uint32_t(tr)),
                                        clip.frame_track(b, std::uint32_t(tr)), mix);
            if (clip.additive)
                local = apply_additive(source.bind_local[tr], local);
            const int parent = clip.track_parents[tr];
            if (parent >= int(tr))
                return false;
            model[tr] = parent < 0 ? local : rig::concat(model[std::size_t(parent)], local);
        }
        return true;
    };
    if (!pose_at(f0, f1, alpha, source_anim))
        return false;
    if (in_place && !pose_at(0, 0, 0.0f, source_first))
        return false;
    const float ratio = pelvis_ratio(clip, base, source_bind, target_bind, track_of);
    auto carries = [&](std::size_t i, std::uint32_t tr) {
        const int parent = clip.track_parents[tr];
        return base.parents[i] < 0 || parent < 0 || clip.track_parents[std::size_t(parent)] < 0;
    };
    for (std::size_t i = 0; i < base.size(); ++i) {
        const BoneTransform& b = base.bind_local[i];
        const int parent = base.parents[i];
        const BoneTransform parent_anim = parent >= 0 ? target_anim[parent] : BoneTransform{};
        const int track = track_of(i);
        if (track < 0) {
            out[i] = b;
            target_anim[i] = parent >= 0 ? rig::concat(parent_anim, b) : b;
            continue;
        }
        const auto tr = std::uint32_t(track);
        const Quat source_rest = normalized(source_bind[tr].rotation);
        const Quat target_rest = normalized(target_bind[i].rotation);
        if (clip.additive) {
            // The local delta, carried from the clip bone's bind frame into
            // the target bone's: conj(T) * S * delta * conj(S) * T.
            // `delta.position` lives in the parent bone's bind space, not the
            // child bone's own space.
            const BoneTransform delta = blend(clip.frame_track(f0, tr), clip.frame_track(f1, tr), alpha);
            const Quat bridge = normalized(rig::quat_multiply(rig::quat_conjugate(target_rest), source_rest));
            const Quat turned = normalized(rig::quat_multiply(
                bridge, rig::quat_multiply(delta.rotation, rig::quat_conjugate(bridge))));
            BoneTransform s = b;
            s.rotation = normalized(rig::quat_multiply(b.rotation, turned));
            if (carries(i, tr)) {
                const int src_parent = clip.track_parents[tr];
                const Quat src_parent_rest =
                    src_parent >= 0 ? normalized(source_bind[std::size_t(src_parent)].rotation) : Quat{};
                const Quat tgt_parent_rest =
                    parent >= 0 ? normalized(target_bind[std::size_t(parent)].rotation) : Quat{};
                const Quat pos_bridge =
                    normalized(rig::quat_multiply(rig::quat_conjugate(tgt_parent_rest), src_parent_rest));
                float moved[3];
                rig::quat_rotate(pos_bridge, delta.position, moved);
                for (int k = 0; k < 3; ++k)
                    s.position[k] = b.position[k] + moved[k] * ratio;
            }
            if (parent < 0) {
                if (in_place && clip.track_parents[tr] < 0) {
                    const BoneTransform first_delta = clip.frame_track(0, tr);
                    for (int k = 0; k < 2; ++k)
                        s.position[k] = b.position[k] + first_delta.position[k] * ratio;
                }
                s = rig::concat(motion, s);
            }
            out[i] = finite(s) ? s : b;
            target_anim[i] = parent >= 0 ? rig::concat(parent_anim, out[i]) : out[i];
            continue;
        }
        // Model-space target: the clip's turn from its bind on the target's bind.
        BoneTransform model;
        const Quat turn = rig::quat_multiply(normalized(source_anim[tr].rotation),
                                             rig::quat_conjugate(source_rest));
        model.rotation = normalized(rig::quat_multiply(turn, target_rest));
        model.scale = (parent >= 0 ? parent_anim.scale : 1.0f) * b.scale;
        if (carries(i, tr)) {
            for (int k = 0; k < 3; ++k)
                model.position[k] =
                    target_bind[i].position[k] +
                    (source_anim[tr].position[k] - source_bind[tr].position[k]) * ratio;
        } else {
            const BoneTransform placed = parent >= 0 ? rig::concat(parent_anim, b) : b;
            for (int k = 0; k < 3; ++k)
                model.position[k] = placed.position[k];
        }
        target_anim[i] = model;
        BoneTransform s;
        if (parent < 0) {
            s = model;
            s.scale = b.scale;
            if (in_place && clip.track_parents[tr] < 0) {
                // A travelling clip root holds its first ground position
                // (height and turn stay); the pelvis keeps its own sway.
                for (int k = 0; k < 2; ++k)
                    s.position[k] =
                        target_bind[i].position[k] +
                        (source_first[tr].position[k] - source_bind[tr].position[k]) * ratio;
            }
            s = rig::concat(motion, s);
        } else {
            s = rig::concat(inverse(parent_anim), model);
            s.scale = b.scale;
            if (!carries(i, tr))
                for (int k = 0; k < 3; ++k)
                    s.position[k] = b.position[k];  // exactly the target's offset
        }
        out[i] = finite(s) ? s : b;
    }
    carry_undriven_roots(clip, base, out, track_of, /*use_target_rest=*/true);
    return true;
}

template <class TrackOf, class ScaleOf>
bool sample_impl(const DecodedClip& clip, const rig::Skeleton& base, double time_s, bool loop,
                 bool in_place, BoneTransform* out, std::size_t out_count, TrackOf&& track_of,
                 ScaleOf&& scale_of, bool retarget = false,
                 const BoneTransform* target_bind = nullptr) noexcept {
    if (retarget && clip.valid() && out && out_count >= base.size() &&
        base.bind_local.size() == base.size() && std::isfinite(time_s) && clip.skeleton &&
        sample_retarget(clip, base, target_bind, time_s, loop, in_place, out, track_of))
        return true;
    if (!clip.valid() || !out || out_count < base.size() ||
        base.bind_local.size() != base.size() || !std::isfinite(time_s))
        return false;
    const double t = clip_time(clip, time_s, loop);
    std::uint32_t f0, f1;
    float alpha;
    frame_pair(clip, t, f0, f1, alpha);
    const BoneTransform motion = root_motion(clip, time_s, loop, in_place);
    // A target root takes its track in the clip's model space (Deadlock's model
    // skeletons root the pelvis, their clip skeletons hang it off root_motion),
    // then the root motion.
    const auto model_track = [&](std::uint32_t frame_a, std::uint32_t frame_b, float mix,
                                 std::uint32_t track) noexcept {
        BoneTransform s = blend(clip.frame_track(frame_a, track), clip.frame_track(frame_b, track),
                                mix);
        for (int parent = clip.track_parents[track], depth = 0; parent >= 0 && depth < 64;
             parent = clip.track_parents[std::size_t(parent)], ++depth) {
            const auto p = std::uint32_t(parent);
            s = rig::concat(blend(clip.frame_track(frame_a, p), clip.frame_track(frame_b, p), mix),
                            s);
        }
        return s;
    };
    for (std::size_t i = 0; i < base.size(); ++i) {
        const BoneTransform& b = base.bind_local[i];
        const int track = track_of(i);
        if (track < 0) {
            out[i] = b;
            continue;
        }
        const auto tr = std::uint32_t(track);
        const bool root = i >= base.parents.size() || base.parents[i] < 0;
        BoneTransform s = root ? model_track(f0, f1, alpha, tr)
                               : blend(clip.frame_track(f0, tr), clip.frame_track(f1, tr), alpha);
        if (clip.additive) {
            s = apply_additive(b, s);
        } else {
            float scale = scale_of(i);
            if (root && scale <= 0.0f)
                scale = 1.0f;
            if (scale <= 0.0f) {
                for (int k = 0; k < 3; ++k)
                    s.position[k] = b.position[k];
                s.scale = b.scale;
            } else if (scale != 1.0f) {
                for (float& p : s.position)
                    p *= scale;
            }
        }
        if (root) {
            if (in_place && clip.track_parents[tr] < 0) {
                // A travelling clip root holds its first ground position (height
                // and turn stay); the pelvis keeps its own sway.
                const BoneTransform first = model_track(0, 0, 0.0f, tr);
                const float scale = clip.additive ? 1.0f : std::max(scale_of(i), 0.0f);
                const float k = scale > 0.0f ? scale : 1.0f;
                s.position[0] = first.position[0] * k;
                s.position[1] = first.position[1] * k;
            }
            s = rig::concat(motion, s);
        }
        out[i] = finite(s) ? s : b;
    }
    carry_undriven_roots(clip, base, out, track_of, /*use_target_rest=*/false);
    return true;
}

}  // namespace

BoneTransform root_motion(const DecodedClip& clip, double time_s, bool loop,
                          bool in_place) noexcept {
    if (!clip.valid() || !std::isfinite(time_s))
        return BoneTransform{};
    // Root motion for this time, carried over whole loops unless in place.
    BoneTransform motion = clip.root_motion_at(clip_time(clip, time_s, loop));
    if (in_place) {
        const BoneTransform first = clip.root_motion.front();
        motion.position[0] = first.position[0];
        motion.position[1] = first.position[1];
    } else if (loop && clip.duration > 0.0f && clip.frame_count > 1) {
        const double loops = std::floor(time_s / double(clip.duration));
        if (std::fabs(loops) >= 1.0)
            motion = rig::concat(
                power(clip.root_total, (long long)std::clamp(loops, -1e6, 1e6)), motion);
    }
    return motion;
}

bool make_binding(const DecodedClip& clip, const rig::Skeleton& target, ClipBinding& out) {
    out.track.assign(target.size(), -1);
    out.offset_scale.assign(target.size(), 1.0f);
    out.matched = 0;
    if (clip.lookup.size() != clip.tracks.size() || target.bind_local.size() != target.size())
        return false;
    for (std::size_t i = 0; i < target.size(); ++i) {
        out.track[i] = clip.find_track(rig::bone_key(target.names[i]));
        out.matched += out.track[i] >= 0;
    }
    out.same_skeleton =
        same_proportions(clip, target, [&](std::size_t i) { return out.track[i]; });
    out.target_bind.clear();
    if (!out.same_skeleton) {
        for (std::size_t i = 0; i < target.size(); ++i)
            if (out.track[i] >= 0)
                out.offset_scale[i] =
                    offset_scale(clip, std::size_t(out.track[i]), target.bind_local[i]);
        // The target's model-space bind for model-space retargeting.
        if (clip.skeleton && target.size() <= rig::kMaxBones) {
            out.target_bind.resize(target.size());
            if (!bind_model(target, out.target_bind.data()))
                out.target_bind.clear();
        }
    }
    return out.matched > 0;
}

bool sample_clip(const DecodedClip& clip, const ClipBinding& binding, const rig::Skeleton& base,
                 double time_s, bool loop, bool in_place, BoneTransform* out,
                 std::size_t out_count) noexcept {
    if (binding.track.size() != base.size() || binding.offset_scale.size() != base.size())
        return false;
    for (const std::int32_t track : binding.track)
        if (track >= std::int32_t(clip.tracks.size()))
            return false;
    // A retargeted binding carries its target's bind; a base of another size
    // than that bind (never in practice) measures its own.
    const bool retarget = !binding.same_skeleton && clip.skeleton != nullptr;
    const BoneTransform* target_bind =
        binding.target_bind.size() == base.size() ? binding.target_bind.data() : nullptr;
    return sample_impl(
        clip, base, time_s, loop, in_place, out, out_count,
        [&](std::size_t i) { return int(binding.track[i]); },
        [&](std::size_t i) { return binding.offset_scale[i]; }, retarget, target_bind);
}

bool sample_clip(const DecodedClip& clip, const rig::Skeleton& base, double time_s, bool loop,
                 bool in_place, BoneTransform* out, std::size_t out_count) noexcept {
    if (base.names.size() != base.size())
        return false;
    const auto track_of = [&](std::size_t i) {
        return clip.find_track(rig::bone_key(base.names[i]));
    };
    const bool same = same_proportions(clip, base, track_of);
    return sample_impl(
        clip, base, time_s, loop, in_place, out, out_count, track_of,
        [&](std::size_t i) {
            if (same)
                return 1.0f;
            const int track = track_of(i);
            return track < 0 ? 1.0f : offset_scale(clip, std::size_t(track), base.bind_local[i]);
        },
        !same && clip.skeleton != nullptr);
}

bool sample_clip(const DecodedClip& clip, const rig::Skeleton& base, double time_s, bool loop,
                 bool in_place, std::vector<BoneTransform>& out) {
    if (out.size() < base.size())
        out.resize(base.size());
    return sample_clip(clip, base, time_s, loop, in_place, out.data(), out.size());
}

bool sample_clip(const DecodedClip& clip, const ClipBinding& binding, const rig::Skeleton& base,
                 const SessionClock& clock, bool in_place, BoneTransform* out,
                 std::size_t out_count) noexcept {
    return sample_clip(clip, binding, base, clock.time_s, clock.loop, in_place, out, out_count);
}

// ----- naming and catalog ------------------------------------------------------------------

const char* category_label(Category category) noexcept {
    switch (category) {
    case Category::Idle:
        return "Idle";
    case Category::Move:
        return "Move";
    case Category::Combat:
        return "Combat";
    case Category::Ability:
        return "Ability";
    case Category::Melee:
        return "Melee";
    case Category::HideoutUi:
        return "Hideout / UI";
    default:
        return "Other";
    }
}

Category classify_category(std::string_view input) noexcept {
    char buffer[160];
    const std::size_t n = std::min(input.size(), sizeof(buffer));
    for (std::size_t i = 0; i < n; ++i)
        buffer[i] = lower(input[i]);
    const std::string_view s(buffer, n);
    const auto any = [&](std::initializer_list<std::string_view> parts) {
        for (auto part : parts)
            if (contains(s, part))
                return true;
        return false;
    };
    const auto starts = [&](std::initializer_list<std::string_view> heads) {
        for (auto head : heads)
            if (starts_with(s, head))
                return true;
        return false;
    };
    if (starts({"hideout", "ui_", "shop", "respawn", "lobby", "menu", "portrait", "emote",
                "taunt", "victory", "defeat", "intro_"}) ||
        any({"_ui_", "hero_select", "hero_info", "shopping", "hideout"}))
        return Category::HideoutUi;
    if (any({"melee", "parry", "punch", "heavy_hit", "light_hit"}))
        return Category::Melee;
    if (any({"ability", "cast", "ultimate", "_ult", "ult_", "channel", "spell"}))
        return Category::Ability;
    if (any({"shoot", "reload", "aim", "fire", "flinch", "death", "die_", "dying", "knockdown",
             "hit_react", "stagger", "stun", "recoil", "weapon_swap", "deploy", "attack",
             "throw", "grenade"}))
        return Category::Combat;
    if (any({"run", "walk", "sprint", "jump", "land", "slide", "dash", "mantle", "climb",
             "turn_", "strafe", "zipline", "in_air", "fall", "lean", "wall_", "rope", "lift",
             "stop", "move", "loco", "fly", "glide", "swim", "crawl", "step"}))
        return Category::Move;
    if (any({"idle", "stand", "pose", "breath", "sleep", "sit", "crouch"}))
        return Category::Idle;
    return Category::Other;
}

std::string display_name(std::string_view stem) {
    // Words split on '_', '-' and spaces; compass headings and "ui" stay upper case.
    std::string out;
    out.reserve(stem.size());
    std::size_t at = 0;
    while (at < stem.size()) {
        std::size_t end = at;
        while (end < stem.size() && stem[end] != '_' && stem[end] != '-' && stem[end] != ' ')
            ++end;
        if (end > at) {
            const std::string word = lowered(stem.substr(at, end - at));
            if (!out.empty())
                out.push_back(' ');
            static constexpr std::string_view kUpper[]{"n", "ne", "nw", "s", "se", "sw",
                                                       "e", "w",  "ui", "fx"};
            bool upper = false;
            for (auto u : kUpper)
                upper |= word == u;
            for (std::size_t i = 0; i < word.size(); ++i) {
                char c = word[i];
                if ((upper || i == 0) && c >= 'a' && c <= 'z')
                    c = char(c - 32);
                out.push_back(c);
            }
        }
        at = end + 1;
    }
    return out;
}

std::uint32_t clip_id(std::string_view path) noexcept {
    std::uint32_t hash = 2166136261u;
    for (char c : path) {
        hash ^= std::uint8_t(lower(c));
        hash *= 16777619u;
    }
    return hash;
}

bool is_non_additive_variant(std::string_view path) noexcept {
    return contains(lowered(path), kVariantMark);
}

std::string base_clip_path(std::string_view path) {
    const std::string low = lowered(path);
    const std::size_t at = low.find(kVariantMark);
    if (at == std::string::npos)
        return std::string(path);
    return std::string(path.substr(0, at)) + kClipExt;
}

std::string clip_stem(std::string_view path) {
    std::string_view name = path;
    const std::size_t slash = name.find_last_of("/\\");
    if (slash != std::string_view::npos)
        name = name.substr(slash + 1);
    const std::size_t dot = name.find('.');
    return std::string(dot == std::string_view::npos ? name : name.substr(0, dot));
}

bool loops_by_name(std::string_view input) noexcept {
    const std::string s = lowered(input);
    for (auto stop : {"_start", "_end", "_stop", "_to_", "getup", "impact", "intro", "outro",
                      "_enter", "_exit", "transition"})
        if (contains(s, stop))
            return false;
    for (auto loop : {"idle", "loop", "run", "walk", "sprint", "hover", "cycle", "breath"})
        if (contains(s, loop))
            return true;
    return false;
}

std::vector<ClipEntry> fold_non_additive(std::vector<ClipEntry> raw) {
    std::map<std::string, std::size_t> visible;
    std::vector<ClipEntry> out;
    out.reserve(raw.size());
    for (auto& entry : raw)
        if (!is_non_additive_variant(entry.path)) {
            visible.emplace(lowered(entry.path), out.size());
            out.push_back(std::move(entry));
        }
    for (auto& entry : raw) {
        if (entry.path.empty() || !is_non_additive_variant(entry.path))
            continue;
        const auto it = visible.find(lowered(base_clip_path(entry.path)));
        if (it == visible.end()) {
            out.push_back(std::move(entry));  // an orphan variant stays playable
            continue;
        }
        ClipEntry& base = out[it->second];
        base.has_non_additive = true;
        if (base.additive)
            base.play_path = entry.path;
    }
    for (auto& entry : out) {
        if (entry.play_path.empty())
            entry.play_path = entry.path;
        if (entry.stem.empty())
            entry.stem = clip_stem(entry.path);
        if (entry.name.empty())
            entry.name = display_name(entry.stem);
        entry.id = clip_id(entry.path);
        entry.category = classify_category(entry.stem);
        entry.looping = loops_by_name(entry.stem) && entry.frames > 1;
    }
    std::stable_sort(out.begin(), out.end(), [](const ClipEntry& a, const ClipEntry& b) {
        if (a.category != b.category)
            return a.category < b.category;
        return a.name < b.name;
    });
    return out;
}

const ClipEntry* ClipIndex::find(std::uint32_t id) const noexcept {
    for (const auto& entry : clips)
        if (entry.id == id)
            return &entry;
    return nullptr;
}

// ----- library ------------------------------------------------------------------------------

struct ClipLibrary::Impl {
    std::unique_ptr<s2::VpkReader> vpk;
    std::unordered_map<std::string, std::vector<File>> dirs;
    std::size_t clip_count = 0;
    std::uint64_t fingerprint = 0;
    double open_ms = 0.0;
    mutable std::mutex mutex;
    mutable std::unordered_map<std::string, std::string> dir_skeletons;
    mutable std::unordered_map<std::string, std::shared_ptr<const rig::Skeleton>> skeletons;
};

ClipLibrary::ClipLibrary() : impl_(std::make_unique<Impl>()) {}
ClipLibrary::~ClipLibrary() = default;

std::shared_ptr<ClipLibrary> ClipLibrary::open(const std::filesystem::path& vpk,
                                               std::string* error) {
    const auto started = std::chrono::steady_clock::now();
    std::shared_ptr<ClipLibrary> library(new ClipLibrary());
    try {
        // Particles and physics too: Stage FX size specs and external .vphys_c FE cloth.
        library->impl_->vpk = std::make_unique<s2::VpkReader>(
            vpk, std::vector<std::string>{"vnmclip_c", "vnmskel_c", "vmdl_c", "vpcf_c", "vphys_c"});
    } catch (const std::exception& e) {
        set_error(error, e.what());
        return nullptr;
    }
    auto& impl = *library->impl_;
    std::vector<std::pair<std::string, s2::VpkReader::Info>> clips;
    impl.vpk->for_each([&](const std::string& path, const s2::VpkReader::Info& info) {
        if (ends_with(path, kClipExt))
            clips.emplace_back(path, info);
    });
    std::sort(clips.begin(), clips.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });
    std::uint64_t hash = fnv64_text("vnmclip-library-1", 0xcbf29ce484222325ull);
    for (const auto& [path, info] : clips) {
        const std::size_t slash = path.rfind('/');
        const std::string dir = slash == std::string::npos ? std::string() : path.substr(0, slash);
        impl.dirs[dir].push_back(File{path.substr(slash + 1), info.crc, info.size});
        hash = fnv64_text(path, hash);
        hash = fnv64(&info, sizeof(info), hash);
    }
    impl.clip_count = clips.size();
    impl.fingerprint = hash;
    impl.open_ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started)
            .count();
    return library;
}

bool ClipLibrary::read(const std::string& path, std::vector<std::uint8_t>& out) const {
    try {
        return impl_->vpk->read(path, out);
    } catch (const std::exception&) {
        return false;
    }
}

struct ClipLibrary::Batch::Impl {
    explicit Impl(const s2::VpkReader& vpk) : streams(vpk) {}
    s2::VpkStreams streams;
};

ClipLibrary::Batch::Batch(const ClipLibrary& library)
    : impl_(std::make_unique<Impl>(*library.impl_->vpk)) {}
ClipLibrary::Batch::~Batch() = default;

bool ClipLibrary::Batch::read(const std::string& path, std::vector<std::uint8_t>& out) {
    try {
        return impl_->streams.read(path, out);
    } catch (const std::exception&) {
        return false;
    }
}

bool ClipLibrary::Batch::read_part(const std::string& path, std::size_t offset, std::size_t size,
                                   std::vector<std::uint8_t>& out) {
    try {
        return impl_->streams.read_part(path, offset, size, out);
    } catch (const std::exception&) {
        return false;
    }
}

bool ClipLibrary::read_prefix(const std::string& path, std::size_t max_bytes,
                              std::vector<std::uint8_t>& out) const {
    return read_part(path, 0, max_bytes, out);
}

bool ClipLibrary::read_part(const std::string& path, std::size_t offset, std::size_t size,
                            std::vector<std::uint8_t>& out) const {
    try {
        return impl_->vpk->read_part(path, offset, size, out);
    } catch (const std::exception&) {
        return false;
    }
}

bool ClipLibrary::exists(const std::string& path) const {
    s2::VpkReader::Info info;
    return impl_->vpk->info(path, info);
}

const std::vector<ClipLibrary::File>* ClipLibrary::clips_in(const std::string& dir) const {
    const auto it = impl_->dirs.find(lowered(dir));
    return it == impl_->dirs.end() ? nullptr : &it->second;
}

std::vector<std::string> ClipLibrary::clip_dirs() const {
    std::vector<std::string> out;
    out.reserve(impl_->dirs.size());
    for (const auto& item : impl_->dirs)
        out.push_back(item.first);
    std::sort(out.begin(), out.end());
    return out;
}

std::size_t ClipLibrary::clip_count() const noexcept { return impl_->clip_count; }
std::uint64_t ClipLibrary::fingerprint() const noexcept { return impl_->fingerprint; }
double ClipLibrary::open_ms() const noexcept { return impl_->open_ms; }

std::string ClipLibrary::model_skeleton(const std::string& vmdl_path) const {
    std::string path = lowered(vmdl_path);
    if (!ends_with(path, "_c"))
        path += "_c";
    std::vector<std::uint8_t> head;
    BlockRef rerl;
    // Models carry ~100 blocks; the table always fits the first 16 KiB.
    if (!read_prefix(path, 16384, head) || !find_rerl(head, rerl) || rerl.size > (1u << 20))
        return {};
    std::vector<std::uint8_t> block;
    if (!read_part(path, rerl.offset, rerl.size, block) || block.size() != rerl.size)
        return {};
    return first_skeleton(rerl_names(block));
}

std::string ClipLibrary::dir_skeleton(const std::string& dir_input, Batch* batch) const {
    const std::string dir = lowered(dir_input);
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        const auto it = impl_->dir_skeletons.find(dir);
        if (it != impl_->dir_skeletons.end())
            return it->second;
    }
    std::string skeleton;
    if (const auto* files = clips_in(dir)) {
        // A base clip first: its RERL leads with the skeleton.
        for (const auto& file : *files) {
            std::vector<std::uint8_t> head;
            BlockRef rerl;
            const std::string path = dir + "/" + file.name;
            const auto part = [&](std::size_t offset, std::size_t size,
                                  std::vector<std::uint8_t>& out) {
                return batch ? batch->read_part(path, offset, size, out)
                             : read_part(path, offset, size, out);
            };
            if (!part(0, 1024, head) || !find_rerl(head, rerl))
                continue;
            std::vector<std::uint8_t> block;
            if (rerl.offset + std::size_t(rerl.size) <= head.size())
                block.assign(head.begin() + rerl.offset, head.begin() + rerl.offset + rerl.size);
            else if (!part(rerl.offset, rerl.size, block))
                continue;
            skeleton = first_skeleton(rerl_names(block));
            if (!skeleton.empty())
                break;
        }
    }
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->dir_skeletons[dir] = skeleton;
    return skeleton;
}

std::shared_ptr<const rig::Skeleton> ClipLibrary::skeleton(const std::string& id_input,
                                                           std::string* error) const {
    const std::string id = lowered(id_input);
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        const auto it = impl_->skeletons.find(id);
        if (it != impl_->skeletons.end())
            return it->second;
    }
    std::vector<std::uint8_t> bytes;
    if (!read(id + "_c", bytes)) {
        set_error(error, "skeleton not in the VPK: " + id);
        return nullptr;
    }
    auto skeleton = std::make_shared<rig::Skeleton>();
    std::string skeleton_id;
    if (!parse_skeleton(bytes.data(), bytes.size(), skeleton_id, *skeleton, error))
        return nullptr;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    auto& slot = impl_->skeletons[id];
    if (!slot)
        slot = std::move(skeleton);
    return slot;
}

// ----- indexes --------------------------------------------------------------------------------

std::filesystem::path default_cache_dir() {
    std::filesystem::path root;
#ifdef _WIN32
    wchar_t* base = nullptr;
    std::size_t length = 0;
    if (_wdupenv_s(&base, &length, L"LOCALAPPDATA") == 0 && base) {
        root = base;
        std::free(base);
    }
#else
    if (const char* base = std::getenv("XDG_CACHE_HOME"); base && *base)
        root = base;
#endif
    if (root.empty())
        root = std::filesystem::temp_directory_path();
    return root / "DeadlockDolly" / "cache" / "scene_sandbox" / "clips";
}

std::vector<std::string> hero_clip_dirs(const ClipLibrary& library, std::string_view vmdl_input) {
    std::string vmdl = lowered(vmdl_input);
    for (char& c : vmdl)
        if (c == '\\')
            c = '/';
    if (starts_with(vmdl, "models/dolly_stock/"))
        vmdl.erase(7, 12);
    if (ends_with(vmdl, "_c"))
        vmdl.resize(vmdl.size() - 2);
    const std::size_t slash = vmdl.rfind('/');
    const std::string folder = slash == std::string::npos ? std::string() : vmdl.substr(0, slash);
    const std::string skeleton = library.model_skeleton(vmdl);
    const auto named_clips = [](const std::string& dir) {
        return ends_with(dir, "/clips") || ends_with(dir, "/clip") || dir == "clips" ||
               dir == "clip";
    };
    std::vector<std::string> own, named, any;
    // The model's own clips folder needs no skeleton scan when it matches.
    for (const char* leaf : {"/clips", "/clip"}) {
        const std::string dir = folder + leaf;
        if (library.clips_in(dir) && (skeleton.empty() || library.dir_skeleton(dir) == skeleton))
            own.push_back(dir);
    }
    if (!own.empty() || skeleton.empty())
        return own;
    // Elsewhere (Lash's clips sit in heroes_staging/lash_v2): match by skeleton.
    ClipLibrary::Batch batch(library);
    for (const auto& dir : library.clip_dirs()) {
        if (!starts_with(dir, "models/"))
            continue;
        if (library.dir_skeleton(dir, &batch) != skeleton)
            continue;
        (named_clips(dir) ? named : any).push_back(dir);
    }
    return named.empty() ? any : named;
}

std::vector<std::string> shared_clip_dirs(const ClipLibrary& library,
                                          const std::vector<std::string>& exclude) {
    std::vector<std::string> first, rest;
    for (const auto& dir : library.clip_dirs()) {
        if (std::find(exclude.begin(), exclude.end(), dir) != exclude.end())
            continue;
        (starts_with(dir, "models/animgraph2") ? first : rest).push_back(dir);
    }
    first.insert(first.end(), rest.begin(), rest.end());
    return first;
}

namespace {

constexpr char kCacheMagic[8] = {'D', 'L', 'Y', 'C', 'L', 'I', 'P', '1'};
constexpr std::uint32_t kCacheVersion = 1;

void put_u32(std::string& out, std::uint32_t v) { out.append(reinterpret_cast<const char*>(&v), 4); }
void put_u64(std::string& out, std::uint64_t v) { out.append(reinterpret_cast<const char*>(&v), 8); }
void put_f32(std::string& out, float v) { out.append(reinterpret_cast<const char*>(&v), 4); }
void put_str(std::string& out, const std::string& s) {
    put_u32(out, std::uint32_t(s.size()));
    out += s;
}

struct Reader {
    const std::string& data;
    std::size_t at = 0;
    bool ok = true;
    template <class T> T get() {
        T v{};
        if (at + sizeof(T) > data.size()) {
            ok = false;
            return v;
        }
        std::memcpy(&v, data.data() + at, sizeof(T));
        at += sizeof(T);
        return v;
    }
    std::string str() {
        const std::uint32_t n = get<std::uint32_t>();
        if (!ok || n > 4096 || at + n > data.size()) {
            ok = false;
            return {};
        }
        std::string s = data.substr(at, n);
        at += n;
        return s;
    }
};

struct RawClip {
    std::string path;
    bool ok = false;
    ClipEntry entry;
};

// The bulky members a metadata scan never reads.
const std::vector<std::string>& metadata_skip() {
    static const std::vector<std::string> keys{
        "m_trackCompressionSettings", "m_compressedPoseOffsets", "m_compressedPoseData",
        "m_transforms", "m_events", "m_syncTrack", "m_totalDelta"};
    return keys;
}

// Metadata only: the DATA tree without the pose blob or track settings.
bool read_clip_info(ClipLibrary::Batch& reader, const std::string& path, ClipEntry& entry) {
    std::vector<std::uint8_t> bytes;
    if (!reader.read(path, bytes))
        return false;
    try {
        s2::CompiledResource resource(std::move(bytes));
        const auto* block = resource.find_block("DATA");
        if (!block)
            return false;
        const s2::Kv3Doc doc = resource.decode_kv3_block(*block, false, &metadata_skip());
        const s2::Kv3& root = doc.root;
        const std::int64_t frames = root["m_nNumFrames"].integer(-1);
        float duration = 0.0f;
        if (frames < 1 || frames > std::int64_t(kMaxFrames) ||
            !read_float(root["m_flDuration"], duration) || duration < 0.0f)
            return false;
        entry.path = path;
        entry.frames = std::uint32_t(frames);
        entry.duration = duration;
        entry.skeleton_id = lowered(root["m_skeleton"].str());
        bool additive = false;
        read_bool(root["m_bIsAdditive"], additive);
        entry.additive = additive;
        read_float(root["m_rootMotion"]["m_flAverageLinearVelocity"], entry.average_speed);
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

std::filesystem::path cache_file(const IndexOptions& options, const ClipLibrary& library,
                                 std::string_view owner, const std::vector<std::string>& dirs) {
    std::uint64_t key = fnv64_text(owner, 0xcbf29ce484222325ull);
    for (const auto& dir : dirs)
        key = fnv64_text(dir, key);
    char name[64];
    std::snprintf(name, sizeof(name), "%016llx_%016llx.dclipidx", (unsigned long long)key,
                  (unsigned long long)library.fingerprint());
    return options.cache_dir / name;
}

}  // namespace

bool save_index_cache(const std::filesystem::path& file, const ClipIndex& index) {
    std::string out(kCacheMagic, sizeof(kCacheMagic));
    put_u32(out, kCacheVersion);
    put_u64(out, index.content_hash);
    put_u32(out, index.files);
    put_str(out, index.owner);
    put_str(out, index.skeleton_id);
    put_u32(out, std::uint32_t(index.dirs.size()));
    for (const auto& dir : index.dirs)
        put_str(out, dir);
    put_u32(out, std::uint32_t(index.clips.size()));
    for (const auto& c : index.clips) {
        put_str(out, c.path);
        put_str(out, c.play_path);
        put_str(out, c.skeleton_id);
        put_u32(out, c.frames);
        put_f32(out, c.duration);
        put_f32(out, c.average_speed);
        put_u32(out, (c.additive ? 1u : 0u) | (c.has_non_additive ? 2u : 0u));
    }
    std::error_code ec;
    std::filesystem::create_directories(file.parent_path(), ec);
    const auto temp = file.string() + ".tmp";
    {
        std::ofstream stream(temp, std::ios::binary | std::ios::trunc);
        if (!stream)
            return false;
        stream.write(out.data(), std::streamsize(out.size()));
        if (!stream)
            return false;
    }
    std::filesystem::rename(temp, file, ec);
    if (ec) {
        std::filesystem::remove(temp, ec);
        return false;
    }
    return true;
}

bool load_index_cache(const std::filesystem::path& file, std::uint64_t content_hash,
                      ClipIndex& out) {
    std::ifstream stream(file, std::ios::binary);
    if (!stream)
        return false;
    const std::string data((std::istreambuf_iterator<char>(stream)),
                           std::istreambuf_iterator<char>());
    if (data.size() < 24 || std::memcmp(data.data(), kCacheMagic, 8) != 0)
        return false;
    Reader r{data, 8};
    if (r.get<std::uint32_t>() != kCacheVersion || r.get<std::uint64_t>() != content_hash)
        return false;
    ClipIndex index;
    index.content_hash = content_hash;
    index.files = r.get<std::uint32_t>();
    index.owner = r.str();
    index.skeleton_id = r.str();
    const std::uint32_t dirs = r.get<std::uint32_t>();
    if (!r.ok || dirs > 4096)
        return false;
    for (std::uint32_t i = 0; i < dirs && r.ok; ++i)
        index.dirs.push_back(r.str());
    const std::uint32_t count = r.get<std::uint32_t>();
    if (!r.ok || count > 100000)
        return false;
    std::vector<ClipEntry> raw;
    raw.reserve(count);
    for (std::uint32_t i = 0; i < count && r.ok; ++i) {
        ClipEntry c;
        c.path = r.str();
        c.play_path = r.str();
        c.skeleton_id = r.str();
        c.frames = r.get<std::uint32_t>();
        c.duration = r.get<float>();
        c.average_speed = r.get<float>();
        const std::uint32_t flags = r.get<std::uint32_t>();
        c.additive = flags & 1u;
        c.has_non_additive = (flags & 2u) != 0;
        if (c.path.empty() || c.frames < 1 || !finite(c.duration))
            return false;
        raw.push_back(std::move(c));
    }
    if (!r.ok || r.at != data.size())
        return false;
    // Names, ids and categories are derived again so they follow the code.
    for (auto& c : raw) {
        c.stem = clip_stem(c.path);
        c.name = display_name(c.stem);
        c.id = clip_id(c.path);
        c.category = classify_category(c.stem);
        c.looping = loops_by_name(c.stem) && c.frames > 1;
    }
    index.clips = std::move(raw);
    index.from_cache = true;
    out = std::move(index);
    return true;
}

bool build_dir_index(const ClipLibrary& library, const std::vector<std::string>& dirs_input,
                     std::string_view owner, const IndexOptions& options, ClipIndex& out,
                     std::string* error) {
    const auto started = std::chrono::steady_clock::now();
    std::vector<std::string> dirs;
    for (const auto& dir : dirs_input)
        dirs.push_back(lowered(dir));
    std::vector<std::string> paths;
    std::uint64_t content = fnv64_text("vnmclip-index-1", 0xcbf29ce484222325ull);
    content = fnv64_text(owner, content);
    for (const auto& dir : dirs) {
        content = fnv64_text(dir, content);
        if (const auto* files = library.clips_in(dir))
            for (const auto& file : *files) {
                paths.push_back(dir + "/" + file.name);
                content = fnv64_text(file.name, content);
                content = fnv64(&file.crc, 4, content);
                content = fnv64(&file.size, 4, content);
            }
    }
    const auto finish = [&](ClipIndex& index) {
        index.build_ms =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started)
                .count();
        out = std::move(index);
        return true;
    };
    std::filesystem::path cache;
    if (!options.cache_dir.empty()) {
        cache = cache_file(options, library, owner, dirs);
        ClipIndex cached;
        if (load_index_cache(cache, content, cached) && cached.owner == owner &&
            cached.dirs == dirs) {
            cached.clips = fold_non_additive(std::move(cached.clips));
            return finish(cached);
        }
    }
    std::vector<RawClip> raw(paths.size());
    for (std::size_t i = 0; i < paths.size(); ++i)
        raw[i].path = paths[i];
    unsigned threads = options.threads ? options.threads
                                       : std::max(1u, std::thread::hardware_concurrency());
    threads = std::min<unsigned>({threads, 8u, unsigned(std::max<std::size_t>(1, raw.size() / 8))});
    std::atomic<std::size_t> next{0};
    const auto work = [&] {
        ClipLibrary::Batch reader(library);
        for (std::size_t i = next++; i < raw.size(); i = next++)
            raw[i].ok = read_clip_info(reader, raw[i].path, raw[i].entry);
    };
    if (threads <= 1) {
        work();
    } else {
        std::vector<std::thread> pool;
        for (unsigned t = 1; t < threads; ++t)
            pool.emplace_back(work);
        work();
        for (auto& thread : pool)
            thread.join();
    }
    ClipIndex index;
    index.owner = std::string(owner);
    index.dirs = dirs;
    index.content_hash = content;
    index.files = std::uint32_t(paths.size());
    std::vector<ClipEntry> entries;
    for (auto& item : raw)
        if (item.ok)
            entries.push_back(std::move(item.entry));
    if (entries.empty() && !paths.empty()) {
        set_error(error, "no clip in these folders could be read");
        return false;
    }
    index.clips = fold_non_additive(std::move(entries));
    if (!cache.empty())
        save_index_cache(cache, index);
    return finish(index);
}

bool build_hero_index(const ClipLibrary& library, std::string_view vmdl_path,
                      const IndexOptions& options, ClipIndex& out, std::string* error) {
    const auto started = std::chrono::steady_clock::now();
    std::string model = lowered(vmdl_path);
    if (ends_with(model, "_c"))
        model.resize(model.size() - 2);
    const auto dirs = hero_clip_dirs(library, model);
    if (dirs.empty()) {
        set_error(error, "no clips found for " + model);
        return false;
    }
    ClipIndex index;
    if (!build_dir_index(library, dirs, model, options, index, error))
        return false;
    index.skeleton_id = library.model_skeleton(model);
    index.build_ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started)
            .count();
    out = std::move(index);
    return true;
}

// ----- decode cache ---------------------------------------------------------------------------

ClipCache::ClipCache(Loader loader, std::size_t capacity)
    : loader_(std::move(loader)), capacity_(std::max<std::size_t>(1, capacity)) {}

std::shared_ptr<const DecodedClip> ClipCache::get(const std::string& path, std::string* error) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto it = items_.find(path);
        if (it != items_.end()) {
            order_.splice(order_.begin(), order_, it->second);
            ++hits_;
            return it->second->second;
        }
        ++misses_;
    }
    std::shared_ptr<const DecodedClip> clip = loader_ ? loader_(path, error) : nullptr;
    if (!clip)
        return nullptr;
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = items_.find(path);
    if (it != items_.end()) {  // another thread decoded it meanwhile
        order_.splice(order_.begin(), order_, it->second);
        return it->second->second;
    }
    order_.emplace_front(path, clip);
    items_[path] = order_.begin();
    while (order_.size() > capacity_) {
        items_.erase(order_.back().first);
        order_.pop_back();
        ++evictions_;
    }
    return clip;
}

std::shared_ptr<const DecodedClip> ClipCache::peek(const std::string& path) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = items_.find(path);
    return it == items_.end() ? nullptr : it->second->second;
}

void ClipCache::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    items_.clear();
    order_.clear();
}

std::size_t ClipCache::size() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return order_.size();
}

std::uint64_t ClipCache::hits() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return hits_;
}

std::uint64_t ClipCache::misses() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return misses_;
}

std::uint64_t ClipCache::evictions() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return evictions_;
}

std::shared_ptr<const DecodedClip> load_clip(const ClipLibrary& library, const std::string& path,
                                             std::string* error) {
    std::vector<std::uint8_t> bytes;
    if (!library.read(path, bytes)) {
        set_error(error, "clip not in the VPK: " + path);
        return nullptr;
    }
    auto clip = std::make_shared<DecodedClip>();
    clip->path = lowered(path);
    if (!parse_clip(bytes.data(), bytes.size(), *clip, error))
        return nullptr;
    auto skeleton = library.skeleton(clip->skeleton_id, error);
    if (!skeleton || !bind_skeleton(*clip, std::move(skeleton), error))
        return nullptr;
    return clip;
}

ClipCache::Loader library_loader(std::shared_ptr<const ClipLibrary> library) {
    return [library](const std::string& path, std::string* error) {
        return library ? load_clip(*library, path, error) : nullptr;
    };
}

}  // namespace dolly::vnmclip
