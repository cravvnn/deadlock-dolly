#include "dolly_dense_anim.hpp"
#include "dolly_anim_layers.hpp"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

using namespace dolly;
using namespace dolly::dense_anim;

namespace {

int g_failures = 0;

void check(bool cond, const char* msg) {
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++g_failures;
    }
}

bool near(float a, float b, float eps = 1e-2f) {
    return std::fabs(a - b) <= eps;
}

std::vector<unsigned char> build_wire_payload(std::uint32_t seq, bool has_root) {
    const std::uint32_t bone_count = 2;
    const std::uint32_t frame_count = 3;
    const std::size_t floats_per_frame = (has_root ? 7u : 0u) + bone_count * 4u;
    const std::uint32_t stride_bytes = std::uint32_t(floats_per_frame * sizeof(float));
    const std::uint32_t hashes_off = std::uint32_t(sizeof(WireHeader) + sizeof(StreamDescWire));
    const std::uint32_t frames_off = hashes_off + bone_count * sizeof(std::uint32_t);
    const std::uint32_t total_bytes = frames_off + frame_count * stride_bytes;

    std::vector<unsigned char> buf(total_bytes, 0);
    WireHeader hdr{};
    std::memcpy(hdr.magic, kWireMagic, sizeof(kWireMagic));
    hdr.sequence = seq;
    hdr.abi = kWireAbi;
    hdr.stream_count = 1;
    hdr.total_bytes = total_bytes;
    std::memcpy(buf.data(), &hdr, sizeof(hdr));

    StreamDescWire desc{};
    desc.uid = 17;
    desc.flags = has_root ? kFlagHasRoot : 0u;
    desc.fps = 10.0f;
    desc.start_s = 1.0f;
    desc.duration_s = 0.2f;
    desc.frame_count = frame_count;
    desc.bone_count = bone_count;
    desc.bone_hashes_offset = hashes_off;
    desc.frames_offset = frames_off;
    desc.frame_stride_bytes = stride_bytes;
    std::memcpy(buf.data() + sizeof(WireHeader), &desc, sizeof(desc));

    const std::uint32_t hashes[2] = {rig::bone_key("head"), rig::bone_key("spine_1")};
    std::memcpy(buf.data() + hashes_off, hashes, sizeof(hashes));

    std::vector<float> frames;
    frames.reserve(frame_count * floats_per_frame);
    for (std::uint32_t f = 0; f < frame_count; ++f) {
        const float yaw = float(f) * 30.0f;
        if (has_root) {
            frames.push_back(float(f) * 10.0f);
            frames.push_back(0.0f);
            frames.push_back(5.0f);
            const rig::Quat rq = anim_layers::euler_deg_to_quat(0.0f, yaw, 0.0f);
            frames.push_back(rq.x);
            frames.push_back(rq.y);
            frames.push_back(rq.z);
            frames.push_back(rq.w);
        }
        const rig::Quat q0 = anim_layers::euler_deg_to_quat(0.0f, yaw, 0.0f);
        const rig::Quat q1 = anim_layers::euler_deg_to_quat(float(f) * 15.0f, 0.0f, 0.0f);
        frames.push_back(q0.x);
        frames.push_back(q0.y);
        frames.push_back(q0.z);
        frames.push_back(q0.w);
        frames.push_back(q1.x);
        frames.push_back(q1.y);
        frames.push_back(q1.z);
        frames.push_back(q1.w);
    }
    std::memcpy(buf.data() + frames_off, frames.data(), frames.size() * sizeof(float));
    return buf;
}

void test_decode_and_sample() {
    static_assert(sizeof(WireHeader) == 40, "DLYDNS01 header is 40 bytes");
    static_assert(sizeof(StreamDescWire) == 48, "StreamDescWire is 48 bytes");

    auto raw = build_wire_payload(2u, true);
    DenseBundle bundle;
    check(decode(raw.data(), raw.size(), bundle), "decode valid DLYDNS01 bundle");
    check(bundle.sequence == 2u && bundle.streams.size() == 1, "bundle metadata");
    const DenseStream* s = bundle.find(17u);
    check(s != nullptr && bundle.find(99u) == nullptr, "DenseBundle::find");

    rig::Pose p0;
    check(s && sample_pose(*s, 1.0, p0), "sample at start_s");
    check(near(p0.root_pos[0], 0.0f) && near(p0.root_pos[2], 5.0f), "start root_pos");
    check(p0.bones.size() == 2 && near(p0.bones[0].angles.yaw, 0.0f), "start bone 0");

    // Midpoint between frame 0 (t=1.0) and frame 1 (t=1.1): t=1.05 -> yaw=15, root_x=5, pitch=7.5
    rig::Pose pmid;
    check(s && sample_pose(*s, 1.05, pmid), "sample mid-frame");
    check(near(pmid.root_pos[0], 5.0f, 0.05f), "interpolated root_pos X");
    check(near(pmid.root_rot[1], 15.0f, 0.1f), "slerped root yaw");
    check(pmid.bones.size() == 2 && near(pmid.bones[0].angles.yaw, 15.0f, 0.1f),
          "slerped bone 0 yaw");
    check(pmid.bones.size() == 2 && near(pmid.bones[1].angles.pitch, 7.5f, 0.1f),
          "slerped bone 1 pitch");

    // Clamped past end: frame 2 -> yaw=60, root_x=20
    rig::Pose pend;
    check(s && sample_pose(*s, 9.0, pend), "sample past duration clamps to last frame");
    check(near(pend.root_pos[0], 20.0f, 0.05f), "clamped root_pos X");
    check(pend.bones.size() == 2 && near(pend.bones[0].angles.yaw, 60.0f, 0.1f),
          "clamped bone 0 yaw");
}

void test_rejections() {
    DenseBundle out;
    check(!decode(nullptr, 0, out), "reject null buffer");

    auto raw = build_wire_payload(3u, false); // odd sequence
    check(!decode(raw.data(), raw.size(), out), "reject odd seqlock sequence");

    raw = build_wire_payload(4u, false);
    check(!decode(raw.data(), raw.size() - 4, out), "reject truncated payload");

    raw[0] = 'Z';
    check(!decode(raw.data(), raw.size(), out), "reject bad magic");
}

} // namespace

int main() {
    test_decode_and_sample();
    test_rejections();
    if (g_failures > 0) {
        std::fprintf(stderr, "dense_anim_tests: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("dense_anim_tests: OK\n");
    return 0;
}
