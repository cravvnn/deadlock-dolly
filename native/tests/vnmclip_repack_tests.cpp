// C8-1 native unit & integration tests:
//   1. AnimGraph2 FloatCurve (static + dynamic, blob + integer array, allocation-free sample)
//      and m_secondaryAnimations recursive parsing.
//   2. Full FeModel cloth upgrade: m_AnimStrayRadii, m_SimdAnimStrayRadii,
//      m_NodeStrayBoxes, m_TaperedCapsuleStretches, m_SDFRigids,
//      m_SelfCollisionLayers, m_DynNodeWindBases, authored wind/gravity/drag scalars,
//      and runtime ClothEventOverride (enable/disable + stiffness/damping scaling).
//   3. MIT ValveResourceFormat JiggleBoneSolver C++ port (flexible spring lag,
//      angle/yaw/pitch constraints, length constraint, base spring, collider push,
//      descendant propagation, reset on large dt).
//   4. Optional cross-check decoding a Python-repacked VPK via dolly::source2::VpkReader
//      and dolly::vnmclip::parse_clip when DOLLY_TEST_REPACK_VPK env var is set.
#include "dolly_rig_cloth.hpp"
#include "dolly_source2_kv3.hpp"
#include "dolly_vnmclip.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <new>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

std::atomic<long> g_allocs{0};
std::atomic<bool> g_count_allocs{false};

}  // namespace

void* operator new(std::size_t size) {
    if (g_count_allocs)
        ++g_allocs;
    if (void* p = std::malloc(size ? size : 1))
        return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }

using namespace dolly;
using rig::BoneTransform;
using rig::Quat;
namespace s2 = dolly::source2;
namespace vc = dolly::vnmclip;

namespace {

int g_checks = 0;

void require(bool cond, const std::string& msg) {
    ++g_checks;
    if (!cond)
        throw std::runtime_error(msg);
}

bool near(float a, float b, float eps = 1e-3f) { return std::fabs(a - b) <= eps; }

BoneTransform at(float x, float y, float z) {
    BoneTransform t{};
    t.position[0] = x;
    t.position[1] = y;
    t.position[2] = z;
    return t;
}

float dist3(const float a[3], const float b[3]) {
    const float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

// KV3 builders
s2::Kv3 kv_double(double v) {
    s2::Kv3 k;
    k.type = s2::Kv3::Type::Double;
    k.d = v;
    return k;
}
s2::Kv3 kv_int(std::int64_t v) {
    s2::Kv3 k;
    k.type = s2::Kv3::Type::Int;
    k.i = v;
    return k;
}
s2::Kv3 kv_bool(bool v) {
    s2::Kv3 k;
    k.type = s2::Kv3::Type::Bool;
    k.b = v;
    return k;
}
s2::Kv3 kv_str(const std::string& s) {
    s2::Kv3 k;
    k.type = s2::Kv3::Type::String;
    k.s = s;
    return k;
}
s2::Kv3 kv_arr(std::vector<s2::Kv3> items) {
    s2::Kv3 k;
    k.type = s2::Kv3::Type::Array;
    k.arr = std::move(items);
    return k;
}
s2::Kv3 kv_obj(std::vector<std::pair<std::string, s2::Kv3>> fields) {
    s2::Kv3 k;
    k.type = s2::Kv3::Type::Object;
    k.obj = std::move(fields);
    return k;
}
s2::Kv3 kv_floats(std::initializer_list<double> vals) {
    std::vector<s2::Kv3> items;
    for (double v : vals)
        items.push_back(kv_double(v));
    return kv_arr(std::move(items));
}
s2::Kv3 kv_range(float start, float len) {
    return kv_obj({{"m_flRangeStart", kv_double(start)}, {"m_flRangeLength", kv_double(len)}});
}

s2::Kv3 make_minimal_clip_obj(std::uint32_t frames, float duration, const std::string& skel,
                              std::vector<std::pair<std::string, s2::Kv3>> extra = {}) {
    std::vector<s2::Kv3> offsets;
    for (std::uint32_t f = 0; f < frames; ++f)
        offsets.push_back(kv_int(0));
    s2::Kv3 blob;
    blob.type = s2::Kv3::Type::Blob;
    blob.blob_offset = 0;
    blob.blob_length = 0;
    s2::Kv3 track = kv_obj({
        {"m_translationRangeX", kv_range(0.0f, 0.1f)},
        {"m_translationRangeY", kv_range(0.0f, 0.1f)},
        {"m_translationRangeZ", kv_range(0.0f, 0.1f)},
        {"m_scaleRange", kv_range(1.0f, 0.1f)},
        {"m_nTrackReadOffset", kv_int(0)},
        {"m_constantRotation", kv_floats({0.0, 0.0, 0.0, 1.0})},
        {"m_bIsRotationStatic", kv_bool(true)},
        {"m_bIsTranslationStatic", kv_bool(true)},
        {"m_bIsScaleStatic", kv_bool(true)},
    });
    std::vector<std::pair<std::string, s2::Kv3>> fields = {
        {"m_skeleton", kv_str(skel)},
        {"m_nNumFrames", kv_int(frames)},
        {"m_flDuration", kv_double(duration)},
        {"m_compressedPoseData", blob},
        {"m_trackCompressionSettings", kv_arr({track})},
        {"m_compressedPoseOffsets", kv_arr(std::move(offsets))},
        {"m_rootMotion", kv_obj({{"m_transforms", kv_arr({})}})},
        {"m_bIsAdditive", kv_bool(false)},
    };
    for (auto& kv : extra)
        fields.push_back(std::move(kv));
    return kv_obj(std::move(fields));
}

void test_float_curves_and_secondary_animations() {
    s2::Kv3Doc doc;
    // 4 frames; 1 static curve ("weight_const" = 0.25) + 2 dynamic curves
    // ("blend_a" in [0..1], "blend_b" in [-10..10]).
    std::vector<s2::Kv3> curve_data;
    std::vector<s2::Kv3> curve_offsets;
    const float a_vals[4] = {0.0f, 0.25f, 0.75f, 1.0f};
    const float b_vals[4] = {-10.0f, 0.0f, 5.0f, 10.0f};
    for (int f = 0; f < 4; ++f) {
        curve_offsets.push_back(kv_int(f * 2));
        curve_data.push_back(kv_int(vc::encode_float(a_vals[f], {0.0f, 1.0f})));
        curve_data.push_back(kv_int(vc::encode_float(b_vals[f], {-10.0f, 20.0f})));
    }

    s2::Kv3 sec = make_minimal_clip_obj(4, 1.0f, "models/test/weapon.vnmskel", {
        {"m_floatCurveIDs", kv_arr({kv_str("muzzle_glow")})},
        {"m_floatCurveDefs", kv_arr({
            kv_obj({{"m_range", kv_range(0.8f, 0.0f)}, {"m_bIsStatic", kv_bool(true)}}),
        })},
    });

    doc.root = make_minimal_clip_obj(4, 1.0f, "models/test/hero.vnmskel", {
        {"m_floatCurveIDs", kv_arr({kv_str("weight_const"), kv_str("blend_a"), kv_str("blend_b")})},
        {"m_floatCurveDefs", kv_arr({
            kv_obj({{"m_range", kv_range(0.25f, 0.0f)}, {"m_bIsStatic", kv_bool(true)}}),
            kv_obj({{"m_range", kv_range(0.0f, 1.0f)}, {"m_bIsStatic", kv_bool(false)}}),
            kv_obj({{"m_range", kv_range(-10.0f, 20.0f)}, {"m_bIsStatic", kv_bool(false)}}),
        })},
        {"m_compressedFloatCurveData", kv_arr(std::move(curve_data))},
        {"m_compressedFloatCurveOffsets", kv_arr(std::move(curve_offsets))},
        {"m_secondaryAnimations", kv_arr({sec})},
    });

    vc::DecodedClip clip;
    std::string err;
    require(vc::parse_clip_document(doc, clip, &err), "parse_clip_document failed: " + err);
    require(clip.float_curves.size() == 3, "expected 3 float curves");
    require(clip.float_curves[0].is_static && clip.float_curves[0].dynamic_rank == -1,
            "static curve metadata");
    require(!clip.float_curves[1].is_static && clip.float_curves[1].dynamic_rank == 0,
            "dynamic curve 0 rank");
    require(!clip.float_curves[2].is_static && clip.float_curves[2].dynamic_rank == 1,
            "dynamic curve 1 rank");

    // Verify allocation-free float curve sampling.
    float sampled_const[4]{};
    float sampled_a[4]{};
    float sampled_b[4]{};
    g_allocs.store(0);
    g_count_allocs.store(true);
    for (std::uint32_t f = 0; f < 4; ++f) {
        sampled_const[f] = clip.sample_float_curve("weight_const", f);
        sampled_a[f] = clip.sample_float_curve("blend_a", f);
        sampled_b[f] = clip.sample_float_curve("blend_b", f);
    }
    const vc::FloatCurve* curve_a = clip.find_float_curve("blend_a");
    const float mid = curve_a ? curve_a->sample_time(0.5, 1.0f, false) : -1.0f;
    g_count_allocs.store(false);
    require(g_allocs.load() == 0, "float curve sampling must not allocate");
    for (std::uint32_t f = 0; f < 4; ++f) {
        require(near(sampled_const[f], 0.25f, 1e-4f), "static curve val");
        require(near(sampled_a[f], a_vals[f], 1e-3f), "blend_a val");
        require(near(sampled_b[f], b_vals[f], 2e-3f), "blend_b val");
    }
    require(near(mid, 0.5f, 2e-3f), "interpolated sample_time midpoint");

    // Verify secondary animation parsed cleanly.
    require(clip.secondary_animations.size() == 1, "expected 1 secondary animation");
    require(clip.secondary_animations[0].skeleton_id == "models/test/weapon.vnmskel",
            "secondary skeleton id");
    require(near(clip.secondary_animations[0].sample_float_curve("muzzle_glow", 0), 0.8f, 1e-4f),
            "secondary float curve");
}

rig::Skeleton make_cloth_and_jiggle_skeleton() {
    rig::Skeleton s;
    auto add = [&](const char* name, int parent, BoneTransform local) {
        s.names.emplace_back(name);
        s.parents.push_back(std::int16_t(parent));
        s.bind_local.push_back(local);
        return int(s.names.size() - 1);
    };
    const int pelvis = add("pelvis", -1, at(0, 0, 40));
    const int spine0 = add("spine_0", pelvis, at(0, 0, 10));
    const int head = add("head", spine0, at(0, 0, 14));
    // Hair chain
    const int h0 = add("hair_0", head, at(-4, 0, 0));
    const int h1 = add("hair_1", h0, at(-6, 0, 0));
    add("hair_2", h1, at(-6, 0, 0));
    // Two $cloth sheet nodes
    add("$cloth_m0p0", -1, at(4, -2, 38));
    add("$cloth_m0p1", -1, at(4, 2, 38));
    add("$cloth_m0p2", -1, at(4, -2, 32));
    add("$cloth_m0p3", -1, at(4, 2, 32));
    // Standalone jiggle bone + child tip attached to spine
    const int jig = add("pouch_jig", spine0, at(5, 0, 0));
    add("pouch_charm", jig, at(6, 0, 0));
    return s;
}

void test_femodel_stray_sdf_self_collision_and_events() {
    const rig::Skeleton skel = make_cloth_and_jiggle_skeleton();
    const auto classes = rig::classify(skel);
    std::vector<BoneTransform> bind_model;
    require(rig::solve_model(skel, {}, bind_model), "bind solve_model");

    rig::ClothFeModel fe;
    fe.controls = skel.names;
    fe.static_nodes = 3;  // pelvis, spine_0, head
    fe.masks.assign(skel.size(), 0xFFFF);
    fe.radii.assign(skel.size(), 1.5f);

    // Stray radius: clamp hair_1 (ctrl 4, direct child of pinned hair_0) AND
    // sheet node $cloth_m0p2 (ctrl 8) within 1.25 units of their animated targets.
    const std::uint16_t hair1_ctrl = 4;
    const std::uint16_t hair2_ctrl = 5;
    const std::uint16_t sheet2_ctrl = 8;
    fe.anim_stray_radii.push_back(rig::FeAnimStrayRadius{{hair1_ctrl, hair1_ctrl}, 1.25f, 1.0f});
    fe.anim_stray_radii.push_back(rig::FeAnimStrayRadius{{sheet2_ctrl, sheet2_ctrl}, 1.25f, 1.0f});

    // Stray box: keep $cloth_m0p2 (ctrl 8) in [-2, 2] around pelvis (ctrl 0) or animated pos
    fe.node_stray_boxes.push_back(rig::FeNodeStrayBox{{8, 0}, {-8.0f, -6.0f, -12.0f}, {8.0f, 6.0f, 2.0f}, 0});

    // Tapered capsule stretch between pelvis (0) and spine_0 (1)
    fe.tapered_capsule_stretches.push_back(rig::FeTaperedCapsuleStretch{{0, 1}, {5.0f, 5.0f}, 0xFFFF});

    // SDF rigid centered at pelvis (ctrl 0): 4x4x4 sphere SDF of radius 6 around origin
    rig::FeSdfRigid sdf;
    sdf.control = 0;
    sdf.mask = 0xFFFF;
    sdf.local_min[0] = sdf.local_min[1] = sdf.local_min[2] = -8.0f;
    sdf.local_max[0] = sdf.local_max[1] = sdf.local_max[2] = 8.0f;
    sdf.width = sdf.height = sdf.depth = 4;
    sdf.distances.resize(64);
    for (int z = 0; z < 4; ++z)
        for (int y = 0; y < 4; ++y)
            for (int x = 0; x < 4; ++x) {
                const float lx = -8.0f + 16.0f * (float(x) / 3.0f);
                const float ly = -8.0f + 16.0f * (float(y) / 3.0f);
                const float lz = -8.0f + 16.0f * (float(z) / 3.0f);
                sdf.distances[std::size_t((z * 4 + y) * 4 + x)] =
                    std::sqrt(lx * lx + ly * ly + lz * lz) - 6.0f;
            }
    fe.sdf_rigids.push_back(sdf);

    // Self-collision layer for the two lower sheet nodes (8 and 9)
    rig::FeSelfCollisionLayer scl;
    scl.name = "coat_hem";
    scl.nodes = {8, 9};
    scl.parent_reaction = 0.5f;
    scl.flags = 1;
    fe.self_collision_layers.push_back(scl);

    // Authored windage + gravity scale
    fe.has_default_gravity_scale = true;
    fe.default_gravity_scale = 1.2f;
    fe.has_windage = true;
    fe.windage = 1.5f;
    fe.has_wind_drag = true;
    fe.wind_drag = 0.4f;
    fe.has_default_vel_air_drag = true;
    fe.default_vel_air_drag = 0.5f;
    fe.dyn_node_wind_bases.resize(skel.size() - fe.static_nodes);
    fe.dyn_node_wind_bases[8 - fe.static_nodes] = rig::FeWindBase{6, 7, 8, 6};

    const rig::ClothRig crig = rig::build_cloth_rig(skel, classes, nullptr, &fe);
    require(crig.stray_radii.size() == 2, "stray_radii bound");
    require(crig.stray_boxes.size() == 1, "stray_boxes bound");
    require(crig.sdf_colliders.size() == 1, "sdf_colliders bound");
    require(crig.self_collision_layers.size() == 1, "self_collision_layers bound");
    require(crig.physics.has_gravity_scale && near(crig.physics.gravity_scale, 1.2f), "gravity scale");

    // Blast with hurricane wind + violent dash and confirm:
    //  1) hair_1 obeys stray radius AND preserves rigid bone length (zero stretch),
    //  2) sheet node $cloth_m0p2 obeys stray radius tightly!
    rig::ClothState state;
    rig::ClothSettings settings;
    settings.wind = 2.0f;
    settings.gravity = 2.0f;
    rig::ClothEnvironment env;
    env.wind[0] = 0.0f;
    env.wind[1] = 800.0f;
    env.gust = 1.5f;
    BoneTransform root{};
    std::vector<BoneTransform> pose = bind_model;
    const float rest_hair_len = dist3(bind_model[hair1_ctrl].position, bind_model[3].position);

    for (int step_i = 0; step_i < 60; ++step_i) {
        pose = bind_model;
        root.position[0] = float(step_i) * 15.0f;  // rapid 900 u/s dash
        rig::ClothStep st;
        st.dt = 1.0f / 60.0f;
        require(rig::apply_cloth(crig, settings, env, st, root, pose, state), "apply_cloth ok");
        const float chain_drift = dist3(pose[hair1_ctrl].position, bind_model[hair1_ctrl].position);
        const float cur_hair_len = dist3(pose[hair1_ctrl].position, pose[3].position);
        const float sheet_drift = dist3(pose[sheet2_ctrl].position, bind_model[sheet2_ctrl].position);
        require(chain_drift <= 1.35f,
                "stray radius failed to contain hair_1 drift: " + std::to_string(chain_drift));
        require(std::fabs(cur_hair_len - rest_hair_len) < 1e-3f,
                "stray radius must never stretch rigid bone chain");
        require(sheet_drift <= 1.35f,
                "stray radius failed to contain sheet drift: " + std::to_string(sheet_drift));
    }

    // Verify ClothEventOverride disables cloth cleanly.
    rig::ClothEventOverride disable_ev;
    disable_ev.has_enabled = true;
    disable_ev.enabled = false;
    pose = bind_model;
    rig::ClothStep off_step;
    off_step.dt = 1.0f / 60.0f;
    off_step.event_override = &disable_ev;
    require(!rig::apply_cloth(crig, settings, env, off_step, root, pose, state),
            "ClothEventOverride enabled=false must disable cloth");

    // Verify ClothEventOverride stiffness scaling stiffens response (smaller deflection vs unstiffened).
    auto measure_deflection = [&](float stiff_scale) {
        rig::ClothState st_local;
        rig::ClothEventOverride ev;
        ev.stiffness_scale = stiff_scale;
        ev.damping_scale = 1.0f;
        BoneTransform r{};
        std::vector<BoneTransform> p = bind_model;
        rig::ClothSettings s_no_stray = settings;
        s_no_stray.stiffness = 0.25f;
        rig::ClothRig no_stray = crig;
        no_stray.stray_radii.clear();
        for (int k = 0; k < 30; ++k) {
            p = bind_model;
            rig::ClothStep step;
            step.dt = 1.0f / 60.0f;
            step.event_override = &ev;
            require(rig::apply_cloth(no_stray, s_no_stray, env, step, r, p, st_local), "event step");
        }
        return dist3(p[hair2_ctrl].position, bind_model[hair2_ctrl].position);
    };
    const float soft_def = measure_deflection(0.5f);
    const float stiff_def = measure_deflection(3.5f);
    require(stiff_def < soft_def, "stiffness_scale override must tighten cloth deflection");
}

void test_jiggle_bone_solver() {
    const rig::Skeleton skel = make_cloth_and_jiggle_skeleton();
    const auto classes = rig::classify(skel);
    std::vector<BoneTransform> bind_model;
    require(rig::solve_model(skel, {}, bind_model), "bind solve_model");

    rig::ClothFeModel fe;
    fe.controls = skel.names;
    fe.static_nodes = std::uint32_t(skel.size());
    fe.masks.assign(skel.size(), 0xFFFF);
    fe.radii.assign(skel.size(), 1.0f);

    // pouch_jig is bone 10; pouch_charm is descendant bone 11.
    rig::FeIndexedJiggleBone jb;
    jb.node = 10;
    jb.jiggle_parent = -1;
    jb.jiggle.flags = rig::kJiggleFlexible | rig::kJiggleLengthConstraint |
                      rig::kJiggleAngleConstraint | rig::kJiggleBaseSpring;
    jb.jiggle.length = 8.0f;
    jb.jiggle.tip_mass = 300.0f;
    jb.jiggle.yaw_stiffness = 120.0f;
    jb.jiggle.yaw_damping = 6.0f;
    jb.jiggle.pitch_stiffness = 120.0f;
    jb.jiggle.pitch_damping = 6.0f;
    jb.jiggle.angle_limit = 0.6f;  // radians (~34 deg)
    jb.jiggle.base_mass = 150.0f;
    jb.jiggle.base_stiffness = 200.0f;
    jb.jiggle.base_damping = 10.0f;
    jb.jiggle.base_min_left = -3.0f;
    jb.jiggle.base_max_left = 3.0f;
    jb.jiggle.base_min_up = -3.0f;
    jb.jiggle.base_max_up = 3.0f;
    jb.jiggle.base_min_forward = -3.0f;
    jb.jiggle.base_max_forward = 3.0f;
    fe.jiggle_bones.push_back(jb);

    const rig::ClothRig crig = rig::build_cloth_rig(skel, classes, nullptr, &fe);
    require(crig.jiggle_entries.size() == 1, "jiggle entry bound");
    require(crig.jiggle_entries[0].descendants.size() == 1 &&
                crig.jiggle_entries[0].descendants[0] == 11,
            "jiggle descendant pouch_charm tracked");

    rig::ClothState state;
    BoneTransform root{};
    std::vector<BoneTransform> pose = bind_model;
    float max_tip_drop = 0.0f;
    for (int k = 0; k < 40; ++k) {
        pose = bind_model;
        root.position[1] = float(k) * 2.5f;  // lateral movement
        require(rig::evaluate_jiggle_bones(crig, root, 1.0f / 60.0f, pose, state), "jiggle eval");
        // Verify pouch_charm followed pouch_jig and dropped under gravity.
        const float drop = bind_model[11].position[2] - pose[11].position[2];
        max_tip_drop = std::max(max_tip_drop, drop);
        // Verify finite outputs
        for (const BoneTransform& bt : pose) {
            require(std::isfinite(bt.position[0]) && std::isfinite(bt.position[1]) &&
                        std::isfinite(bt.position[2]) && std::isfinite(bt.rotation.w),
                    "jiggle pose finite");
        }
    }
    require(max_tip_drop > 0.25f, "jiggle tip should sag under gravity/motion");

    // Verify large time step (> 1/20 s) resets jiggle state cleanly without exploding.
    pose = bind_model;
    require(rig::evaluate_jiggle_bones(crig, root, 0.25f, pose, state), "jiggle reset on big dt");
    require(!state.jiggle_states[0].initialized, "jiggle state cleared on big dt");
}

std::string read_env_str(const char* name) {
#ifdef _WIN32
    char* raw = nullptr;
    std::size_t len = 0;
    if (_dupenv_s(&raw, &len, name) != 0 || !raw)
        return {};
    std::string out(raw);
    std::free(raw);
    return out;
#else
    const char* raw = std::getenv(name);
    return raw ? std::string(raw) : std::string();
#endif
}

void test_optional_repacked_vpk_native_readback() {
    const std::string vpk_env = read_env_str("DOLLY_TEST_REPACK_VPK");
    const std::string clip_env = read_env_str("DOLLY_TEST_REPACK_CLIP");
    if (vpk_env.empty() || clip_env.empty())
        return;
    s2::VpkReader vpk(vpk_env);
    std::vector<std::uint8_t> bytes;
    require(vpk.read(clip_env, bytes), "VpkReader failed to read Python-repacked clip");
    vc::DecodedClip clip;
    std::string err;
    require(vc::parse_clip(bytes.data(), bytes.size(), clip, &err),
            "native parse_clip failed on Python-repacked clip: " + err);
    require(clip.frame_count > 0 && !clip.tracks.empty(), "decoded native repacked clip empty");
    // Ensure zero .vnmskel_c files exist in the repacked VPK.
    bool saw_skel = false;
    vpk.for_each([&](const std::string& path, const s2::VpkReader::Info&) {
        if (path.size() >= 10 && path.compare(path.size() - 10, 10, ".vnmskel_c") == 0)
            saw_skel = true;
    });
    require(!saw_skel, "native VpkReader detected forbidden .vnmskel_c in repacked VPK");
}

}  // namespace

int main() {
    try {
        test_float_curves_and_secondary_animations();
        test_femodel_stray_sdf_self_collision_and_events();
        test_jiggle_bone_solver();
        test_optional_repacked_vpk_native_readback();
        std::cout << "vnmclip_repack_tests: PASS (" << g_checks << " checks)\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "vnmclip_repack_tests: FAIL: " << e.what() << "\n";
        return 1;
    }
}
