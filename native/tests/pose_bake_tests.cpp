// Engine-free C++ DollyBake tests: synthetic skeleton + limb IK + 46-channel
// FACS morphs + cloth prewarm + stage constraints + DLYBAK01 binary round-trip
// + C ABI dolly_bake_scene() verification.
#include "dolly_pose_bake.hpp"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using namespace dolly;
using namespace dolly::pose_bake;

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool cond, const char* msg) {
    ++g_checks;
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++g_failures;
    }
}

bool near(float a, float b, float eps = 1e-3f) {
    return std::fabs(a - b) <= eps;
}

rig::BoneTransform tf_pos(float x, float y, float z) {
    rig::BoneTransform t{};
    t.position[0] = x;
    t.position[1] = y;
    t.position[2] = z;
    t.scale = 1.0f;
    t.rotation = {0.0f, 0.0f, 0.0f, 1.0f};
    return t;
}

// Synthetic humanoid skeleton with pelvis, spine, head, left arm chain (IK),
// right hand (attachment), and a hanging cape chain (cloth + prewarm).
rig::Skeleton make_synthetic_hero_skeleton() {
    rig::Skeleton sk;
    auto add = [&](const char* name, std::int16_t parent, float x, float y, float z) {
        sk.names.emplace_back(name);
        sk.parents.push_back(parent);
        sk.bind_local.push_back(tf_pos(x, y, z));
    };
    add("pelvis", -1, 0.0f, 0.0f, 38.0f);         // 0
    add("spine_0", 0, 0.0f, 0.0f, 10.0f);         // 1
    add("spine_1", 1, 0.0f, 0.0f, 10.0f);         // 2
    add("neck_0", 2, 0.0f, 0.0f, 8.0f);           // 3
    add("head", 3, 0.0f, 0.0f, 6.0f);             // 4
    add("arm_upper_L", 2, 0.0f, 10.0f, 0.0f);     // 5
    add("arm_lower_L", 5, 1.0f, 12.0f, 0.0f);     // 6
    add("hand_L", 6, 0.0f, 12.0f, 0.0f);          // 7
    add("arm_upper_R", 2, 0.0f, -10.0f, 0.0f);    // 8
    add("arm_lower_R", 8, 1.0f, -12.0f, 0.0f);    // 9
    add("hand_R", 9, 0.0f, -12.0f, 0.0f);         // 10
    add("leg_upper_L", 0, 0.0f, 5.0f, -4.0f);     // 11
    add("leg_lower_L", 11, 1.0f, 0.0f, -16.0f);   // 12
    add("ankle_L", 12, 0.0f, 0.0f, -16.0f);       // 13
    add("leg_upper_R", 0, 0.0f, -5.0f, -4.0f);    // 14
    add("leg_lower_R", 14, 1.0f, 0.0f, -16.0f);   // 15
    add("ankle_R", 15, 0.0f, 0.0f, -16.0f);       // 16
    // Hanging cape cloth chain extending horizontally behind the hero so
    // gravity during cloth prewarm pulls it clearly downward before frame 0!
    add("cape_0", 2, -6.0f, 0.0f, 0.0f);          // 17
    add("cape_1", 17, -10.0f, 0.0f, 0.0f);        // 18
    add("cape_2", 18, -10.0f, 0.0f, 0.0f);        // 19
    return sk;
}

void test_canonical_facs_list() {
    const auto facs = canonical_facs_controllers();
    check(facs.size() == 46u, "canonical FACS has 46 channels");
    const rig::MorphRig mr = rig::build_morph_rig(facs);
    check(mr.usable(), "canonical FACS morph rig is usable");
    check(mr.has_jaw(), "canonical FACS morph rig has jawOpen");

    rig::Pose smile_pose;
    smile_pose.preset = rig::kPosed;
    smile_pose.set_detail(rig::Detail::Smile, 80);
    smile_pose.set_detail(rig::Detail::Jaw, 60);
    std::vector<float> weights;
    rig::solve_morph_weights(mr, smile_pose, weights);
    check(weights.size() == 46u, "solved canonical morph weights have 46 entries");

    float jaw_val = -1.0f;
    float puller_l = -1.0f;
    for (std::size_t i = 0; i < facs.size(); ++i) {
        if (facs[i].name == "jawOpen")
            jaw_val = weights[i];
        if (facs[i].name == "lipCornerPullerL")
            puller_l = weights[i];
    }
    check(jaw_val > 0.5f, "jawOpen morph driven by Jaw slider");
    check(puller_l > 0.7f, "lipCornerPullerL morph driven by Smile slider");
}

void test_synthetic_bake_ik_morphs_cloth_constraints_roundtrip() {
    BakeInputs inputs;
    inputs.fps = 24.0f;
    inputs.start_s = 0.0f;
    inputs.end_s = 0.5f;
    inputs.cloth_prewarm_s = 1.5f;

    // Item 0: Hero actor (uid 10)
    inputs.sandbox.count = 3;
    inputs.sandbox.active = true;
    {
        auto& hero = inputs.sandbox.items[0];
        hero.uid = 10;
        hero.flags = scene_sandbox::kRowVisible | scene_sandbox::kRowRig;
        hero.position[0] = 100.0f;
        hero.position[1] = 200.0f;
        hero.position[2] = 0.0f;
        hero.scale = 1.0f;
        std::strncpy(hero.name, "SyntheticHero", scene_sandbox::kNameBytes - 1);
    }
    // Item 1: Constrained prop (uid 20) riding hero's HandR via DLYCON01
    {
        auto& prop = inputs.sandbox.items[1];
        prop.uid = 20;
        prop.flags = scene_sandbox::kRowVisible;
        prop.position[0] = 0.0f;
        prop.position[1] = 0.0f;
        prop.position[2] = 0.0f;
        prop.scale = 1.0f;
        std::strncpy(prop.name, "HeldProp", scene_sandbox::kNameBytes - 1);
    }
    // Item 2: Animated light (uid 30)
    {
        auto& light = inputs.sandbox.items[2];
        light.uid = 30;
        light.flags = scene_sandbox::kRowVisible | scene_sandbox::kRowLight;
        light.is_light = true;
        light.position[0] = 50.0f;
        light.position[1] = 0.0f;
        light.position[2] = 120.0f;
        light.scale = 1.0f;
        light.intensity = 5.0f;
        light.radius = 500.0f;
        std::strncpy(light.name, "KeyLight", scene_sandbox::kNameBytes - 1);
    }

    // Synthetic actor skeleton + FE collider on pelvis
    SyntheticActorAsset asset;
    asset.uid = 10;
    asset.skeleton = make_synthetic_hero_skeleton();
    asset.has_cloth_fe = true;
    asset.cloth_fe.controls = {"pelvis", "cape_0", "cape_1", "cape_2"};
    asset.cloth_fe.masks.assign(4, 0xFFFFu);
    asset.cloth_fe.radii.assign(4, 0.5f);
    rig::FeShape pelvis_cap{};
    pelvis_cap.control = 0;
    pelvis_cap.capsule = true;
    pelvis_cap.center[0][2] = -4.0f;
    pelvis_cap.center[1][2] = 8.0f;
    pelvis_cap.radius[0] = 9.0f;
    pelvis_cap.radius[1] = 7.5f;
    asset.cloth_fe.shapes.push_back(pelvis_cap);
    inputs.synthetic_actors.emplace(10, std::move(asset));

    // Base pose: Posed mode with Left Arm IK enabled + facial Smile & Jaw + cloth enabled
    rig::PoseEntry pe;
    pe.uid = 10;
    pe.pose.preset = rig::kPosed;
    pe.pose.cloth.enabled = true;
    pe.pose.cloth.gravity = 1.2f;
    pe.pose.set_detail(rig::Detail::Smile, 90);
    pe.pose.set_detail(rig::Detail::Jaw, 50);
    pe.pose.ik.limbs[std::size_t(rig::Limb::ArmL)].enabled = true;
    pe.pose.ik.limbs[std::size_t(rig::Limb::ArmL)].target[0] = 16.0f;
    pe.pose.ik.limbs[std::size_t(rig::Limb::ArmL)].target[1] = 18.0f;
    pe.pose.ik.limbs[std::size_t(rig::Limb::ArmL)].target[2] = 62.0f;
    inputs.rigs.entries.push_back(pe);

    // Move track on hero (uid 10) and light (uid 30)
    inputs.timeline.duration = 2.0f;
    {
        anim::MoveKey m0{};
        m0.uid = 10;
        m0.time = 0.0f;
        m0.position[0] = 100.0f;
        m0.position[1] = 200.0f;
        m0.position[2] = 0.0f;
        anim::MoveKey m1 = m0;
        m1.time = 0.5f;
        m1.position[0] = 148.0f;
        inputs.timeline.moves.push_back(m0);
        inputs.timeline.moves.push_back(m1);

        anim::MoveKey l0{};
        l0.uid = 30;
        l0.time = 0.0f;
        l0.light = true;
        l0.position[0] = 50.0f;
        l0.position[2] = 120.0f;
        l0.visible = true;
        anim::MoveKey l1 = l0;
        l1.time = 0.5f;
        l1.position[0] = 90.0f;
        l1.visible = false;
        inputs.timeline.moves.push_back(l0);
        inputs.timeline.moves.push_back(l1);
    }

    // Stage constraint: prop (uid 20) parented to hero (uid 10) HandR with +5u Z offset
    inputs.constraints.constraint_count = 1;
    {
        auto& c = inputs.constraints.constraints[0];
        c.id = 1;
        c.slave_uid = 20;
        c.target_uid = 10;
        c.kind = stage_constraints::Kind::Parent;
        c.target_anchor = stage_constraints::Anchor::HandR;
        c.maintain_offset = true;
        c.influence = 1.0f;
        c.offset_pos[2] = 5.0f;
    }

    // Bake with cloth prewarm
    BakedScene baked;
    std::string err;
    check(bake_scene(inputs, baked, &err), err.empty() ? "bake_scene succeeded" : err.c_str());
    check(baked.frame_count == 13u, "0.5s @ 24fps produces 13 frames");
    check(baked.actors.size() == 1u, "1 baked actor");
    check(baked.xforms.size() == 3u, "3 world xform tracks (hero, prop, light)");

    const ActorBake& ab = baked.actors[0];
    check(ab.uid == 10u, "actor uid == 10");
    check(ab.joint_names.size() == 20u, "20 skeleton joints exported");
    check(ab.morph_names.size() == 46u, "46 canonical FACS morph channels exported");
    check(!ab.colliders.empty(), "PHYS cloth collider extracted");
    check(ab.colliders[0].bone_index == 0 && near(ab.colliders[0].r0, 9.0f, 1e-3f),
          "pelvis tapered capsule collider preserved");

    // Verify IK actually rotated arm_upper_L (joint 5) away from identity
    const JointSample& arm_u_f0 = ab.joint_samples[5];
    const float arm_angle =
        2.0f * std::acos(std::min(1.0f, std::fabs(arm_u_f0.qw))) * 57.29578f;
    check(arm_angle > 5.0f, "ArmL IK rotated arm_upper_L away from bind pose");

    // Verify FACS morph weights present on frame 0
    float jaw_w = 0.0f;
    float smile_w = 0.0f;
    for (std::size_t m = 0; m < ab.morph_names.size(); ++m) {
        if (ab.morph_names[m] == "jawOpen")
            jaw_w = ab.morph_weights[m];
        if (ab.morph_names[m] == "lipCornerPullerL")
            smile_w = ab.morph_weights[m];
    }
    check(jaw_w > 0.4f && smile_w > 0.8f, "FACS jawOpen and lipCornerPullerL baked into frame 0");

    // Verify cloth prewarm settled cape_1 (joint 18) on frame 0 compared to zero prewarm!
    BakeInputs no_prewarm = inputs;
    no_prewarm.cloth_prewarm_s = 0.0f;
    BakedScene baked_no_pw;
    check(bake_scene(no_prewarm, baked_no_pw, &err), "bake_scene with 0s prewarm succeeded");
    const JointSample& cape_pw = ab.joint_samples[18];
    const JointSample& cape_raw = baked_no_pw.actors[0].joint_samples[18];
    const float q_diff = std::fabs(cape_pw.qx - cape_raw.qx) + std::fabs(cape_pw.qy - cape_raw.qy) +
                         std::fabs(cape_pw.qz - cape_raw.qz);
    check(q_diff > 1e-3f, "cloth prewarm settles cape before frame 0 (differs from raw frame 0)");

    // Verify Stage constraint moved HeldProp (uid 20) along with hero from X~100 to X~148
    const XformBake* prop_xf = nullptr;
    const XformBake* light_xf = nullptr;
    for (const auto& xf : baked.xforms) {
        if (xf.uid == 20u)
            prop_xf = &xf;
        if (xf.uid == 30u)
            light_xf = &xf;
    }
    check(prop_xf != nullptr && light_xf != nullptr, "prop and light xform tracks exist");
    if (prop_xf) {
        const float dx = prop_xf->samples.back().tx - prop_xf->samples.front().tx;
        check(near(dx, 48.0f, 0.5f), "constrained prop tracks hero's +48u X travel");
        check(prop_xf->samples.front().tz > 55.0f, "constrained prop sits at HandR height + offset");
    }
    if (light_xf) {
        check(near(light_xf->samples.front().tx, 50.0f, 0.1f) &&
                  near(light_xf->samples.back().tx, 90.0f, 0.1f),
              "animated light X interpolated cleanly");
        check(light_xf->samples.front().visible == 1u && light_xf->samples.back().visible == 0u,
              "animated light visibility mask preserved");
    }

    // DLYBAK01 binary round-trip
    std::vector<std::uint8_t> blob;
    check(serialize_baked_scene(baked, blob, &err), "serialize DLYBAK01 succeeded");
    check(blob.size() > 64u && std::memcmp(blob.data(), "DLYBAK01", 8) == 0,
          "DLYBAK01 magic header present");

    BakedScene roundtrip;
    check(deserialize_baked_scene(blob.data(), blob.size(), roundtrip, &err),
          "deserialize DLYBAK01 succeeded");
    check(roundtrip.frame_count == baked.frame_count && near(roundtrip.fps, baked.fps),
          "header metadata round-tripped");
    check(roundtrip.actors.size() == 1u && roundtrip.xforms.size() == 3u,
          "actor & xform counts round-tripped");
    check(roundtrip.actors[0].joint_names == ab.joint_names &&
              roundtrip.actors[0].parent_indices == ab.parent_indices &&
              roundtrip.actors[0].morph_names == ab.morph_names,
          "joint names, parents, morph names round-tripped");
    check(roundtrip.actors[0].colliders.size() == ab.colliders.size() &&
              near(roundtrip.actors[0].colliders[0].r1, ab.colliders[0].r1),
          "colliders round-tripped");
    check(near(roundtrip.actors[0].joint_samples[5].qw, ab.joint_samples[5].qw, 1e-6f) &&
              near(roundtrip.actors[0].morph_weights[0], ab.morph_weights[0], 1e-6f),
          "joint samples and morph weights round-tripped");
    check(roundtrip.xforms[2].samples.back().visible == baked.xforms[2].samples.back().visible,
          "xform visibility round-tripped");
}

void test_c_abi_dolly_bake_scene() {
    scene_sandbox::SceneSandboxWireBlock scn{};
    std::memcpy(scn.header.magic, scene_sandbox::kMagic, 8);
    scn.header.sequence = 2;
    scn.header.abi = scene_sandbox::kAbi;
    scn.header.flags = scene_sandbox::kHeaderActive;
    scn.header.count = 1;
    scn.header.selected = scene_sandbox::kAllSelected;
    scn.header.capacity = scene_sandbox::kMaxItems;
    scn.rows[0].uid = 7;
    scn.rows[0].flags = scene_sandbox::kRowVisible | scene_sandbox::kRowLight;
    scn.rows[0].library_index = scene_sandbox::kFirstLightIndex;
    scn.rows[0].light_type = scene_sandbox::kWireSpot;
    scn.rows[0].position[0] = 12.0f;
    scn.rows[0].position[1] = 34.0f;
    scn.rows[0].position[2] = 56.0f;
    scn.rows[0].scale = 1.0f;
    scn.rows[0].color[0] = scn.rows[0].color[1] = scn.rows[0].color[2] = 1.0f;
    scn.rows[0].intensity = 4.0f;
    scn.rows[0].radius = 400.0f;
    scn.rows[0].inner_cone = 15.0f;
    scn.rows[0].outer_cone = 45.0f;
    std::strncpy(scn.rows[0].name, "Spot01", scene_sandbox::kNameBytes - 1);

    const std::filesystem::path tmp =
        std::filesystem::temp_directory_path() / "dolly_pose_bake_c_abi_test.bin";
    char err_buf[256]{};
    const int rc = dolly_bake_scene(
        reinterpret_cast<const std::uint8_t*>(&scn), std::uint32_t(sizeof(scn)),
        nullptr, 0, nullptr, 0, nullptr, 0, nullptr, 30.0f, 0.0f, 0.2f, 0.0f,
        tmp.u8string().c_str(), err_buf, std::uint32_t(sizeof(err_buf)));
    check(rc == kBakeOk, err_buf[0] ? err_buf : "C ABI dolly_bake_scene returned kBakeOk");

    std::ifstream ifs(tmp, std::ios::binary);
    std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(ifs)),
                                    std::istreambuf_iterator<char>());
    ifs.close();
    std::error_code ec;
    std::filesystem::remove(tmp, ec);

    BakedScene decoded;
    std::string derr;
    check(deserialize_baked_scene(bytes.data(), bytes.size(), decoded, &derr),
          "C ABI output file decodes cleanly");
    check(decoded.frame_count == 7u && decoded.xforms.size() == 1u &&
              decoded.xforms[0].uid == 7u && near(decoded.xforms[0].samples[0].tx, 12.0f),
          "C ABI output contains expected light xform");
}

void test_actor_pose_root_offset_aligned_with_attached_prop() {
    BakeInputs inputs;
    inputs.fps = 10.0f;
    inputs.start_s = 0.0f;
    inputs.end_s = 0.2f;
    inputs.cloth_prewarm_s = 0.0f;

    inputs.sandbox.count = 2;
    inputs.sandbox.active = true;
    {
        auto& hero = inputs.sandbox.items[0];
        hero.uid = 10;
        hero.flags = scene_sandbox::kRowVisible | scene_sandbox::kRowRig;
        hero.position[0] = 100.0f;
        hero.position[1] = 200.0f;
        hero.position[2] = 0.0f;
        hero.scale = 1.0f;
        std::strncpy(hero.name, "RootOffsetHero", scene_sandbox::kNameBytes - 1);
    }
    {
        auto& prop = inputs.sandbox.items[1];
        prop.uid = 20;
        prop.flags = scene_sandbox::kRowVisible;
        prop.scale = 1.0f;
        std::strncpy(prop.name, "HandRProp", scene_sandbox::kNameBytes - 1);
    }

    SyntheticActorAsset asset;
    asset.uid = 10;
    asset.skeleton = make_synthetic_hero_skeleton();
    inputs.synthetic_actors.emplace(10, std::move(asset));

    // Apply non-zero pose root_pos and root_rot (90 deg yaw) on the hero.
    rig::PoseEntry pe;
    pe.uid = 10;
    pe.pose.preset = rig::kPosed;
    pe.pose.root_pos = {15.0f, -25.0f, 12.0f};
    pe.pose.root_rot = {0.0f, 90.0f, 0.0f};
    inputs.rigs.entries.push_back(pe);

    // Move hero along +X to also verify no double-application with timeline moves.
    inputs.timeline.duration = 1.0f;
    {
        anim::MoveKey m0{};
        m0.uid = 10;
        m0.time = 0.0f;
        m0.position[0] = 100.0f;
        m0.position[1] = 200.0f;
        m0.position[2] = 0.0f;
        anim::MoveKey m1 = m0;
        m1.time = 0.2f;
        m1.position[0] = 140.0f;
        inputs.timeline.moves.push_back(m0);
        inputs.timeline.moves.push_back(m1);
    }

    // Constrain prop (uid 20) directly to hero HandR with zero offset.
    inputs.constraints.constraint_count = 1;
    {
        auto& c = inputs.constraints.constraints[0];
        c.id = 1;
        c.slave_uid = 20;
        c.target_uid = 10;
        c.kind = stage_constraints::Kind::Parent;
        c.target_anchor = stage_constraints::Anchor::HandR;
        c.maintain_offset = false;
        c.influence = 1.0f;
    }

    BakedScene baked;
    std::string err;
    check(bake_scene(inputs, baked, &err),
          err.empty() ? "root_offset bake_scene succeeded" : err.c_str());
    check(baked.actors.size() == 1u && baked.xforms.size() == 2u,
          "root_offset bake produced 1 actor and 2 xforms");

    const ActorBake& ab = baked.actors[0];
    const XformBake* hero_xf = nullptr;
    const XformBake* prop_xf = nullptr;
    for (const auto& xf : baked.xforms) {
        if (xf.uid == 10u)
            hero_xf = &xf;
        if (xf.uid == 20u)
            prop_xf = &xf;
    }
    check(hero_xf != nullptr && prop_xf != nullptr, "hero and prop xforms found");
    if (!hero_xf || !prop_xf)
        return;

    // Verify hero xform holds unposed move transform (no double-application of pose->root_pos).
    check(near(hero_xf->samples.front().tx, 100.0f, 1e-2f) &&
              near(hero_xf->samples.front().ty, 200.0f, 1e-2f) &&
              near(hero_xf->samples.front().tz, 0.0f, 1e-2f) &&
              near(hero_xf->samples.front().yaw, 0.0f, 1e-2f),
          "hero xform frame 0 records unposed move transform");
    check(near(hero_xf->samples.back().tx, 140.0f, 1e-2f),
          "hero xform last frame records unposed move transform");

    // Verify baked root joint (pelvis, joint 0) folds in pose.root_pos & pose.root_rot.
    const JointSample& pelvis_f0 = ab.joint_samples[0];
    check(near(pelvis_f0.tx, 15.0f, 1e-2f) && near(pelvis_f0.ty, -25.0f, 1e-2f) &&
              near(pelvis_f0.tz, 50.0f, 1e-2f),
          "pelvis baked root joint folds pose->root_pos cleanly");

    // Reconstruct HandR (joint 10) world position from hero_xf * local chain and compare
    // against constrained HandRProp at both frame 0 and final frame.
    const std::size_t jcount = ab.joint_names.size();
    const std::size_t hand_r_idx = 10u;
    for (std::uint32_t fi : {0u, baked.frame_count - 1u}) {
        const XformSample& hx = hero_xf->samples[fi];
        rig::BoneTransform world{};
        world.position[0] = hx.tx;
        world.position[1] = hx.ty;
        world.position[2] = hx.tz;
        world.scale = hx.scale;
        world.rotation = rig::angles_quat({hx.pitch, hx.yaw, hx.roll});

        // Collect chain from root down to hand_R.
        std::vector<std::size_t> chain;
        for (int cur = int(hand_r_idx); cur >= 0; cur = ab.parent_indices[std::size_t(cur)])
            chain.push_back(std::size_t(cur));
        for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
            const JointSample& js = ab.joint_samples[std::size_t(fi) * jcount + *it];
            rig::BoneTransform loc{};
            loc.position[0] = js.tx;
            loc.position[1] = js.ty;
            loc.position[2] = js.tz;
            loc.scale = 1.0f;
            loc.rotation = {js.qx, js.qy, js.qz, js.qw};
            world = rig::concat(world, loc);
        }

        const XformSample& px = prop_xf->samples[fi];
        check(near(world.position[0], px.tx, 1e-2f) && near(world.position[1], px.ty, 1e-2f) &&
                  near(world.position[2], px.tz, 1e-2f),
              "reconstructed HandR world pos matches constrained prop with pose root_pos/root_rot");
    }
}

}  // namespace

int main() {
    test_canonical_facs_list();
    test_synthetic_bake_ik_morphs_cloth_constraints_roundtrip();
    test_c_abi_dolly_bake_scene();
    test_actor_pose_root_offset_aligned_with_attached_prop();
    if (g_failures > 0) {
        std::fprintf(stderr, "pose_bake_tests: %d/%d checks FAILED\n", g_failures, g_checks);
        return 1;
    }
    std::printf("pose_bake_tests: %d/%d checks PASSED\n", g_checks, g_checks);
    return 0;
}
