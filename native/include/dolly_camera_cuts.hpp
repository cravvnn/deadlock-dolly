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

// scene_anim_camera (195) ops in pose[0]; `value` is the camera id.
enum CameraOp : std::uint32_t { kCameraSelect = 0, kCameraAdd = 1, kCameraDelete = 2,
                                 kCameraOps = 3 };
// scene_anim_cut (196) ops in pose[0]; `value` is the camera (add) or cut index.
enum CutOp : std::uint32_t { kCutAdd = 0, kCutEdit = 1, kCutSwitch = 2, kCutSplit = 3,
                             kCutDelete = 4, kCutOps = 5 };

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
    if (kind == 0)
        return zero(1, 7);
    const auto cut_op = std::uint32_t(op);
    if (cut_op == kCutAdd || cut_op == kCutEdit)
        return pose[1] >= 0 && pose[1] <= kTimeLimit && pose[2] >= kCutMin - 1e-6 &&
               pose[2] <= kTimeLimit && zero(3, 6) && (pose[6] == 0 || pose[6] == 1) &&
               (cut_op == kCutEdit || pose[6] == 0);
    if (cut_op == kCutSwitch)
        return pose[1] == std::floor(pose[1]) && pose[1] >= 0 && pose[1] < double(kMaxCameras) &&
               zero(2, 7);
    if (cut_op == kCutSplit)
        return pose[1] >= 0 && pose[1] <= kTimeLimit && zero(2, 7);
    return zero(1, 7);
}

}  // namespace dolly::camera_cuts
