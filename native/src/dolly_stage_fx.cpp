#include "dolly_stage_fx.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>

#include "dolly_rig_pose.hpp"

namespace dolly::stage_fx {
namespace {

bool path_char(char ch) noexcept {
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') ||
           ch == '_' || ch == '.' || ch == '/' || ch == '-';
}

bool within(float value, float low, float high) noexcept {
    return std::isfinite(value) && value >= low && value <= high;
}

bool whole(double value, double low, double high) noexcept {
    return std::isfinite(value) && value == std::floor(value) && value >= low && value <= high;
}

}

bool Cue::same_identity(const Cue& other) const noexcept {
    return id == other.id && uid == other.uid && anchor == other.anchor &&
           std::strncmp(path, other.path, kPathBytes) == 0;
}

bool size_control(const SizeSpec& spec, const Cue& cue, float out[3]) noexcept {
    if (!spec.resizable || spec.cp_index < 1 || spec.cp_index > 3 || !(spec.scale_axes & 7u))
        return false;
    float base[3]{spec.base_value[0], spec.base_value[1], spec.base_value[2]};
    if (cue.cp1_radius > 0.0f && std::isfinite(cue.cp1_radius) && spec.cp_index == 1 &&
        (spec.scale_axes & 1u))
        base[0] = cue.cp1_radius;
    const float scale = std::isfinite(cue.scale) && cue.scale > 0.0f ? cue.scale : 1.0f;
    for (int axis = 0; axis < 3; ++axis) {
        out[axis] = (spec.scale_axes & (1u << axis)) ? base[axis] * scale : base[axis];
        if (!std::isfinite(out[axis]))
            return false;
    }
    return true;
}

const Cue* Config::find(std::uint32_t id) const noexcept {
    const std::uint32_t n = std::min<std::uint32_t>(count, std::uint32_t(kMaxCuesTotal));
    for (std::uint32_t i = 0; i < n; ++i)
        if (cues[i].id == id)
            return &cues[i];
    return nullptr;
}

bool valid_path(const char* path, std::size_t capacity) noexcept {
    if (!path)
        return false;
    std::size_t length = 0;
    while (length < capacity && path[length])
        ++length;
    if (length == 0 || length >= capacity)
        return false;
    constexpr const char prefix[] = "particles/";
    constexpr const char suffix[] = ".vpcf";
    constexpr std::size_t prefix_n = sizeof(prefix) - 1, suffix_n = sizeof(suffix) - 1;
    if (length <= prefix_n + suffix_n || std::strncmp(path, prefix, prefix_n) != 0 ||
        std::strncmp(path + length - suffix_n, suffix, suffix_n) != 0)
        return false;
    for (std::size_t i = 0; i < length; ++i) {
        if (!path_char(path[i]))
            return false;
        if (i + 1 < length && ((path[i] == '.' && path[i + 1] == '.') ||
                               (path[i] == '/' && path[i + 1] == '/')))
            return false;
    }
    return path[length - suffix_n - 1] != '/';
}

bool decode(const WireBlock& block, Config& out) noexcept {
    if (std::memcmp(block.magic, kWireMagic, 8) != 0 || block.abi != kWireAbi ||
        block.flags != 0 || block.count > kMaxCues || (block.sequence & 1u))
        return false;
    Config parsed;
    parsed.sequence = block.sequence;
    parsed.count = block.count;
    for (std::uint32_t i = 0; i < block.count; ++i) {
        const WireCue& wire = block.cues[i];
        if (!wire.id || (wire.flags & ~kCueTrackMask) != 0 || wire.anchor >= kAnchorCount ||
            (wire.uid == 0 && wire.anchor != 0) || !valid_path(wire.path))
            return false;
        for (std::uint32_t j = 0; j < i; ++j)
            if (block.cues[j].id == wire.id)
                return false;
        if (!within(wire.start, 0.0f, kStartMax) ||
            !within(wire.duration, kDurationMin, kDurationMax) ||
            !within(wire.scale, kScaleMin, kScaleMax) || !within(wire.cp1_radius, 0.0f, kCp1Max))
            return false;
        const float limit = wire.uid ? kOffsetLimit : kPositionLimit;
        for (int axis = 0; axis < 3; ++axis)
            if (!within(wire.position[axis], -limit, limit) ||
                !within(wire.angles[axis], -kAngleLimit, kAngleLimit))
                return false;
        Cue& cue = parsed.cues[i];
        cue.id = wire.id;
        cue.uid = wire.uid;
        cue.anchor = Anchor(wire.anchor);
        cue.track = std::uint8_t((wire.flags & kCueTrackMask) >> kCueTrackShift);
        cue.start = wire.start;
        cue.duration = wire.duration;
        for (int axis = 0; axis < 3; ++axis) {
            cue.position[axis] = wire.position[axis];
            cue.angles[axis] = wire.angles[axis];
        }
        cue.scale = wire.scale;
        cue.cp1_radius = wire.cp1_radius;
        std::memcpy(cue.path, wire.path, kPathBytes);
        cue.path[kPathBytes - 1] = '\0';
    }
    out = parsed;
    return true;
}

bool encode(const Config& config, std::uint32_t sequence, WireBlock& out) noexcept {
    if (config.count > kMaxCues)
        return false;
    WireBlock block{};
    std::memcpy(block.magic, kWireMagic, 8);
    block.sequence = sequence;
    block.abi = kWireAbi;
    block.count = config.count;
    for (std::uint32_t i = 0; i < config.count; ++i) {
        const Cue& cue = config.cues[i];
        WireCue& wire = block.cues[i];
        wire.id = cue.id;
        wire.uid = cue.uid;
        wire.anchor = std::uint32_t(cue.anchor);
        wire.flags = (std::uint32_t(cue.track) & 0x7u) << kCueTrackShift;
        wire.start = cue.start;
        wire.duration = cue.duration;
        for (int axis = 0; axis < 3; ++axis) {
            wire.position[axis] = cue.position[axis];
            wire.angles[axis] = cue.angles[axis];
        }
        wire.scale = cue.scale;
        wire.cp1_radius = cue.cp1_radius;
        std::memcpy(wire.path, cue.path, kPathBytes);
        wire.path[kPathBytes - 1] = '\0';
    }
    Config check;
    if (!decode(block, check))
        return false;
    out = block;
    return true;
}

bool decode_ext(const ExtWireBlock& block, ExtConfig& out) noexcept {
    if (std::memcmp(block.magic, kExtWireMagic, 8) != 0 || block.abi != kExtWireAbi ||
        block.flags != 0 || block.count > kExtMaxCues || (block.sequence & 1u))
        return false;
    ExtConfig parsed{};
    parsed.sequence = block.sequence;
    parsed.count = block.count;
    for (std::uint32_t i = 0; i < block.count; ++i) {
        const WireCue& wire = block.cues[i];
        if (!wire.id || (wire.flags & ~kCueTrackMask) != 0 || wire.anchor >= kAnchorCount ||
            (wire.uid == 0 && wire.anchor != 0) || !valid_path(wire.path))
            return false;
        for (std::uint32_t j = 0; j < i; ++j)
            if (block.cues[j].id == wire.id)
                return false;
        if (!within(wire.start, 0.0f, kStartMax) ||
            !within(wire.duration, kDurationMin, kDurationMax) ||
            !within(wire.scale, kScaleMin, kScaleMax) || !within(wire.cp1_radius, 0.0f, kCp1Max))
            return false;
        const float limit = wire.uid ? kOffsetLimit : kPositionLimit;
        for (int axis = 0; axis < 3; ++axis)
            if (!within(wire.position[axis], -limit, limit) ||
                !within(wire.angles[axis], -kAngleLimit, kAngleLimit))
                return false;
        Cue& cue = parsed.cues[i];
        cue.id = wire.id;
        cue.uid = wire.uid;
        cue.anchor = Anchor(wire.anchor);
        cue.track = std::uint8_t((wire.flags & kCueTrackMask) >> kCueTrackShift);
        cue.start = wire.start;
        cue.duration = wire.duration;
        for (int axis = 0; axis < 3; ++axis) {
            cue.position[axis] = wire.position[axis];
            cue.angles[axis] = wire.angles[axis];
        }
        cue.scale = wire.scale;
        cue.cp1_radius = wire.cp1_radius;
        std::memcpy(cue.path, wire.path, kPathBytes);
        cue.path[kPathBytes - 1] = '\0';
    }
    out = parsed;
    return true;
}

bool encode_ext(const ExtConfig& config, std::uint32_t sequence, ExtWireBlock& out) noexcept {
    if (config.count > kExtMaxCues)
        return false;
    ExtWireBlock block{};
    std::memcpy(block.magic, kExtWireMagic, 8);
    block.sequence = sequence;
    block.abi = kExtWireAbi;
    block.count = config.count;
    for (std::uint32_t i = 0; i < config.count; ++i) {
        const Cue& cue = config.cues[i];
        WireCue& wire = block.cues[i];
        wire.id = cue.id;
        wire.uid = cue.uid;
        wire.anchor = std::uint32_t(cue.anchor);
        wire.flags = (std::uint32_t(cue.track) & 0x7u) << kCueTrackShift;
        wire.start = cue.start;
        wire.duration = cue.duration;
        for (int axis = 0; axis < 3; ++axis) {
            wire.position[axis] = cue.position[axis];
            wire.angles[axis] = cue.angles[axis];
        }
        wire.scale = cue.scale;
        wire.cp1_radius = cue.cp1_radius;
        std::memcpy(wire.path, cue.path, kPathBytes);
        wire.path[kPathBytes - 1] = '\0';
    }
    ExtConfig check{};
    if (!decode_ext(block, check))
        return false;
    out = block;
    return true;
}

void merge_ext(Config& base, const ExtConfig& ext) noexcept {
    if (base.count > kMaxCuesTotal)
        base.count = std::uint32_t(kMaxCuesTotal);
    const std::uint32_t ext_n = std::min<std::uint32_t>(ext.count, std::uint32_t(kExtMaxCues));
    for (std::uint32_t i = 0; i < ext_n && base.count < kMaxCuesTotal; ++i) {
        const Cue& cue = ext.cues[i];
        if (!cue.id || base.find(cue.id) != nullptr)
            continue;
        base.cues[base.count++] = cue;
    }
}

std::uint32_t active_mask(const Config& config, double t) noexcept {
    if (!std::isfinite(t))
        return 0;
    std::uint32_t mask = 0;
    const std::uint32_t n = std::min<std::uint32_t>(config.count, std::uint32_t(kMaxCues));
    for (std::uint32_t i = 0; i < n; ++i)
        if (config.cues[i].live(t))
            mask |= 1u << i;
    return mask;
}

std::bitset<kMaxCuesTotal> active_bits(const Config& config, double t) noexcept {
    std::bitset<kMaxCuesTotal> bits;
    if (!std::isfinite(t))
        return bits;
    const std::uint32_t n = std::min<std::uint32_t>(config.count, std::uint32_t(kMaxCuesTotal));
    for (std::uint32_t i = 0; i < n; ++i)
        if (config.cues[i].live(t))
            bits.set(i);
    return bits;
}

double content_end(const Config& config) noexcept {
    double end = 0.0;
    const std::uint32_t n = std::min<std::uint32_t>(config.count, std::uint32_t(kMaxCuesTotal));
    for (std::uint32_t i = 0; i < n; ++i)
        end = std::max(end, config.cues[i].end());
    return end;
}

void angles_rotation(const float angles[3], float rotation[4]) noexcept {
    rig::BoneAngles turn;
    turn.pitch = angles && std::isfinite(angles[0]) ? angles[0] : 0.0f;
    turn.yaw = angles && std::isfinite(angles[1]) ? angles[1] : 0.0f;
    turn.roll = angles && std::isfinite(angles[2]) ? angles[2] : 0.0f;
    const rig::Quat q = rig::angles_quat(turn);
    rotation[0] = q.x;
    rotation[1] = q.y;
    rotation[2] = q.z;
    rotation[3] = q.w;
}

bool rebase_frame(const float root_position[3], const float root_rotation[4],
                  const float shown_position[3], const float shown_rotation[4],
                  const float bone_position[3], const float bone_rotation[4], float base[3],
                  float rotation[4]) noexcept {
    if (!root_position || !root_rotation || !shown_position || !shown_rotation || !bone_position ||
        !bone_rotation || !base || !rotation)
        return false;
    auto unit = [](const float q[4], rig::Quat& out) noexcept {
        float length = 0.0f;
        for (int i = 0; i < 4; ++i) {
            if (!std::isfinite(q[i]))
                return false;
            length += q[i] * q[i];
        }
        if (!(length > 1e-8f))
            return false;
        out = rig::quat_normalize({q[0], q[1], q[2], q[3]});
        return true;
    };
    rig::Quat root{}, shown{}, bone{};
    if (!unit(root_rotation, root) || !unit(shown_rotation, shown) || !unit(bone_rotation, bone))
        return false;
    float relative[3]{};
    for (int i = 0; i < 3; ++i) {
        if (!std::isfinite(root_position[i]) || !std::isfinite(shown_position[i]) ||
            !std::isfinite(bone_position[i]))
            return false;
        relative[i] = bone_position[i] - root_position[i];
    }
    const rig::Quat delta =
        rig::quat_normalize(rig::quat_multiply(shown, rig::quat_conjugate(root)));
    float turned[3]{};
    rig::quat_rotate(delta, relative, turned);
    const rig::Quat frame = rig::quat_normalize(rig::quat_multiply(delta, bone));
    float placed[3]{};
    for (int i = 0; i < 3; ++i) {
        placed[i] = shown_position[i] + turned[i];
        if (!std::isfinite(placed[i]))
            return false;
    }
    const float out[4]{frame.x, frame.y, frame.z, frame.w};
    for (float value : out)
        if (!std::isfinite(value))
            return false;
    for (int i = 0; i < 3; ++i)
        base[i] = placed[i];
    for (int i = 0; i < 4; ++i)
        rotation[i] = out[i];
    return true;
}

bool place_on_frame(const float base[3], const float rotation[4], const Cue& cue,
                    float origin[3], float angles[3]) noexcept {
    if (!base || !rotation || !origin || !angles)
        return false;
    for (int i = 0; i < 4; ++i)
        if (!std::isfinite(rotation[i]) || (i < 3 && !std::isfinite(base[i])))
            return false;
    const rig::Quat frame =
        rig::quat_normalize({rotation[0], rotation[1], rotation[2], rotation[3]});
    float offset[3]{};
    rig::quat_rotate(frame, cue.position, offset);
    float local_rotation[4]{};
    angles_rotation(cue.angles, local_rotation);
    const rig::Quat turn{local_rotation[0], local_rotation[1], local_rotation[2],
                         local_rotation[3]};
    const rig::BoneAngles world = rig::quat_angles(rig::quat_multiply(frame, turn));
    float placed[3]{}, turned[3]{world.pitch, world.yaw, world.roll};
    for (int i = 0; i < 3; ++i) {
        placed[i] = base[i] + offset[i];
        if (!std::isfinite(placed[i]) || !std::isfinite(turned[i]))
            return false;
    }
    for (int i = 0; i < 3; ++i) {
        origin[i] = placed[i];
        angles[i] = turned[i];
    }
    return true;
}

std::string display_name(const char* path) {
    if (!path)
        return "Effect";
    std::string stem(path, strnlen(path, kPathBytes));
    const std::size_t slash = stem.rfind('/');
    if (slash != std::string::npos)
        stem.erase(0, slash + 1);
    for (const char* suffix : {".vpcf_c", ".vpcf"}) {
        const std::size_t n = std::strlen(suffix);
        if (stem.size() > n && stem.compare(stem.size() - n, n, suffix) == 0) {
            stem.resize(stem.size() - n);
            break;
        }
    }
    static constexpr const char* kUpper[] = {"fx", "vfx", "ui", "hud", "aoe", "npc", "cp", "lod"};
    std::string out;
    std::size_t at = 0;
    while (at < stem.size()) {
        while (at < stem.size() && (stem[at] == '_' || stem[at] == '-' || stem[at] == ' '))
            ++at;
        std::size_t end = at;
        while (end < stem.size() && stem[end] != '_' && stem[end] != '-' && stem[end] != ' ')
            ++end;
        if (end == at)
            break;
        std::string word = stem.substr(at, end - at);
        std::string lower = word;
        for (char& ch : lower)
            ch = char(std::tolower(static_cast<unsigned char>(ch)));
        bool upper = false;
        for (const char* token : kUpper)
            upper = upper || lower == token;
        if (upper) {
            for (char& ch : word)
                ch = char(std::toupper(static_cast<unsigned char>(ch)));
        } else {
            word = lower;
            word[0] = char(std::toupper(static_cast<unsigned char>(word[0])));
        }
        if (!out.empty())
            out.push_back(' ');
        out += word;
        at = end;
    }
    if (out.empty())
        out = stem.empty() ? "Effect" : stem;
    if (out.size() > 64)
        out.resize(64);
    return out;
}

bool valid_action(unsigned kind, double value, const double pose[7]) noexcept {
    if (!pose)
        return false;
    for (int i = 0; i < 7; ++i)
        if (!std::isfinite(pose[i]))
            return false;
    if (kind == 0) {
        if (!whole(value, 0, 4294967295.0) || !whole(pose[0], 0, 4294967295.0) ||
            !whole(pose[1], 0, kAnchorCount - 1) || pose[2] < 0 || pose[2] > kStartMax ||
            pose[3] < kDurationMin || pose[3] > kDurationMax)
            return false;
        const double limit = pose[0] != 0 ? kOffsetLimit : kPositionLimit;
        for (int i = 4; i < 7; ++i)
            if (std::abs(pose[i]) > limit)
                return false;
        return true;
    }
    if (kind != 1 || !whole(value, 0, kMaxCuesTotal - 1))
        return false;
    auto zero_from = [&](int first) {
        for (int i = first; i < 7; ++i)
            if (pose[i] != 0.0)
                return false;
        return true;
    };
    if (pose[0] == kEditMove)
        return pose[1] >= 0 && pose[1] <= kStartMax && pose[2] >= kDurationMin &&
               pose[2] <= kDurationMax && zero_from(3);
    if (pose[0] == kEditDelete)
        return zero_from(1);
    if (pose[0] == kEditRetarget)
        return whole(pose[1], 0, 4294967295.0) && whole(pose[2], 0, kAnchorCount - 1) &&
               pose[3] >= kScaleMin && pose[3] <= kScaleMax && pose[4] >= 0 &&
               pose[4] <= kCp1Max && whole(pose[5], 0, kTrackMax) && zero_from(6);
    if (pose[0] == kEditPlace) {
        if (!whole(pose[4], 0, kPlaceReset) || pose[5] != 0.0 || !whole(pose[6], 0, 1))
            return false;
        if (pose[4] == kPlaceReset)
            return pose[1] == 0.0 && pose[2] == 0.0 && pose[3] == 0.0;
        // The cue's own limit (an offset or a world point) is the editor's check.
        const double limit = pose[4] == kPlaceAngles ? kAngleLimit : kPositionLimit;
        for (int i = 1; i <= 3; ++i)
            if (std::abs(pose[i]) > limit)
                return false;
        return true;
    }
    if (pose[0] == kEditClipFx)
        return value == 0.0 && whole(pose[1], 0, kClipStripMax - 1) && zero_from(2);
    if (pose[0] == kEditMuzzle)
        return value == 0.0 && whole(pose[1], 1, 4294967295.0) && pose[2] >= 0 &&
               pose[2] <= kStartMax && whole(pose[3], double(Anchor::Muzzle), double(Anchor::MuzzleR)) &&
               pose[4] >= kDurationMin && pose[4] <= kDurationMax && zero_from(5);
    if (pose[0] == kEditCpKey) {
        if (!whole(pose[1], 0, kCpCount - 1) || pose[2] < 0.0 || pose[2] > kCpTimeMax ||
            !whole(pose[6], 0, kCpInterpCount - 1))
            return false;
        for (int i = 3; i <= 5; ++i)
            if (std::abs(pose[i]) > kCpValueLimit)
                return false;
        return true;
    }
    if (pose[0] == kEditCpTrack) {
        if (!whole(pose[1], 0, kCpCount - 1))
            return false;
        if (pose[2] == kCpTrackSet)
            return whole(pose[3], 0, kCpInterpCount - 1) && whole(pose[4], 0, 4294967295.0) &&
                   whole(pose[5], 0, kAnchorCount - 1) && (pose[4] != 0.0 || pose[5] == 0.0) &&
                   zero_from(6);
        if (pose[2] == kCpTrackDeleteKey)
            return pose[3] >= 0.0 && pose[3] <= kCpTimeMax && zero_from(4);
        if (pose[2] == kCpTrackClear)
            return zero_from(3);
        return false;
    }
    return false;
}

const CpTrack* CpConfig::find_track(std::uint32_t cue_id, std::uint32_t cp_index) const noexcept {
    const std::uint32_t n = std::min<std::uint32_t>(track_count, std::uint32_t(kMaxCpTracks));
    for (std::uint32_t i = 0; i < n; ++i)
        if (tracks[i].cue_id == cue_id && tracks[i].cp_index == cp_index)
            return &tracks[i];
    return nullptr;
}

bool decode_cp(const CpWireBlock& block, CpConfig& out) noexcept {
    if (std::memcmp(block.magic, kCpWireMagic, 8) != 0 || block.abi != kCpWireAbi ||
        block.flags != 0 || block.reserved != 0 || (block.sequence & 1u) ||
        block.track_count > kMaxCpTracks || block.key_count > kMaxCpKeys)
        return false;
    CpConfig parsed{};
    parsed.sequence = block.sequence;
    parsed.track_count = block.track_count;
    parsed.key_count = block.key_count;
    for (std::uint32_t i = 0; i < block.key_count; ++i) {
        const CpWireKey& wire = block.keys[i];
        if (!within(wire.t, 0.0f, kCpTimeMax))
            return false;
        for (int axis = 0; axis < 3; ++axis)
            if (!within(wire.value[axis], -kCpValueLimit, kCpValueLimit))
                return false;
        parsed.keys[i].t = wire.t;
        for (int axis = 0; axis < 3; ++axis)
            parsed.keys[i].value[axis] = wire.value[axis];
    }
    for (std::uint32_t i = 0; i < block.track_count; ++i) {
        const CpWireTrack& wire = block.tracks[i];
        if (!wire.cue_id || wire.cp_index >= kCpCount || wire.interp >= kCpInterpCount ||
            wire.target_anchor >= kAnchorCount ||
            (wire.target_uid == 0 && wire.target_anchor != 0) || wire.flags != 0 ||
            wire.first_key > block.key_count || wire.key_count > block.key_count - wire.first_key ||
            (wire.target_uid == 0 && wire.key_count == 0))
            return false;
        for (std::uint32_t j = 0; j < i; ++j)
            if (block.tracks[j].cue_id == wire.cue_id && block.tracks[j].cp_index == wire.cp_index)
                return false;
        for (std::uint32_t k = 1; k < wire.key_count; ++k) {
            const float prev_t = parsed.keys[wire.first_key + k - 1].t;
            const float cur_t = parsed.keys[wire.first_key + k].t;
            if (!(cur_t > prev_t + kCpKeySameTime))
                return false;
        }
        CpTrack& track = parsed.tracks[i];
        track.cue_id = wire.cue_id;
        track.cp_index = wire.cp_index;
        track.interp = CpInterp(wire.interp);
        track.target_uid = wire.target_uid;
        track.target_anchor = Anchor(wire.target_anchor);
        track.first_key = wire.first_key;
        track.key_count = wire.key_count;
    }
    out = parsed;
    return true;
}

bool encode_cp(const CpConfig& config, std::uint32_t sequence, CpWireBlock& out) noexcept {
    if (config.track_count > kMaxCpTracks || config.key_count > kMaxCpKeys)
        return false;
    CpWireBlock block{};
    std::memcpy(block.magic, kCpWireMagic, 8);
    block.sequence = sequence;
    block.abi = kCpWireAbi;
    block.track_count = config.track_count;
    block.key_count = config.key_count;
    for (std::uint32_t i = 0; i < config.track_count; ++i) {
        const CpTrack& track = config.tracks[i];
        CpWireTrack& wire = block.tracks[i];
        wire.cue_id = track.cue_id;
        wire.cp_index = track.cp_index;
        wire.interp = std::uint32_t(track.interp);
        wire.target_uid = track.target_uid;
        wire.target_anchor = std::uint32_t(track.target_anchor);
        wire.first_key = track.first_key;
        wire.key_count = track.key_count;
        wire.flags = 0;
    }
    for (std::uint32_t i = 0; i < config.key_count; ++i) {
        block.keys[i].t = config.keys[i].t;
        for (int axis = 0; axis < 3; ++axis)
            block.keys[i].value[axis] = config.keys[i].value[axis];
    }
    CpConfig check{};
    if (!decode_cp(block, check))
        return false;
    out = block;
    return true;
}

bool evaluate_cp_track(const CpTrack& track, const CpConfig& config, double local_t,
                       float out[3]) noexcept {
    if (!out || !std::isfinite(local_t) || track.key_count == 0 ||
        track.first_key > config.key_count ||
        track.key_count > config.key_count - track.first_key)
        return false;
    const CpKey* keys = &config.keys[track.first_key];
    const std::uint32_t n = track.key_count;
    if (local_t <= double(keys[0].t) || n == 1) {
        for (int axis = 0; axis < 3; ++axis)
            out[axis] = keys[0].value[axis];
        return true;
    }
    if (local_t >= double(keys[n - 1].t)) {
        for (int axis = 0; axis < 3; ++axis)
            out[axis] = keys[n - 1].value[axis];
        return true;
    }
    std::uint32_t seg = 0;
    for (std::uint32_t i = 0; i + 1 < n; ++i) {
        if (local_t >= double(keys[i].t) && local_t <= double(keys[i + 1].t)) {
            seg = i;
            break;
        }
    }
    const double t1 = double(keys[seg].t);
    const double t2 = double(keys[seg + 1].t);
    const double span = t2 - t1;
    const double u = span <= 0.0 ? 0.0 : std::clamp((local_t - t1) / span, 0.0, 1.0);
    const CpKey& k1 = keys[seg];
    const CpKey& k2 = keys[seg + 1];
    if (track.interp == CpInterp::Cubic) {
        const CpKey& k0 = keys[seg > 0 ? seg - 1 : 0];
        const CpKey& k3 = keys[seg + 2 < n ? seg + 2 : n - 1];
        const double u2 = u * u;
        const double u3 = u2 * u;
        for (int axis = 0; axis < 3; ++axis) {
            const double p0 = double(k0.value[axis]);
            const double p1 = double(k1.value[axis]);
            const double p2 = double(k2.value[axis]);
            const double p3 = double(k3.value[axis]);
            const double v = 0.5 * ((2.0 * p1) + (-p0 + p2) * u +
                                    (2.0 * p0 - 5.0 * p1 + 4.0 * p2 - p3) * u2 +
                                    (-p0 + 3.0 * p1 - 3.0 * p2 + p3) * u3);
            if (!std::isfinite(v))
                return false;
            out[axis] = float(v);
        }
        return true;
    }
    for (int axis = 0; axis < 3; ++axis) {
        const double v = double(k1.value[axis]) + (double(k2.value[axis]) - double(k1.value[axis])) * u;
        if (!std::isfinite(v))
            return false;
        out[axis] = float(v);
    }
    return true;
}

void Reconciler::forget_all() noexcept {
    for (Slot& slot : slots_)
        slot = Slot{};
    counts_.active_count = 0;
}

void Reconciler::release(Backend& backend, Slot& slot, bool soft) noexcept {
    if (slot.handle >= 0) {
        if (soft)
            backend.release_soft(slot.handle);
        else
            backend.release(slot.handle);
        ++counts_.stops;
    }
    slot = Slot{};
}

void Reconciler::stop_all(Backend& backend) noexcept {
    const std::uintptr_t token = backend.manager_token();
    if (!token || (manager_token_ && token != manager_token_)) {
        forget_all();
        manager_token_ = token;
        return;
    }
    for (Slot& slot : slots_)
        if (slot.used)
            release(backend, slot);
    counts_.active_count = 0;
}

std::size_t Reconciler::live_handles() const noexcept {
    std::size_t live = 0;
    for (const Slot& slot : slots_)
        live += slot.used && slot.handle >= 0 ? 1u : 0u;
    return live;
}

Diagnostics Reconciler::diagnostics() const noexcept {
    Diagnostics result = counts_;
    result.active_count = std::uint32_t(live_handles());
    return result;
}

void Reconciler::frame(Backend& backend, const Config* config, double t, bool active,
                       bool seeking, Resolve resolve, void* context, SpecLookup lookup,
                       void* lookup_context, const CpConfig* cp_config,
                       ResolveTarget resolve_target, bool paused_game_clock,
                       float wall_dt) noexcept {
    ++counts_.frames;
    const std::uintptr_t token = backend.manager_token();
    if (!token) {
        forget_all();
        manager_token_ = 0;
        have_time_ = false;
        return;
    }
    if (manager_token_ && token != manager_token_) {
        forget_all();
    }
    manager_token_ = token;
    const bool valid_time = std::isfinite(t);
    if (!config || !active || !valid_time) {
        stop_all(backend);
        have_time_ = false;
        return;
    }
    if (seeking || (have_time_ && t < last_time_ - kRewindTolerance)) {
        bool any = false;
        for (const Slot& slot : slots_)
            any = any || slot.used;
        stop_all(backend);
        if (any && !seeking)
            ++counts_.rewinds;
    }
    last_time_ = t;
    have_time_ = true;
    const std::uint32_t n = std::min<std::uint32_t>(config->count, std::uint32_t(kMaxCuesTotal));
    SizeSpec specs[kMaxCuesTotal]{};
    SpecState states[kMaxCuesTotal]{};
    for (std::uint32_t i = 0; i < n; ++i)
        states[i] = lookup ? lookup(lookup_context, config->cues[i].path, specs[i])
                           : SpecState::Failed;
    if (seeking)
        return;
    const std::bitset<kMaxCuesTotal> mask = active_bits(*config, t);
    for (Slot& slot : slots_) {
        if (!slot.used)
            continue;
        const Cue* now = config->find(slot.cue.id);
        std::uint32_t index = 0;
        if (now)
            index = std::uint32_t(now - config->cues);
        const bool resized = now && slot.sized &&
                             (now->scale != slot.cue.scale ||
                              now->cp1_radius != slot.cue.cp1_radius);
        if (!now || !now->same_identity(slot.cue) || !mask.test(index) || resized) {
            const bool natural_end =
                now && now->same_identity(slot.cue) && t >= now->end() && !resized;
            release(backend, slot, natural_end);
        } else {
            slot.cue = *now;
        }
    }
    for (std::uint32_t i = 0; i < n; ++i) {
        if (!mask.test(i))
            continue;
        const Cue& cue = config->cues[i];
        float size[3]{};
        const bool sized = states[i] == SpecState::Ready && size_control(specs[i], cue, size);
        Slot* slot = nullptr;
        for (Slot& candidate : slots_)
            if (candidate.used && candidate.cue.id == cue.id)
                slot = &candidate;
        float origin[3]{}, angles[3]{};
        const bool placed = resolve && resolve(context, cue, t, origin, angles);
        if (!slot) {
            if (!placed || states[i] == SpecState::Loading)
                continue;
            for (Slot& candidate : slots_)
                if (!candidate.used) {
                    slot = &candidate;
                    break;
                }
            if (!slot)
                continue;
            slot->used = true;
            slot->cue = cue;
            slot->sized = sized;
            slot->handle = backend.create(cue.path);
            if (slot->handle < 0) {
                slot->handle = -1;
                slot->failed = true;
                ++counts_.failures;
                continue;
            }
            ++counts_.starts;
        }
        if (slot->failed || slot->handle < 0 || !placed)
            continue;
        backend.transform(slot->handle, origin, angles);
        std::uint32_t cp_override_mask = 0;
        if (cp_config && cp_config->track_count > 0) {
            const double local_t = t - double(cue.start);
            for (std::uint32_t cp = 0; cp < kCpCount; ++cp) {
                const CpTrack* track = cp_config->find_track(cue.id, cp);
                if (!track)
                    continue;
                float cp_val[3]{0.0f, 0.0f, 0.0f};
                if (track->key_count > 0 && !evaluate_cp_track(*track, *cp_config, local_t, cp_val))
                    continue;
                if (track->target_uid != 0) {
                    float target_origin[3]{};
                    if (!resolve_target ||
                        !resolve_target(context, track->target_uid, track->target_anchor, t,
                                        target_origin))
                        continue;
                    bool ok = true;
                    for (int axis = 0; axis < 3; ++axis) {
                        cp_val[axis] += target_origin[axis];
                        ok = ok && std::isfinite(cp_val[axis]);
                    }
                    if (!ok)
                        continue;
                }
                backend.control(slot->handle, int(cp), cp_val);
                cp_override_mask |= (1u << cp);
            }
        }
        // Only the spec's control point, only on a resizable effect (unless
        // explicitly overridden by a DLYFX002 track on that same CP index).
        if (sized && slot->sized && !(cp_override_mask & (1u << specs[i].cp_index)))
            backend.control(slot->handle, specs[i].cp_index, size);
        if (paused_game_clock && std::isfinite(wall_dt) && wall_dt > 0.0f) {
            backend.simulate_paused(slot->handle, wall_dt);
            ++counts_.paused_steps;
        }
    }
    counts_.active_count = std::uint32_t(live_handles());
}

void PreviewController::forget() noexcept {
    handle_ = -1;
    failed_ = false;
    active_path_[0] = '\0';
}

void PreviewController::release(Backend& backend) noexcept {
    if (handle_ >= 0) {
        backend.release(handle_);
        ++counts_.stops;
    }
    forget();
}

void PreviewController::clear(Backend& backend) noexcept {
    const std::uintptr_t token = backend.manager_token();
    if (!token || (manager_token_ && token != manager_token_)) {
        forget();
        manager_token_ = token;
        return;
    }
    release(backend);
}

PreviewDiagnostics PreviewController::diagnostics() const noexcept {
    PreviewDiagnostics result = counts_;
    result.active = handle_ >= 0;
    return result;
}

void PreviewController::frame(Backend& backend, const PreviewRequest& request,
                              bool paused_game_clock, float wall_dt) noexcept {
    const std::uintptr_t token = backend.manager_token();
    if (!token) {
        forget();
        manager_token_ = 0;
        return;
    }
    if (manager_token_ && token != manager_token_)
        forget();
    manager_token_ = token;

    auto finite_vec = [](const float v[3]) noexcept {
        return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
    };
    if (!request.active || !valid_path(request.path) || !finite_vec(request.origin) ||
        !finite_vec(request.angles)) {
        release(backend);
        return;
    }

    const bool same_path =
        active_path_[0] != '\0' && std::strncmp(active_path_, request.path, kPathBytes) == 0;
    if (!same_path) {
        const bool had_live = handle_ >= 0;
        if (had_live || failed_)
            release(backend);
        std::memcpy(active_path_, request.path, kPathBytes);
        active_path_[kPathBytes - 1] = '\0';
        handle_ = backend.create(active_path_);
        if (handle_ < 0) {
            handle_ = -1;
            failed_ = true;
            ++counts_.failures;
            return;
        }
        failed_ = false;
        ++counts_.starts;
        if (had_live)
            ++counts_.switches;
    }

    if (handle_ >= 0) {
        backend.transform(handle_, request.origin, request.angles);
        if (paused_game_clock && std::isfinite(wall_dt) && wall_dt > 0.0f) {
            backend.simulate_paused(handle_, wall_dt);
            ++counts_.paused_steps;
        }
    }
}

}
