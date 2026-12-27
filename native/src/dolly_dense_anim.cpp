#include "dolly_dense_anim.hpp"
#include "dolly_anim_layers.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace dolly::dense_anim {

const DenseStream* DenseBundle::find(std::uint32_t uid) const noexcept {
    for (const auto& s : streams)
        if (s.uid == uid)
            return &s;
    return nullptr;
}

bool decode(const unsigned char* data, std::size_t size, DenseBundle& out) {
    if (!data || size < sizeof(WireHeader) || size > kMaxMappingBytes)
        return false;
    WireHeader h{};
    std::memcpy(&h, data, sizeof(h));
    if (std::memcmp(h.magic, kWireMagic, sizeof(kWireMagic)) != 0 || h.abi != kWireAbi ||
        (h.sequence & 1u) != 0u || h.stream_count > kMaxStreams || h.total_bytes > size ||
        h.total_bytes < sizeof(WireHeader) + h.stream_count * sizeof(StreamDescWire))
        return false;

    DenseBundle bundle;
    bundle.sequence = h.sequence;
    bundle.streams.reserve(h.stream_count);

    for (std::uint32_t i = 0; i < h.stream_count; ++i) {
        StreamDescWire d{};
        std::memcpy(&d, data + sizeof(WireHeader) + i * sizeof(StreamDescWire), sizeof(d));
        if (!d.uid || !std::isfinite(d.fps) || d.fps < 1.0f || d.fps > 240.0f ||
            !std::isfinite(d.start_s) || d.start_s < 0.0f || !std::isfinite(d.duration_s) ||
            d.duration_s < 0.0f || d.frame_count == 0 || d.bone_count > kMaxBoneNames)
            return false;
        const bool has_root = (d.flags & kFlagHasRoot) != 0u;
        const std::size_t floats_per_frame =
            (has_root ? 7u : 0u) + std::size_t(d.bone_count) * 4u;
        const std::size_t expected_stride = floats_per_frame * sizeof(float);
        if (d.frame_stride_bytes != expected_stride)
            return false;
        const std::size_t hashes_bytes = std::size_t(d.bone_count) * sizeof(std::uint32_t);
        const std::size_t frames_bytes = std::size_t(d.frame_count) * expected_stride;
        if (std::size_t(d.bone_hashes_offset) + hashes_bytes > h.total_bytes ||
            std::size_t(d.frames_offset) + frames_bytes > h.total_bytes)
            return false;

        DenseStream s;
        s.uid = d.uid;
        s.has_root = has_root;
        s.fps = d.fps;
        s.start_s = d.start_s;
        s.duration_s = d.duration_s;
        s.frame_count = d.frame_count;
        s.floats_per_frame = floats_per_frame;
        s.bone_hashes.resize(d.bone_count);
        if (hashes_bytes > 0)
            std::memcpy(s.bone_hashes.data(), data + d.bone_hashes_offset, hashes_bytes);
        s.frame_data.resize(std::size_t(d.frame_count) * floats_per_frame);
        if (frames_bytes > 0)
            std::memcpy(s.frame_data.data(), data + d.frames_offset, frames_bytes);
        bundle.streams.push_back(std::move(s));
    }

    out = std::move(bundle);
    return true;
}

bool sample_pose(const DenseStream& stream, double time, rig::Pose& out_pose) {
    if (stream.frame_count == 0 || stream.floats_per_frame == 0)
        return false;
    const double rel = std::max(0.0, time - double(stream.start_s));
    const double exact_frame = rel * double(stream.fps);
    const std::uint32_t max_idx = stream.frame_count - 1u;
    const std::uint32_t i0 =
        exact_frame <= 0.0 ? 0u : std::min<std::uint32_t>(max_idx, std::uint32_t(exact_frame));
    const std::uint32_t i1 = std::min<std::uint32_t>(max_idx, i0 + 1u);
    const float alpha = i0 == i1 ? 0.0f : float(std::clamp(exact_frame - double(i0), 0.0, 1.0));

    const float* f0 = stream.frame_data.data() + std::size_t(i0) * stream.floats_per_frame;
    const float* f1 = stream.frame_data.data() + std::size_t(i1) * stream.floats_per_frame;
    std::size_t off = 0;

    if (stream.has_root) {
        for (int k = 0; k < 3; ++k) {
            out_pose.root_pos[k] = std::clamp(f0[k] + (f1[k] - f0[k]) * alpha,
                                              -rig::kRootPositionLimit, rig::kRootPositionLimit);
        }
        const rig::Quat q0{f0[3], f0[4], f0[5], f0[6]};
        const rig::Quat q1{f1[3], f1[4], f1[5], f1[6]};
        const rig::Quat qr = anim_layers::quat_slerp(q0, q1, alpha);
        float pitch = 0.0f, yaw = 0.0f, roll = 0.0f;
        anim_layers::quat_to_euler_deg(qr, pitch, yaw, roll);
        out_pose.root_rot[0] = std::clamp(pitch, -rig::kRootAngleLimit, rig::kRootAngleLimit);
        out_pose.root_rot[1] = std::clamp(yaw, -rig::kRootAngleLimit, rig::kRootAngleLimit);
        out_pose.root_rot[2] = std::clamp(roll, -rig::kRootAngleLimit, rig::kRootAngleLimit);
        off = 7u;
    }

    out_pose.bones.clear();
    out_pose.bones.reserve(stream.bone_hashes.size());
    for (std::size_t bi = 0; bi < stream.bone_hashes.size(); ++bi) {
        const std::size_t boff = off + bi * 4u;
        const rig::Quat q0{f0[boff], f0[boff + 1], f0[boff + 2], f0[boff + 3]};
        const rig::Quat q1{f1[boff], f1[boff + 1], f1[boff + 2], f1[boff + 3]};
        const rig::Quat q = anim_layers::quat_slerp(q0, q1, alpha);
        rig::BoneOverride ov{};
        ov.key = stream.bone_hashes[bi];
        anim_layers::quat_to_euler_deg(q, ov.angles.pitch, ov.angles.yaw, ov.angles.roll);
        out_pose.bones.push_back(ov);
    }
    return true;
}

} // namespace dolly::dense_anim
