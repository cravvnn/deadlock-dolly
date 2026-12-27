#include "dolly_anim_layers.hpp"
#include "dolly_protocol.hpp"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>

using namespace dolly;
using namespace dolly::anim_layers;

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

void test_wire_layout_and_decode() {
    static_assert(kEditorAnimLayersOffset == 2400256, "DLYLAY01 page offset");
    static_assert(kMappingBytes == 2531328, "Total mapping bytes with DLYLAY01");
    static_assert(sizeof(WireHeader) == 40, "WireHeader is 40 bytes");
    static_assert(sizeof(LayerWireDesc) == 56, "LayerWireDesc is 56 bytes");
    static_assert(sizeof(WeightKeyWire) == 12, "WeightKeyWire is 12 bytes");
    static_assert(sizeof(PoseKeyWire) == 20, "PoseKeyWire is 20 bytes");
    static_assert(sizeof(WireBlock) <= kPageBytes, "WireBlock fits 128 KiB page");

    auto block = std::make_unique<WireBlock>();
    std::memset(block.get(), 0, sizeof(WireBlock));
    std::memcpy(block->header.magic, kWireMagic, sizeof(kWireMagic));
    block->header.sequence = 4;
    block->header.abi = kWireAbi;
    block->header.layer_count = 1;
    block->header.weight_key_count = 2;
    block->header.pose_key_count = 1;
    block->header.pose_row_count = 1;

    LayerWireDesc& d = block->layers[0];
    d.layer_id = 7;
    d.uid = 42;
    d.flags = kLayerAdditive | kLayerActive | (std::uint32_t(LayerMask::UpperBody) << kLayerMaskShift);
    d.order = 0;
    d.weight = 0.75f;
    d.first_weight_key = 0;
    d.weight_key_count = 2;
    d.first_pose_key = 0;
    d.pose_key_count = 1;
    std::memcpy(d.name, "Breath", 7);

    block->weight_keys[0] = WeightKeyWire{0.0f, 0.0f, 0u};
    block->weight_keys[1] = WeightKeyWire{1.0f, 1.0f, 0u};

    block->pose_keys[0] = PoseKeyWire{99u, 0.5f, 1u, 0u, 1u};
    // Control 0 (HeadPitch) = 20 deg -> key = 0, value[0] = 20.0f
    block->rows[0].key = 0u;
    block->rows[0].value[0] = 20.0f;

    LayerStack stack;
    check(decode(*block, stack), "decode valid DLYLAY01 block");
    check(stack.sequence == 4u && stack.rejected == 0u, "sequence & zero rejections");
    check(stack.has_layers(42u), "has_layers(42)");
    check(!stack.has_layers(99u), "!has_layers(99)");
    const Layer* act = stack.active_layer(42u);
    check(act != nullptr && act->layer_id == 7u, "active_layer finds layer 7");
    check(act && act->name == "Breath", "layer name decoded");
    check(act && act->mode == LayerMode::Additive, "layer mode additive");
    check(act && act->mask == LayerMask::UpperBody, "layer mask UpperBody");
    check(act && act->pose_keys.size() == 1 && act->pose_keys[0].key_id == 99u, "pose key_id decoded");
    check(act && near(evaluate_layer_weight(*act, 0.5), 0.375f, 1e-3f),
          "weight curve evaluated and multiplied by base weight");

    // Odd sequence or bad magic must fail decode.
    block->header.sequence = 5;
    LayerStack bad;
    check(!decode(*block, bad), "reject odd seqlock sequence");
    block->header.sequence = 6;
    block->header.magic[0] = 'X';
    check(!decode(*block, bad), "reject invalid magic");
}

void test_solo_mute_and_modes() {
    LayerStack stack;
    Layer l1;
    l1.layer_id = 1;
    l1.uid = 10;
    l1.mode = LayerMode::Override;
    l1.mask = LayerMask::Full;
    l1.order = 0;
    l1.weight = 1.0f;
    rig::Pose p1;
    p1.controls[std::size_t(rig::Control::HeadPitch)] = 20.0f;
    l1.pose_keys.push_back(LayerPoseKey{1u, 0.0, 0u, p1});

    Layer l2;
    l2.layer_id = 2;
    l2.uid = 10;
    l2.mode = LayerMode::Additive;
    l2.mask = LayerMask::Full;
    l2.order = 1;
    l2.weight = 0.5f;
    rig::Pose p2;
    p2.controls[std::size_t(rig::Control::HeadPitch)] = 10.0f;
    l2.pose_keys.push_back(LayerPoseKey{2u, 0.0, 0u, p2});

    stack.layers = {l1, l2};
    rig::Pose base;
    base.controls[std::size_t(rig::Control::HeadPitch)] = -10.0f;

    // Override(20) then Additive(+10 * 0.5) => 25.0
    rig::Pose out = evaluate_stack(stack, 10u, 0.0, base);
    check(near(out.controls[std::size_t(rig::Control::HeadPitch)], 25.0f, 1e-2f),
          "override followed by weighted additive composes to 25");

    // Solo on L2 silences L1 => base(-10) + 10*0.5 = -5
    stack.layers[1].solo = true;
    out = evaluate_stack(stack, 10u, 0.0, base);
    check(near(out.controls[std::size_t(rig::Control::HeadPitch)], -5.0f, 1e-2f),
          "solo on L2 silences non-solo L1");

    // Muted solo on L2 must NOT silence L1 (Solo > Mute dominance means muted solo is inactive)
    stack.layers[1].muted = true;
    out = evaluate_stack(stack, 10u, 0.0, base);
    check(near(out.controls[std::size_t(rig::Control::HeadPitch)], 20.0f, 1e-2f),
          "muted solo layer does not silence L1");
}

void test_masks_and_so3_bones() {
    check(mask_allows_control(LayerMask::Full, int(rig::Control::LegStrideL)), "Full allows legs");
    check(!mask_allows_control(LayerMask::UpperBody, int(rig::Control::LegStrideL)),
          "UpperBody blocks legs");
    check(mask_allows_control(LayerMask::LowerBody, int(rig::Control::LegStrideL)),
          "LowerBody allows legs");
    check(mask_allows_control(LayerMask::Arms, int(rig::Control::ElbowR)), "Arms allows elbow");
    check(!mask_allows_control(LayerMask::Arms, int(rig::Control::HeadYaw)), "Arms blocks head");
    check(mask_allows_control(LayerMask::Head, int(rig::Control::HeadYaw)), "Head allows head");
    check(!mask_allows_control(LayerMask::Face, int(rig::Control::HeadYaw)), "Face blocks body controls");
    check(mask_allows_face(LayerMask::Face), "Face allows face details");
    check(mask_allows_hands(LayerMask::Arms), "Arms allows hands");
    check(!mask_allows_hands(LayerMask::LowerBody), "LowerBody blocks hands");

    // SO(3) Euler <-> Quat roundtrip and additive quaternion composition.
    const rig::Quat q = euler_deg_to_quat(15.0f, -30.0f, 22.5f);
    float p = 0.0f, y = 0.0f, r = 0.0f;
    quat_to_euler_deg(q, p, y, r);
    check(near(p, 15.0f, 1e-2f) && near(y, -30.0f, 1e-2f) && near(r, 22.5f, 1e-2f),
          "Euler <-> Quat roundtrip accurate");

    const std::uint32_t bk = rig::bone_key("spine_2");
    rig::Pose base;
    base.set_bone(bk, rig::BoneAngles{0.0f, 20.0f, 0.0f});

    LayerStack stack;
    Layer l;
    l.layer_id = 1;
    l.uid = 5;
    l.mode = LayerMode::Additive;
    l.mask = LayerMask::UpperBody;
    l.weight = 0.5f;
    rig::Pose lp;
    lp.set_bone(bk, rig::BoneAngles{0.0f, 40.0f, 0.0f});
    l.pose_keys.push_back(LayerPoseKey{1u, 0.0, 0u, lp});
    stack.layers.push_back(l);

    rig::Pose composed = evaluate_stack(stack, 5u, 0.0, base);
    check(!composed.bones.empty() && near(composed.bones[0].angles.yaw, 40.0f, 0.25f),
          "Additive SO(3) bone yaw 20 + 0.5*40 = 40 deg");
}

} // namespace

int main() {
    test_wire_layout_and_decode();
    test_solo_mute_and_modes();
    test_masks_and_so3_bones();
    if (g_failures > 0) {
        std::fprintf(stderr, "anim_layers_tests: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("anim_layers_tests: OK\n");
    return 0;
}
