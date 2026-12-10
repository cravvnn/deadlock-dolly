#pragma once
// Multi-camera cut switcher (dolly/camera_cuts.py): the shot's named cameras
// (Cam A .. Cam H, ids 0..7) and the cut strips on the Anim dock's Camera lane.
//
// The editor publishes DLYCUT01 in the unused gap of the 64 KiB Anim page
// between DLYANM01 (ends at 56,624) and DLYFX001 (57,344), so the shared
// mapping does not grow. The cut-assembled camera itself rides in the path
// viewer (VisualizationPath ABI 5); this block only names the cameras, counts
// their keys and lists the strips for the dock.
//
// Engine-free: the wire decode, the action payload check shared with
// dolly_editor_win.cpp, and the small time helpers the dock uses.
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>
#include "dolly_anim_timeline.hpp"

namespace dolly::camera_cuts {

inline constexpr char kWireMagic[8] = {'D', 'L', 'Y', 'C', 'U', 'T', '0', '1'};
inline constexpr std::uint32_t kWireAbi = 1;
inline constexpr std::size_t kMaxCameras = 8;
inline constexpr std::size_t kMaxCuts = 32;
inline constexpr std::size_t kNameBytes = 24;
inline constexpr std::size_t kPageOffset = 56640;
inline constexpr double kCutMin = 0.05;
inline constexpr double kTimeLimit = 86400.0;

// scene_anim_camera (195) ops in pose[0]; `value` is the camera id. Rename
// carries the new name in pose[1..6] (encode_name).
enum CameraOp : std::uint32_t {
    kCameraSelect = 0,
    kCameraAdd = 1,
    kCameraDelete = 2,
    kCameraRename = 3,
    kCameraOps = 4
};
// A rename's name: at most kNameMaxBytes UTF-8 bytes, zero padded to 24 and
// read as six little-endian uint32 words, each an exact double in pose[1..6].
inline constexpr std::size_t kNameWords = 6;
inline constexpr std::size_t kNameMaxBytes = kNameBytes - 1;
// scene_anim_cut (196) ops in pose[0]; `value` is the camera (add) or cut index.
// Blend: pose[1] = the cut's incoming blend in seconds (0 = a hard cut),
// pose[2] = ease id (0 linear, 1 smooth, 2 ease in, 3 ease out), pose[6] = 1
// merges a drag into one Undo step.
enum CutOp : std::uint32_t { kCutAdd = 0, kCutEdit = 1, kCutSwitch = 2, kCutSplit = 3,
                             kCutDelete = 4, kCutBlend = 5, kCutOps = 6 };
inline constexpr double kBlendMax = 5.0;
inline constexpr std::uint32_t kBlendEases = 4;

#pragma pack(push, 1)
struct WireCut {
    std::uint32_t cam_id;
    float start;
    float duration;
};
// Flat, so the seqlock sequence is a top-level member at offset 8.
struct WireBlock {
    char magic[8];
    std::uint32_t sequence;
    std::uint32_t abi;
    std::uint32_t active;
    std::uint32_t camera_mask;
    std::uint32_t cut_count;
    std::uint32_t flags;
    std::uint32_t keys[kMaxCameras];
    char names[kMaxCameras][kNameBytes];
    WireCut cuts[kMaxCuts];
};
#pragma pack(pop)
static_assert(sizeof(WireCut) == 12, "DLYCUT01 cut is 12 bytes");
static_assert(sizeof(WireBlock) == 640, "DLYCUT01 block is 640 bytes");
static_assert(kPageOffset >= sizeof(anim::WireBlock), "DLYCUT01 follows DLYANM01");
static_assert(kPageOffset + sizeof(WireBlock) <= 57344, "DLYCUT01 ends before DLYFX001");

struct Cut {
    std::uint32_t cam_id = 0;
    float start = 0, duration = 0;
    double end() const noexcept { return double(start) + double(duration); }
};

struct Config {
    std::uint32_t sequence = 0;
    std::uint32_t active = 0;
    std::uint32_t camera_mask = 1;
    std::uint32_t keys[kMaxCameras]{};
    char names[kMaxCameras][kNameBytes]{};
    std::vector<Cut> cuts;

    bool has(std::uint32_t id) const noexcept {
        return id < kMaxCameras && (camera_mask >> id & 1u);
    }
    unsigned camera_count() const noexcept {
        unsigned count = 0;
        for (std::uint32_t id = 0; id < kMaxCameras; ++id)
            count += has(id) ? 1u : 0u;
        return count;
    }
    // More than the default single Cam A: the dock shows the Cuts lane.
    bool multicam() const noexcept { return camera_count() > 1 || !cuts.empty(); }
    const char* name(std::uint32_t id) const noexcept {
        return id < kMaxCameras && names[id][0] ? names[id] : "Cam";
    }
    // The next free camera id, or kMaxCameras when all eight exist.
    std::uint32_t next_free() const noexcept {
        for (std::uint32_t id = 0; id < kMaxCameras; ++id)
            if (!has(id))
                return id;
        return std::uint32_t(kMaxCameras);
    }
    // The cut strip owning `time` (a strip owns its end unless the next
    // starts there), or -1. Mirrors Project.cut_at.
    int cut_at(double time) const noexcept {
        int found = -1;
        for (std::size_t i = 0; i < cuts.size(); ++i)
            if (double(cuts[i].start) <= time)
                found = int(i);
        if (found >= 0 && time > cuts[std::size_t(found)].end() + 1e-6)
            return -1;
        return found;
    }
    // The free span [low, high] around `time` that a new strip could fill.
    void free_span(double time, double& low, double& high) const noexcept {
        low = 0.0;
        high = kTimeLimit;
        for (const Cut& cut : cuts) {
            if (cut.end() <= time + 1e-6)
                low = std::max(low, cut.end());
            else if (double(cut.start) >= time - 1e-6)
                high = std::min(high, double(cut.start));
        }
    }
};

// The latest camera cut strip end (0 without cuts): the Anim timeline's cuts_end.
inline double content_end(const Config& config) noexcept {
    double end = 0.0;
    for (const Cut& cut : config.cuts) {
        const double value = cut.end();
        if (std::isfinite(value))
            end = std::max(end, value);
    }
    return end;
}

inline bool decode(const WireBlock& block, Config& out) noexcept {
    if (std::memcmp(block.magic, kWireMagic, sizeof(kWireMagic)) != 0 ||
        block.abi != kWireAbi || block.flags != 0 || (block.sequence & 1u) ||
        block.cut_count > kMaxCuts || !(block.camera_mask & 1u) ||
        (block.camera_mask >> kMaxCameras) != 0 || block.active >= kMaxCameras ||
        !(block.camera_mask >> block.active & 1u))
        return false;
    Config config;
    config.sequence = block.sequence;
    config.active = block.active;
    config.camera_mask = block.camera_mask;
    for (std::size_t id = 0; id < kMaxCameras; ++id) {
        config.keys[id] = config.has(std::uint32_t(id)) ? block.keys[id] : 0u;
        if (config.has(std::uint32_t(id))) {
            std::memcpy(config.names[id], block.names[id], kNameBytes);
            config.names[id][kNameBytes - 1] = '\0';
        }
    }
    try {
        config.cuts.reserve(block.cut_count);
        double previous_end = 0.0;
        for (std::uint32_t i = 0; i < block.cut_count; ++i) {
            const WireCut& raw = block.cuts[i];
            if (!config.has(raw.cam_id) || !std::isfinite(raw.start) ||
                !std::isfinite(raw.duration) || raw.start < 0.0f ||
                double(raw.duration) < kCutMin - 1e-4 ||
                double(raw.start) + double(raw.duration) > kTimeLimit ||
                double(raw.start) < previous_end - 1e-3)
                return false;
            config.cuts.push_back({raw.cam_id, raw.start, raw.duration});
            previous_end = config.cuts.back().end();
        }
    } catch (...) {
        return false;
    }
    out = std::move(config);
    return true;
}

// The camera after `id` in the shot (cycling Cam A -> Cam B -> ...), or `id`
// itself when it is the only one.
inline std::uint32_t next_camera(const Config& config, std::uint32_t id) noexcept {
    for (std::uint32_t step = 1; step <= kMaxCameras; ++step) {
        const std::uint32_t candidate = (id + step) % std::uint32_t(kMaxCameras);
        if (config.has(candidate))
            return candidate;
    }
    return id;
}

// The camera playback shows at `time` (mirrors Project.playback_camera_at):
// without cut strips, or soloed, the edited camera; with cuts the strip
// covering `time` decides and uncovered time plays Cam A. A camera without
// keys falls back to Cam A, then the edited camera, then any with keys.
inline std::uint32_t playback_camera(const Config& config, double time, bool solo) noexcept {
    if (solo || config.cuts.empty())
        return config.active;
    const int index = config.cut_at(time);
    const std::uint32_t wanted = index >= 0 ? config.cuts[std::size_t(index)].cam_id : 0u;
    const std::uint32_t order[3] = {wanted, 0u, config.active};
    for (std::uint32_t id : order)
        if (config.has(id) && config.keys[id])
            return id;
    for (std::uint32_t id = 0; id < kMaxCameras; ++id)
        if (config.has(id) && config.keys[id])
            return id;
    return wanted;
}

// The 3D frustum's badge: the evaluated camera's name upper-cased ("CAM A")
// on multi-camera shots, "CAM" otherwise. Always NUL-terminated.
inline void frustum_tag(const Config* config, double time, bool solo, char* out,
                        std::size_t size) noexcept {
    if (!out || !size)
        return;
    const char* name = "CAM";
    if (config && config->multicam())
        name = config->name(playback_camera(*config, time, solo));
    const std::size_t limit = std::min<std::size_t>(size - 1, 16);
    std::size_t n = 0;
    while (name[n] && n < limit) {
        const unsigned char b = static_cast<unsigned char>(name[n]);
        std::size_t seq = 1;
        if ((b & 0xE0u) == 0xC0u)
            seq = 2;
        else if ((b & 0xF0u) == 0xE0u)
            seq = 3;
        else if ((b & 0xF8u) == 0xF0u)
            seq = 4;
        if (n + seq > limit)
            break;
        for (std::size_t j = 0; j < seq; ++j) {
            if (!name[n + j]) {
                out[n] = '\0';
                return;
            }
            const char c = name[n + j];
            out[n + j] = (seq == 1 && c >= 'a' && c <= 'z') ? char(c - 'a' + 'A') : c;
        }
        n += seq;
    }
    out[n] = '\0';
}

// What the Cuts lane's + Cut pill does at the playhead `now`: inside a cut
// strip (at least kCutMin from either end) it splits that strip and hands
// the second half to the next camera; in a gap (or right at a strip's end) it
// adds a strip of the edited camera filling up to 3 s of the free span.
// `ok` is false when neither fits (too close to an edge, or no room left).
struct PlusCut {
    bool ok = false;
    bool split = false;
    std::uint32_t value = 0;  // the cut index (split) or the camera (add)
    double pose[7]{};         // the scene_anim_cut payload
};

inline PlusCut plan_plus_cut(const Config& config, double now, double shot_end) noexcept {
    PlusCut plan;
    if (!std::isfinite(now) || now < 0 || now > kTimeLimit ||
        config.cuts.size() >= kMaxCuts)
        return plan;
    const auto round4 = [](double v) { return std::round(v * 10000.0) / 10000.0; };
    for (std::size_t i = 0; i < config.cuts.size(); ++i) {
        const Cut& cut = config.cuts[i];
        if (!(double(cut.start) <= now + 1e-6 && now < cut.end() - 1e-6))
            continue;
        // Inside this strip: split it, unless the playhead hugs an edge.
        const double at = round4(now);
        if (at < double(cut.start) + kCutMin - 1e-9 || at > cut.end() - kCutMin + 1e-9)
            return plan;
        const std::uint32_t next = next_camera(config, cut.cam_id);
        plan.ok = true;
        plan.split = true;
        plan.value = std::uint32_t(i);
        plan.pose[0] = kCutSplit;
        plan.pose[1] = at;
        plan.pose[2] = next == cut.cam_id ? 0.0 : double(next) + 1.0;
        return plan;
    }
    double low = 0.0, high = 0.0;
    config.free_span(now, low, high);
    const double length = std::min({high - now, 3.0, std::max(shot_end - now, 0.5)});
    if (!(length >= kCutMin))
        return plan;
    plan.ok = true;
    plan.value = config.active;
    plan.pose[0] = kCutAdd;
    plan.pose[1] = round4(now);
    plan.pose[2] = round4(length);
    return plan;
}

// A camera name the shot accepts (dolly.path.validate_camera_name): 1..23
// bytes of valid UTF-8 (no overlong form, surrogate or code point past
// U+10FFFF), no control character (C0, DEL) and not only spaces.
inline bool valid_name(const char* text, std::size_t length) noexcept {
    if (!text || length == 0 || length > kNameMaxBytes)
        return false;
    bool visible = false;
    for (std::size_t i = 0; i < length;) {
        const auto lead = static_cast<unsigned char>(text[i]);
        std::uint32_t code = 0;
        std::size_t extra = 0;
        if (lead < 0x80) {
            code = lead;
        } else if (lead >= 0xC2 && lead <= 0xDF) {
            code = lead & 0x1Fu;
            extra = 1;
        } else if (lead >= 0xE0 && lead <= 0xEF) {
            code = lead & 0x0Fu;
            extra = 2;
        } else if (lead >= 0xF0 && lead <= 0xF4) {
            code = lead & 0x07u;
            extra = 3;
        } else {
            return false;
        }
        for (std::size_t k = 1; k <= extra; ++k) {
            if (i + k >= length)
                return false;
            const auto next = static_cast<unsigned char>(text[i + k]);
            if ((next & 0xC0u) != 0x80u)
                return false;
            code = (code << 6) | (next & 0x3Fu);
        }
        if ((extra == 2 && code < 0x800) || (extra == 3 && (code < 0x10000 || code > 0x10FFFF)) ||
            (code >= 0xD800 && code <= 0xDFFF) || code < 0x20 || code == 0x7F)
            return false;
        if (code != 0x20 && code != 0xA0 && code != 0x3000)
            visible = true;
        i += extra + 1;
    }
    return visible;
}

// `name` (NUL-terminated) into the six rename words; false (and `out`
// untouched) for a name valid_name refuses.
inline bool encode_name(const char* name, double out[kNameWords]) noexcept {
    if (!name || !out)
        return false;
    const std::size_t length = std::strlen(name);
    if (!valid_name(name, length))
        return false;
    unsigned char bytes[kNameWords * 4]{};
    std::memcpy(bytes, name, length);
    for (std::size_t word = 0; word < kNameWords; ++word) {
        const std::uint32_t value =
            std::uint32_t(bytes[word * 4]) | std::uint32_t(bytes[word * 4 + 1]) << 8 |
            std::uint32_t(bytes[word * 4 + 2]) << 16 | std::uint32_t(bytes[word * 4 + 3]) << 24;
        out[word] = double(value);
    }
    return true;
}

// The six rename words back into a NUL-terminated name; false (and `out`
// untouched) for a word that is not an exact uint32, a NUL followed by more
// bytes, a 24th byte, or a name valid_name refuses.
inline bool decode_name(const double words[kNameWords], char (&out)[kNameBytes]) noexcept {
    if (!words)
        return false;
    unsigned char bytes[kNameWords * 4]{};
    for (std::size_t word = 0; word < kNameWords; ++word) {
        const double value = words[word];
        if (!std::isfinite(value) || value < 0 || value > 4294967295.0 ||
            value != std::floor(value))
            return false;
        const auto bits = std::uint32_t(value);
        for (std::size_t at = 0; at < 4; ++at)
            bytes[word * 4 + at] = static_cast<unsigned char>(bits >> (8 * at));
    }
    std::size_t length = 0;
    while (length < sizeof(bytes) && bytes[length])
        ++length;
    for (std::size_t i = length; i < sizeof(bytes); ++i)
        if (bytes[i])
            return false;
    if (length > kNameMaxBytes || !valid_name(reinterpret_cast<const char*>(bytes), length))
        return false;
    std::memcpy(out, bytes, length);
    out[length] = '\0';
    return true;
}

// The payload check of scene_anim_camera (kind 0) and scene_anim_cut (kind 1),
// mirrored by dolly.camera_cuts.valid_action. `pose` holds 7 values.
inline bool valid_action(unsigned kind, double value, const double* pose) noexcept {
    if (kind > 1 || !pose || !std::isfinite(value) || value != std::floor(value) || value < 0 ||
        value >= double(kind == 0 ? kMaxCameras : kMaxCuts))
        return false;
    for (int i = 0; i < 7; ++i)
        if (!std::isfinite(pose[i]))
            return false;
    const double op = pose[0];
    if (op != std::floor(op) || op < 0 || op >= double(kind == 0 ? kCameraOps : kCutOps))
        return false;
    auto zero = [&](int from, int to) {
        for (int i = from; i < to; ++i)
            if (pose[i] != 0.0)
                return false;
        return true;
    };
    if (kind == 0) {
        if (std::uint32_t(op) != kCameraRename)
            return zero(1, 7);
        char name[kNameBytes]{};
        return decode_name(pose + 1, name);
    }
    const auto cut_op = std::uint32_t(op);
    if (cut_op == kCutAdd || cut_op == kCutEdit)
        return pose[1] >= 0 && pose[1] <= kTimeLimit && pose[2] >= kCutMin - 1e-6 &&
               pose[2] <= kTimeLimit && zero(3, 6) && (pose[6] == 0 || pose[6] == 1) &&
               (cut_op == kCutEdit || pose[6] == 0);
    if (cut_op == kCutSwitch)
        return pose[1] == std::floor(pose[1]) && pose[1] >= 0 && pose[1] < double(kMaxCameras) &&
               zero(2, 7);
    // Split: pose[2] = 1 + the camera of the second half (0 keeps the cut's).
    if (cut_op == kCutSplit)
        return pose[1] >= 0 && pose[1] <= kTimeLimit && pose[2] == std::floor(pose[2]) &&
               pose[2] >= 0 && pose[2] <= double(kMaxCameras) && zero(3, 7);
    if (cut_op == kCutBlend)
        return pose[1] >= 0 && pose[1] <= kBlendMax && pose[2] == std::floor(pose[2]) &&
               pose[2] >= 0 && pose[2] <= double(kBlendEases - 1) && zero(3, 6) &&
               (pose[6] == 0 || pose[6] == 1);
    return zero(1, 7);
}

}  // namespace dolly::camera_cuts
