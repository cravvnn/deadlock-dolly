#pragma once
// The editor's shot timing block (DLYTME01): every cut strip's incoming blend
// and the shot's speed curve keys, for the Anim dock's Cuts lane, the Curves
// dock's Speed group and the Stage Anim dock clock.
//
// dolly/shot_timing.py mirrors this layout (HEADER, BLEND, KEY, WIRE_OFFSET);
// tests assert the two stay in step. Do not wrap this header in a namespace
// named `dolly` (see AGENTS.md rule 1).
//
// Layout, Python struct "<8s6I2d" + 32 x "<2fI" + 64 x "<2fI" (1,200 bytes),
// seqlocked like every block:
//     0  magic[8]       "DLYTME01"
//     8  sequence       odd while writing, even when stable
//    12  abi            kWireAbi (1)
//    16  cut_count      equals DLYCUT01's cut count
//    20  key_count      0..64 speed keys
//    24  flags          0
//    28  reserved       0
//    32  shot_duration  Project.duration (seconds)
//    40  out_duration   output seconds at gain 1 (shot_duration without keys)
//    48  blends[32]     blend_s, effective_s (0 = plays as a hard cut), ease id
//   432  keys[64]       time_s, speed, ease id
//
// Offset: the unused tail of the 8 KiB Anim waveform page, after DLYWAV01
// (+0 .. +4,120) and DLYPFX01 (+4,352 .. +4,504): +4,608 (2,273,792 ..
// 2,274,992), before the Collab page at 2,277,376, so the mapping size does not
// change. DLYCUT01 and DLYTME01 are published one after the other, not
// atomically: a dock uses blends[] only while cut_count matches DLYCUT01.

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

#include "dolly_camera_cuts.hpp"
#include "dolly_post_fx_wire.hpp"
#include "dolly_protocol.hpp"
#include "dolly_speed_curve.hpp"

namespace shot_timing {

constexpr char kWireMagic[8] = {'D', 'L', 'Y', 'T', 'M', 'E', '0', '1'};
constexpr std::uint32_t kWireAbi = 1;
constexpr std::size_t kWireOffset = dolly::kEditorAnimWaveOffset + 4608;
constexpr std::size_t kMaxCuts = dolly::camera_cuts::kMaxCuts;
constexpr std::size_t kMaxSpeedKeys = dolly::speed_curve::kMaxKeys;
constexpr double kBlendMax = dolly::camera_cuts::kBlendMax;
constexpr double kSpeedMin = dolly::speed_curve::kSpeedMin;
constexpr double kSpeedMax = dolly::speed_curve::kSpeedMax;
constexpr double kSpeedKeyGap = dolly::speed_curve::kSpeedKeyGap;

#pragma pack(push, 1)
struct WireBlend {
    float blend_s;
    float effective_s;
    std::uint32_t ease;
};
struct WireSpeedKey {
    float time_s;
    float speed;
    std::uint32_t ease;
};
struct WireBlock {
    char magic[8];
    std::uint32_t sequence;
    std::uint32_t abi;
    std::uint32_t cut_count;
    std::uint32_t key_count;
    std::uint32_t flags;
    std::uint32_t reserved;
    double shot_duration;
    double out_duration;
    WireBlend blends[kMaxCuts];
    WireSpeedKey keys[kMaxSpeedKeys];
};
#pragma pack(pop)
static_assert(sizeof(WireBlend) == 12 && sizeof(WireSpeedKey) == 12,
              "DLYTME01 rows are 12 bytes");
static_assert(sizeof(WireBlock) == 1200, "Python <8s6I2d + 32x<2fI + 64x<2fI layout must match");
static_assert(offsetof(WireBlock, sequence) == 8, "Seqlocked block layout");
static_assert(offsetof(WireBlock, shot_duration) == 32 && offsetof(WireBlock, blends) == 48 &&
                  offsetof(WireBlock, keys) == 432,
              "DLYTME01 field offsets must match");
static_assert(kWireOffset == 2273792, "DLYTME01 offset matches dolly/shot_timing.py WIRE_OFFSET");
static_assert(kWireOffset >= post_fx::kWireOffset + sizeof(post_fx::Wire),
              "DLYTME01 follows DLYPFX01 in the Anim waveform page");
static_assert(kWireOffset + sizeof(WireBlock) <=
                  dolly::kEditorAnimWaveOffset + dolly::kEditorAnimWavePageBytes,
              "DLYTME01 fits the Anim waveform page's tail");
static_assert(kWireOffset + sizeof(WireBlock) <= dolly::kEditorCollabOffset &&
                  kWireOffset + sizeof(WireBlock) <= dolly::kMappingBytes,
              "DLYTME01 ends before the Collab page");

struct Blend {
    float blend = 0;      // authored seconds
    float effective = 0;  // seconds that play (0: a hard cut)
    std::uint32_t ease = 1;
};

struct Config {
    std::uint32_t sequence = 0;
    std::uint32_t cut_count = 0;
    Blend blends[kMaxCuts]{};
    std::vector<dolly::speed_curve::Key> keys;
    double shot_duration = 0;
    double out_duration = 0;

    // The map of the published keys at gain 1 (no keys: an empty map).
    dolly::speed_curve::Map map() const {
        dolly::speed_curve::Map result;
        if (!keys.empty())
            result.compile(keys.data(), keys.size(),
                           shot_duration > 0 ? shot_duration : kSpeedKeyGap);
        return result;
    }
};

// Decodes a stable copy of the block; refuses anything dolly.shot_timing.pack
// would not write.
inline bool decode(const WireBlock& wire, Config& out) {
    if (std::memcmp(wire.magic, kWireMagic, sizeof(kWireMagic)) || wire.abi != kWireAbi ||
        wire.flags || wire.reserved || (wire.sequence & 1u) || wire.cut_count > kMaxCuts ||
        wire.key_count > kMaxSpeedKeys || !std::isfinite(wire.shot_duration) ||
        !std::isfinite(wire.out_duration) || wire.shot_duration < 0 || wire.out_duration < 0)
        return false;
    Config config;
    config.sequence = wire.sequence;
    config.cut_count = wire.cut_count;
    config.shot_duration = wire.shot_duration;
    config.out_duration = wire.out_duration;
    for (std::uint32_t i = 0; i < wire.cut_count; ++i) {
        const WireBlend& row = wire.blends[i];
        if (!std::isfinite(row.blend_s) || !std::isfinite(row.effective_s) || row.blend_s < 0 ||
            row.effective_s < 0 || row.blend_s > kBlendMax + 1e-4 ||
            row.effective_s > row.blend_s + 1e-4 || row.ease >= dolly::camera_cuts::kBlendEases)
            return false;
        config.blends[i] = {row.blend_s, row.effective_s, row.ease};
    }
    double previous = -1e300;
    config.keys.reserve(wire.key_count);
    for (std::uint32_t i = 0; i < wire.key_count; ++i) {
        const WireSpeedKey& row = wire.keys[i];
        if (!std::isfinite(row.time_s) || !std::isfinite(row.speed) || row.time_s < 0 ||
            double(row.time_s) < previous + kSpeedKeyGap - 1e-4 ||
            row.speed < kSpeedMin - 1e-4 || row.speed > kSpeedMax + 1e-4 ||
            row.ease >= dolly::speed_curve::kEases)
            return false;
        previous = row.time_s;
        config.keys.push_back({double(row.time_s), double(row.speed), row.ease});
    }
    out = std::move(config);
    return true;
}

}  // namespace shot_timing
