#include "dolly_attach.hpp"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace {

int fail(const char* msg) {
    std::cerr << "FAIL: " << msg << "\n";
    return 1;
}

template <typename T> void push_val(std::vector<std::uint8_t>& buf, const T& v) {
    const auto* p = reinterpret_cast<const std::uint8_t*>(&v);
    buf.insert(buf.end(), p, p + sizeof(T));
}

}  // namespace

int main() {
    // 1. DLYATT01 v5 loads Dead-Eyes + Free-Aim bits and rejects Rigid|FreeAim conflict.
    {
        std::vector<std::uint8_t> block;
        const char magic[8] = {'D', 'L', 'Y', 'A', 'T', 'T', '0', '1'};
        block.insert(block.end(), magic, magic + 8);
        push_val<std::uint32_t>(block, 5u);
        push_val<std::uint32_t>(block, 0u);
        push_val<std::uint32_t>(block, 1u);
        push_val<double>(block, 0.0);
        push_val<double>(block, 4.0);
        push_val<std::uint32_t>(block, dolly::kAttachEnabled | dolly::kAttachDeadEyesHold |
                                           dolly::kAttachFreeAim);
        push_val<std::uint32_t>(block, 0u);  // eyes
        push_val<std::uint32_t>(block, 1001u);
        push_val<std::uint32_t>(block, 7u);
        push_val<std::uint64_t>(block, 0x12345678ull);
        for (int i = 0; i < 6; ++i)
            push_val<double>(block, 0.0);
        push_val<double>(block, 0.0);
        push_val<std::uint64_t>(block, 0ull);
        push_val<double>(block, 0.0);

        dolly::AttachTrack track;
        std::string err;
        if (!track.load(block.data(), block.size(), 4.0, err))
            return fail(err.c_str());
        const auto* seg = track.at(1.0);
        if (!seg || !(seg->flags & dolly::kAttachDeadEyesHold) ||
            !(seg->flags & dolly::kAttachFreeAim))
            return fail("DLYATT01 v5 flags did not survive load");

        // Mutually exclusive Rigid + FreeAim must fail closed.
        std::uint32_t bad_flags = dolly::kAttachEnabled | dolly::kAttachRigid | dolly::kAttachFreeAim;
        std::memcpy(&block[20 + 16], &bad_flags, sizeof(bad_flags));
        dolly::AttachTrack bad;
        if (bad.load(block.data(), block.size(), 4.0, err))
            return fail("DLYATT01 v5 accepted mutually exclusive Rigid + FreeAim");
    }

    // 2. Free-Aim rides target eye position while Dolly's authored orientation owns aim.
    {
        dolly::AttachSample sample{};
        sample.valid = true;
        sample.point = dolly::AttachPoint::eyes;
        sample.target.handle = 55u;
        sample.origin = {100.0, 200.0, 50.0};
        sample.eye_local = {0.0, 0.0, 64.0};
        sample.angles = {0.0, 120.0, 0.0};
        sample.aim = {25.0, 120.0, 10.0};

        dolly::AttachSegment seg{};
        seg.flags = dolly::kAttachEnabled | dolly::kAttachFreeAim;
        seg.point = dolly::AttachPoint::eyes;
        seg.target.handle = 55u;
        seg.offset = {0.0, 0.0, 0.0, 5.0, -10.0, 2.0};

        dolly::CameraPose out{0.0, 0.0, 0.0, -15.0, 45.0, 1.0, 90.0};
        if (!dolly::resolve_attach_pose(sample, seg, out))
            return fail("Free-Aim resolve_attach_pose failed");
        if (std::fabs(out[0] - 100.0) > 1e-6 || std::fabs(out[1] - 200.0) > 1e-6 ||
            std::fabs(out[2] - 114.0) > 1e-6)
            return fail("Free-Aim position did not track target eye origin");
        if (std::fabs(out[3] - (-10.0)) > 1e-6 || std::fabs(out[4] - 35.0) > 1e-6 ||
            std::fabs(out[5] - 3.0) > 1e-6)
            return fail("Free-Aim orientation did not stay under Dolly authored control");

        // 2b. Free-Aim preview motion must apply mouse deltas 1:1 with zero drift over 60 frames.
        dolly::AttachSmoothing smooth{};
        dolly::CameraPose offsets{0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 90.0};
        const std::array<double, 3> base_angles{12.0, 45.0, 0.0};
        seg.offset = {0.0, 0.0, 0.0, 0.0, 0.0, 0.0};
        dolly::CameraPose live{0.0, 0.0, 0.0, base_angles[0], base_angles[1], base_angles[2], 90.0};
        for (int frame = 0; frame < 60; ++frame) {
            dolly::CameraPose pre = live;
            for (int a = 0; a < 3; ++a)
                pre[a + 3] = base_angles[a];
            if (!dolly::resolve_attach_pose(sample, seg, pre))
                return fail("Free-Aim preview pre-flight resolve failed");
            dolly::CameraPose after = pre;
            if (frame == 0) {
                after[3] += 3.5;
                after[4] -= 7.25;
            }
            if (!dolly::attach_apply_camera_motion(sample, seg, pre, after, offsets))
                return fail("Free-Aim attach_apply_camera_motion failed");
            for (int i = 0; i < 6; ++i)
                seg.offset[i] = offsets[i];
            dolly::CameraPose composed = live;
            for (int a = 0; a < 3; ++a)
                composed[a + 3] = base_angles[a];
            if (!dolly::resolve_attach_view(sample, seg, composed, smooth, 1.0 / 120.0))
                return fail("Free-Aim preview resolve_attach_view failed");
            live = composed;
        }
        if (std::fabs(live[3] - 15.5) > 1e-5 || std::fabs(live[4] - 37.75) > 1e-5)
            return fail("Free-Aim mouse delta drifted or amplified across frames");
    }

    // 3. Dead-Eyes Hold: latches on m_lifeState == 2 and resists >300u respawn teleport.
    {
        dolly::AttachDeadEyesState st{};
        dolly::AttachSegment seg{};
        seg.flags = dolly::kAttachEnabled | dolly::kAttachDeadEyesHold;
        dolly::AttachSample s{};
        s.valid = true;
        s.target.handle = 99u;
        s.origin = {100.0, 200.0, 64.0};
        s.angles = {0.0, 90.0, 0.0};
        s.aim = s.angles;

        if (!st.apply(seg, true, 0u, 1.0 / 60.0, s) || st.latched)
            return fail("Alive frame should not latch Dead-Eyes");

        // H6: Alive hero blink / teleporter > 300u must NOT freeze the camera!
        dolly::AttachSample blink = s;
        blink.origin = {600.0, 200.0, 64.0};
        if (!st.apply(seg, true, 0u, 1.0 / 60.0, blink) || st.latched ||
            std::fabs(blink.origin[0] - 600.0) > 1e-6)
            return fail("Alive teleport incorrectly latched Dead-Eyes");
        s = blink;

        // Target dies (m_lifeState == 2) and moves away -> holds pre-death pose.
        dolly::AttachSample dead = s;
        dead.origin = {620.0, 210.0, 30.0};
        if (!st.apply(seg, true, 2u, 1.0 / 60.0, dead) || !st.latched)
            return fail("Death did not latch Dead-Eyes Hold");
        if (std::fabs(dead.origin[0] - 600.0) > 1e-6)
            return fail("Dead-Eyes Hold did not freeze origin on death");

        // Respawn teleport > 300 u away -> stays latched, never whips to spawn!
        dolly::AttachSample respawn = s;
        respawn.origin = {5000.0, 5000.0, 64.0};
        if (!st.apply(seg, true, 0u, 1.0 / 60.0, respawn) || !st.latched ||
            std::fabs(respawn.origin[0] - 600.0) > 1e-6)
            return fail("Dead-Eyes Hold failed to block respawn teleport");

        // Sample disappearance mid-shot -> still succeeds using latched pose.
        dolly::AttachSample gone{};
        if (!st.apply(seg, false, 2u, 1.0 / 60.0, gone) || !gone.valid ||
            std::fabs(gone.origin[0] - 600.0) > 1e-6)
            return fail("Dead-Eyes Hold failed when pawn disappeared");
    }

    // 4. Dead-Eyes Ragdoll: follows falling head smoothly, blocks >300u respawn jump.
    {
        dolly::AttachDeadEyesState st{};
        dolly::AttachSegment seg{};
        seg.flags = dolly::kAttachEnabled | dolly::kAttachDeadEyesRagdoll;
        dolly::AttachSample s{};
        s.valid = true;
        s.target.handle = 77u;
        s.origin = {0.0, 0.0, 70.0};
        s.angles = {0.0, 0.0, 0.0};
        s.aim = s.angles;
        if (!st.apply(seg, true, 0u, 1.0 / 60.0, s))
            return fail("Ragdoll alive seed failed");

        dolly::AttachSample falling = s;
        falling.origin = {10.0, 0.0, 20.0};
        if (!st.apply(seg, true, 1u, 1.0 / 60.0, falling) || !st.latched)
            return fail("Ragdoll did not latch on LIFE_DYING");
        if (!(falling.origin[2] < 70.0 && falling.origin[2] > 20.0))
            return fail("Ragdoll did not smoothly track falling head");

        dolly::AttachSample teleport = falling;
        teleport.origin = {4000.0, 0.0, 70.0};
        const double z_before = falling.origin[2];
        if (!st.apply(seg, true, 0u, 1.0 / 60.0, teleport) ||
            std::fabs(teleport.origin[2] - z_before) > 1e-3)
            return fail("Ragdoll failed to guard >300u respawn teleport");
    }

    std::cout << "dead_eyes_attach_tests OK\n";
    return 0;
}
