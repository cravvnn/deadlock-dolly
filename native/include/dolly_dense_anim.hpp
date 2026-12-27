#pragma once
// Lossless mmap Dense Animation Stream Sidecar (`Local\DollyDenseAnim_<pid>`,
// magic "DLYDNS01"): streams 60 Hz Replay-Lift v2 / .bvh mocap joint rotations
// and root motion outside the 64 KiB DLYANM01 page, eliminating the 2,048-row
// pose-key ceiling forever.
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>
#include "dolly_rig_pose.hpp"

namespace dolly::dense_anim {

inline constexpr char kWireMagic[8] = {'D', 'L', 'Y', 'D', 'N', 'S', '0', '1'};
inline constexpr std::uint32_t kWireAbi = 1;
inline constexpr std::size_t kMaxStreams = 16;
inline constexpr std::size_t kMaxBoneNames = 1024;
inline constexpr std::size_t kMaxMappingBytes = 8 * 1024 * 1024; // 8 MiB sidecar cap

inline constexpr std::uint32_t kFlagHasRoot = 1u << 0;

#pragma pack(push, 1)
struct WireHeader {
    char magic[8];
    std::uint32_t sequence;
    std::uint32_t abi;
    std::uint32_t flags;
    std::uint32_t stream_count;
    std::uint32_t total_bytes;
    std::uint32_t reserved[3];
};
struct StreamDescWire {
    std::uint32_t uid;
    std::uint32_t flags;
    float fps;
    float start_s;
    float duration_s;
    std::uint32_t frame_count;
    std::uint32_t bone_count;
    std::uint32_t bone_hashes_offset; // byte offset from start of mapping (uint32_t[bone_count])
    std::uint32_t frames_offset;      // byte offset from start of mapping
    std::uint32_t frame_stride_bytes; // (has_root ? 28 : 0) + bone_count * 16 bytes
    std::uint32_t reserved[2];
};
#pragma pack(pop)

static_assert(sizeof(WireHeader) == 40, "DLYDNS01 header size");
static_assert(offsetof(WireHeader, sequence) == 8, "DLYDNS01 seqlock offset");
static_assert(sizeof(StreamDescWire) == 48, "StreamDescWire is 48 bytes");

struct DenseStream {
    std::uint32_t uid = 0;
    bool has_root = false;
    float fps = 60.0f;
    float start_s = 0.0f;
    float duration_s = 0.0f;
    std::uint32_t frame_count = 0;
    std::vector<std::uint32_t> bone_hashes;
    // Flat frame buffer: per frame [root_pos(3), root_quat(4) if has_root], then bone_count * Quat(4).
    std::vector<float> frame_data;
    std::size_t floats_per_frame = 0;
};

struct DenseBundle {
    std::uint32_t sequence = 0;
    std::vector<DenseStream> streams;

    const DenseStream* find(std::uint32_t uid) const noexcept;
};

bool decode(const unsigned char* data, std::size_t size, DenseBundle& out);

// Sample dense stream at shot time `time` into `out_pose` (bone overrides +
// optional root offset/yaw), slerping adjacent frames cleanly.
bool sample_pose(const DenseStream& stream, double time, rig::Pose& out_pose);

} // namespace dolly::dense_anim
