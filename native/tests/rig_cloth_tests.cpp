// Secondary motion: the chain and cloth-sheet name rules, detection on a
// synthetic character (hair, a hand chain, a $cloth sheet, an excluded helper
// under a chain), the swing and rotation kernels, 10,000 steps of a moving,
// windy character staying finite and never stretching, gravity drape, wind
// direction, Freeze, the teleport snap, user overrides winning, bad input and
// the DLYRIG01 cloth row. With the game installed it detects the chains of
// every bundled character, checks Abrams (coat sheet, coat tail, book chain)
// and Haze (forearm ties), and runs each idle pose under wind.
#include "dolly_rig_cloth.hpp"
#include "dolly_rig_constraints.hpp"
#include "dolly_rig_ik.hpp"
#include "dolly_vnmclip.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <limits>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

#ifdef _WIN32
#include <stdlib.h>
#endif

using namespace dolly::rig;

namespace {

int gChecks = 0;

void require(bool value, const std::string& message) {
    ++gChecks;
    if (!value)
        throw std::runtime_error(message);
}

constexpr float kDeg = 3.14159265358979323846f / 180.0f;

BoneTransform at(float x, float y, float z) {
    BoneTransform t{};
    t.position[0] = x;
    t.position[1] = y;
    t.position[2] = z;
    return t;
}

float distance(const BoneTransform& a, const BoneTransform& b) {
    const float d[3] = {a.position[0] - b.position[0], a.position[1] - b.position[1],
                        a.position[2] - b.position[2]};
    return std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
}

bool finite_pose(const std::vector<BoneTransform>& model) {
    for (const auto& t : model)
        for (float v : {t.position[0], t.position[1], t.position[2], t.scale, t.rotation.x,
                        t.rotation.y, t.rotation.z, t.rotation.w})
            if (!std::isfinite(v))
                return false;
    return true;
}

int find(const Skeleton& s, const char* name) {
    for (std::size_t i = 0; i < s.size(); ++i)
        if (s.names[i] == name)
            return int(i);
    return -1;
}

// A small character: pelvis, spine, head, legs and arms; a hair chain off
// the back of the head (horizontal, so gravity bends it), a three-link chain
// hanging from the left hand, a TWIST helper under the hair (never simulated,
// carried), and a 3 x 3 $cloth sheet in front of the hips.
Skeleton character() {
    Skeleton s;
    auto add = [&](const char* name, int parent, BoneTransform local) {
        s.names.emplace_back(name);
        s.parents.push_back(std::int16_t(parent));
        s.bind_local.push_back(local);
        return int(s.names.size() - 1);
    };
    const int pelvis = add("pelvis", -1, at(0, 0, 40));
    const int spine0 = add("spine_0", pelvis, at(0, 0, 6));
    const int spine1 = add("spine_1", spine0, at(0, 0, 8));
    const int neck = add("neck_0", spine1, at(0, 0, 8));
    const int head = add("head", neck, at(0, 0, 6));
    for (int side = 0; side < 2; ++side) {
        const float y = side ? -5.0f : 5.0f;
        const char* s1 = side ? "leg_upper_R" : "leg_upper_L";
        const char* s2 = side ? "leg_lower_R" : "leg_lower_L";
        const char* s3 = side ? "ankle_R" : "ankle_L";
        const int upper = add(s1, pelvis, at(0, y, -2));
        const int lower = add(s2, upper, at(0, 0, -18));
        add(s3, lower, at(0, 0, -18));
    }
    for (int side = 0; side < 2; ++side) {
        const float y = side ? -1.0f : 1.0f;
        const int clav = add(side ? "clavicle_R" : "clavicle_L", spine1, at(0, 3 * y, 6));
        const int upper = add(side ? "arm_upper_R" : "arm_upper_L", clav, at(0, 6 * y, 0));
        const int lower = add(side ? "arm_lower_R" : "arm_lower_L", upper, at(0, 0, -11));
        add(side ? "hand_R" : "hand_L", lower, at(0, 0, -11));
    }
    int previous = add("hair_0", head, at(-3, 0, 2));
    for (const char* name : {"hair_1", "hair_2", "hair_3", "hair_end"})
        previous = add(name, previous, at(-4, 0, 0));
    add("hair_2_TWIST", find(s, "hair_2"), at(0, 0, 1));
    const int hand = find(s, "hand_L");
    int link = add("chain_0", hand, at(0, 0, -3));
    link = add("chain_1", link, at(0, 0, -3));
    add("chain_end", link, at(0, 0, -3));
    int index = 0;
    for (float z : {38.0f, 32.0f, 26.0f})
        for (float y : {-4.0f, 0.0f, 4.0f}) {
            const std::string name = "$cloth_m0p" + std::to_string(index++);
            s.names.push_back(name);
            s.parents.push_back(-1);
            s.bind_local.push_back(at(8.0f, y, z));
        }
    return s;
}

struct Fixture {
    Skeleton skeleton = character();
    std::vector<BoneClass> classes = classify(skeleton);
    ClothRig rig = build_cloth_rig(skeleton, classes);
    std::vector<BoneTransform> model;
    Fixture() { require(solve_model(skeleton, {}, model), "fixture solve"); }
};

// One solve of the fixture's animated pose at `root`.
std::vector<BoneTransform> step(const Fixture& f, ClothState& state, const ClothSettings& settings,
                                const ClothEnvironment& env, const BoneTransform& root, float dt,
                                const Pose* pose = nullptr, bool* applied = nullptr) {
    std::vector<BoneTransform> model = f.model;
    ClothStep s;
    s.dt = dt;
    s.pose = pose;
    const bool ok = apply_cloth(f.rig, settings, env, s, root, model, state);
    if (applied)
        *applied = ok;
    return model;
}

ClothEnvironment calm() { return ClothEnvironment{}; }

ClothEnvironment wind_toward(float x, float y, float speed) {
    ClothEnvironment env;
    const float l = std::sqrt(x * x + y * y);
    env.wind[0] = x / l * speed;
    env.wind[1] = y / l * speed;
    env.gust = 0.0f;
    return env;
}

// ----- name rules ---------------------------------------------------------------------

void test_names() {
    for (const char* yes :
         {"chain_0", "chain_end", "hair_0", "hair_a_3_R", "a_hair_braid_4", "ponytail_chain_2",
          "scarfBack_1", "coattail_0_L", "cloakB_2", "skirtA_3_L", "beltTieA_1", "forearm_tie_0_L",
          "necktie_1_R", "earring_0_L", "earing_chain_0_L", "tail_7", "cat_tail_3", "sleeve_2_R",
          "back_strap_a_0_R", "hair_ribbon_4_R", "tassel_0", "bangsA_2", "hip_chain_end"})
        require(cloth_chain_name(yes), std::string("chain name ") + yes);
    for (const char* no :
         {"coat_main", "flask", "hair_side_L", "arm_upper_L_TWIST", "leg_L_IKTARGET",
          "weapon_hand_R", "belt_scabbard_attach_0", "pidgeTailHlp_0_L", "cloakBackHlpB_0",
          "finger_index_0_L", "gunUpperFlapPivot_0", "ponytail_volume", "lid_upper_mid_L",
          "tail_finger_0", "weapon_target_tail", "spine_1", "$cloth_m0p12"})
        require(!cloth_chain_name(no), std::string("not a chain name ") + no);
    require(cloth_sheet_name("$cloth_m0p127") && !cloth_sheet_name("cloth_0") &&
                !cloth_sheet_name("$cloth"),
            "sheet names");
    require(cloth_excluded_name("arm_lower_R_TWIST1") && cloth_excluded_name("muzzle_fx") &&
                cloth_excluded_name("chestHier_OFFSET") && !cloth_excluded_name("hair_0"),
            "excluded names");
    // A body's own tail is a Tail; a garment's tail stays a Coat; a ponytail
    // is Hair.
    for (const char* tail : {"tail_0", "tail_13", "cat_tail_3", "owl_tail_0_L", "minion0_tail_0",
                             "pidge_tail_1", "darm_tail_2"})
        require(cloth_kind(tail) == ClothKind::Tail, std::string("a body's tail: ") + tail);
    for (const char* coat : {"coattail_0_L", "coattail_end", "jacket_tail_0_l", "cloak_tail_a_1",
                             "scarfTailA_0", "skirtA_3_L", "$cloth_m0p12"})
        require(cloth_kind(coat) == ClothKind::Coat, std::string("a garment: ") + coat);
    for (const char* hair : {"ponytail_0", "ponytail_chain_2", "hair_a_3_R"})
        require(cloth_kind(hair) == ClothKind::Hair, std::string("hair: ") + hair);
    require(cloth_kind("chain_0") == ClothKind::Chain && cloth_kind("forearm_tie_0_L") == ClothKind::Chain,
            "chains");
}

// ----- tails, calm air and the gust ----------------------------------------------------

// The fixture with a four-link anatomical tail off the back of the pelvis.
Skeleton tailed() {
    Skeleton s = character();
    const int pelvis = find(s, "pelvis");
    int previous = pelvis;
    for (const char* name : {"tail_0", "tail_1", "tail_2", "tail_3", "tail_end"}) {
        s.names.emplace_back(name);
        s.parents.push_back(std::int16_t(previous));
        s.bind_local.push_back(previous == pelvis ? at(-4, 0, -2) : at(-5, 0, -1));
        previous = int(s.names.size() - 1);
    }
    return s;
}

void test_tails_and_calm() {
    const Skeleton skeleton = tailed();
    const auto classes = classify(skeleton);
    const ClothRig rig = build_cloth_rig(skeleton, classes);
    std::vector<BoneTransform> model;
    require(solve_model(skeleton, {}, model), "tailed solve");
    const int tail0 = find(skeleton, "tail_0"), tail_end = find(skeleton, "tail_end");
    require(rig.node_of[std::size_t(tail0)] >= 0 && rig.node_of[std::size_t(tail_end)] >= 0,
            "the tail is in the rig");
    require(rig.nodes[std::size_t(rig.node_of[std::size_t(tail_end)])].kind == ClothKind::Tail &&
                rig.trees[std::size_t(ClothKind::Tail)] == 1 &&
                rig.trees[std::size_t(ClothKind::Coat)] == 1,
            "a Tail piece beside the coat sheet");
    const ClothEnvironment gale = wind_toward(0, 1, 600);
    auto run = [&](const ClothSettings& settings, int frames, std::vector<BoneTransform>& out) {
        ClothState state;
        BoneTransform root{};
        for (int k = 0; k < frames; ++k) {
            out = model;
            ClothStep st;
            st.dt = 1.0f / 60.0f;
            root.position[0] = float(k) * 3.0f;  // running at 180 u/s
            require(apply_cloth(rig, settings, gale, st, root, out, state), "tailed applies");
            require(finite_pose(out), "tailed finite");
        }
    };
    // Tail physics off (the default): every tail bone keeps its pose bit for
    // bit while the coat and hair blow.
    std::vector<BoneTransform> off, on;
    ClothSettings settings;
    settings.wind = 2.0f;
    require(!settings.tails, "tail physics is off by default");
    run(settings, 120, off);
    for (int b = tail0; b <= tail_end; ++b)
        require(std::memcmp(&off[std::size_t(b)], &model[std::size_t(b)], sizeof(BoneTransform)) == 0,
                "a tail keeps its pose with tail physics off");
    const int hair_end = find(skeleton, "hair_end");
    require(distance(off[std::size_t(hair_end)], model[std::size_t(hair_end)]) > 0.5f,
            "the hair still blows");
    // On: the tail moves, muscle-stiff (within its tight swing), never
    // stretching, and much less than a cloth chain of the same shape would.
    settings.tails = true;
    run(settings, 120, on);
    float swing = 0.0f, stretch = 0.0f;
    for (int b = tail0 + 1; b <= tail_end; ++b) {
        const auto p = std::size_t(skeleton.parents[std::size_t(b)]);
        float rest[3], now[3];
        for (int i = 0; i < 3; ++i) {
            rest[i] = model[std::size_t(b)].position[i] - model[p].position[i];
            now[i] = on[std::size_t(b)].position[i] - on[p].position[i];
        }
        const float lr = std::sqrt(rest[0] * rest[0] + rest[1] * rest[1] + rest[2] * rest[2]);
        const float ln = std::sqrt(now[0] * now[0] + now[1] * now[1] + now[2] * now[2]);
        stretch = std::max(stretch, std::abs(ln - lr));
        const float c = (rest[0] * now[0] + rest[1] * now[1] + rest[2] * now[2]) / (lr * ln);
        swing = std::max(swing, std::acos(std::clamp(c, -1.0f, 1.0f)) / kDeg);
    }
    const float tip = distance(on[std::size_t(tail_end)], model[std::size_t(tail_end)]);
    std::printf("tails: off keeps the pose exactly; on the tip moves %.2f u, worst segment "
                "swing %.1f deg, stretch %.1e u\n",
                double(tip), double(swing), double(stretch));
    require(tip > 0.05f, "tail physics on moves the tail");
    require(stretch < 1e-2f, "a tail never stretches");
    // Each segment within the tail's swing from its carried rest, which
    // compounds at most down the chain: well inside the cloth limit.
    require(swing < 2.0f * kClothTailMaxSwingDeg, "a tail swings tightly");

    // Calm air (weather on, no wind): once settled, nothing moves at all:
    // no ripple, no shimmer.
    {
        Fixture f;
        ClothState state;
        const ClothEnvironment still = cloth_environment(true, 0.0f, 0.0f, 2.0f);
        std::vector<BoneTransform> a, b;
        for (int k = 0; k < 240; ++k)
            a = step(f, state, ClothSettings{}, still, BoneTransform{}, 1.0f / 60.0f);
        b = step(f, state, ClothSettings{}, still, BoneTransform{}, 1.0f / 60.0f);
        float moved = 0.0f;
        for (std::size_t i = 0; i < a.size(); ++i)
            moved = std::max(moved, distance(a[i], b[i]));
        std::printf("calm: settled %d, last frame moves %.2e u\n", int(state.settled),
                    double(moved));
        require(state.settled && moved < 1e-3f, "calm air: the drape holds perfectly still");
    }
    // The gust is one field over the garment: under a steady breeze every
    // hair node leans the same way at every instant (a travelling ripple
    // would swing neighbours opposite ways).
    {
        Fixture f;
        ClothState state;
        const ClothEnvironment breeze = cloth_environment(false, 0, 0, 1);
        int disagree = 0;
        std::vector<BoneTransform> previous;
        for (int k = 0; k < 600; ++k) {
            auto now = step(f, state, ClothSettings{}, breeze, BoneTransform{}, 1.0f / 60.0f);
            if (k > 120) {
                // Sideways velocity of each hair node along the breeze's normal.
                int plus = 0, minus = 0;
                for (const char* name : {"hair_1", "hair_2", "hair_3", "hair_end"}) {
                    const auto b = std::size_t(find(f.skeleton, name));
                    const float v = now[b].position[1] - previous[b].position[1];
                    plus += v > 1e-4f ? 1 : 0;
                    minus += v < -1e-4f ? 1 : 0;
                }
                disagree += plus && minus ? 1 : 0;
            }
            previous = now;
        }
        std::printf("gust: %d of 479 frames with hair nodes moving opposite ways\n", disagree);
        require(disagree < 48, "the gust sways a lock of hair as one piece");
    }
}

// ----- detection ----------------------------------------------------------------------

void test_detection() {
    Fixture f;
    const ClothRig& rig = f.rig;
    require(rig.fits(f.skeleton) && !rig.empty(), "fixture rig fits");
    auto node = [&](const char* name) { return rig.node_of[std::size_t(find(f.skeleton, name))]; };
    for (const char* name : {"hair_0", "hair_1", "hair_2", "hair_3", "hair_end", "chain_0",
                             "chain_1", "chain_end"})
        require(node(name) >= 0, std::string("simulated ") + name);
    for (const char* name : {"pelvis", "spine_1", "head", "hand_L", "leg_lower_R", "hair_2_TWIST"})
        require(node(name) < 0, std::string("never simulated ") + name);
    // The helper under the hair rides hair_2.
    require(rig.carry[std::size_t(find(f.skeleton, "hair_2_TWIST"))] == node("hair_2"),
            "excluded helper carried by its chain bone");
    // Chain order: hair_0 roots its chain and is pinned; hair_1 is its free
    // first child.
    const ClothNode& h0 = rig.nodes[std::size_t(node("hair_0"))];
    const ClothNode& h1 = rig.nodes[std::size_t(node("hair_1"))];
    require(h0.parent < 0 && h0.mode == ClothMode::Pinned, "chain root pinned");
    require(h1.parent == node("hair_0") && h1.primary && h1.mode == ClothMode::Free,
            "first child free and primary");
    require(h0.weight == 0.0f && rig.nodes[std::size_t(node("hair_end"))].weight == 1.0f,
            "weights run root 0 to tip 1");
    // The sheet: nine nodes, anchored on the body, hanging from the top row.
    require(rig.sheet_nodes == 9, "nine sheet nodes");
    int roots = 0;
    for (const auto& n : rig.nodes) {
        if (!n.sheet)
            continue;
        require(n.anchor >= 0 && f.classes[std::size_t(n.anchor)].role != Role::None,
                "sheet anchored to a body bone");
        if (n.parent < 0) {
            ++roots;
            require(f.model[std::size_t(n.bone)].position[2] == 38.0f, "sheet roots are the top row");
        } else {
            require(f.model[std::size_t(rig.nodes[std::size_t(n.parent)].bone)].position[2] >
                        f.model[std::size_t(n.bone)].position[2],
                    "a sheet node hangs from a node above it");
        }
    }
    require(roots == 3, "three sheet columns");
    require(rig.trees[std::size_t(ClothKind::Hair)] == 1 &&
                rig.trees[std::size_t(ClothKind::Chain)] == 1 &&
                rig.trees[std::size_t(ClothKind::Coat)] == 1 && rig.pieces() == 3,
            "kinds: one hair, one chain, the sheet as one cloth piece");
    require(rig.colliders.size() == 5 && !rig.authored_colliders,
            "fitted body shapes: torso, both thighs and both shins");
    require(rig.contacts.size() == rig.nodes.size() * rig.colliders.size(), "a contact per pair");
    require(!rig.links.empty() && !rig.authored_links, "fitted sheet links");
    {
        // The bind pose is never inside its own allowed shell.
        float deepest = -1e9f;
        for (std::size_t n = 0; n < rig.nodes.size(); ++n)
            for (std::size_t c = 0; c < rig.colliders.size(); ++c)
                deepest = std::max(deepest, cloth_depth(rig, f.model, n, c));
        require(deepest < 1e-4f, "bind clearance: nothing starts inside a shape");
    }
    // Constraint slaves never simulate.
    std::vector<char> constrained(f.skeleton.size(), 0);
    constrained[std::size_t(find(f.skeleton, "chain_0"))] = 1;
    const ClothRig slave = build_cloth_rig(f.skeleton, f.classes, &constrained);
    require(slave.node_of[std::size_t(find(f.skeleton, "chain_0"))] < 0,
            "a constraint slave is never simulated");
    // Bad input: an empty rig, never a crash.
    Skeleton broken = f.skeleton;
    broken.parents[3] = 7;
    require(build_cloth_rig(broken, f.classes).empty(), "invalid skeleton -> empty rig");
    require(build_cloth_rig(f.skeleton, {}).empty(), "class mismatch -> empty rig");
    // Limits: a skeleton of many long chains is capped whole trees at a time.
    Skeleton many = f.skeleton;
    for (int c = 0; c < 300; ++c) {
        int parent = find(many, "head");
        for (int k = 0; k < 4; ++k) {
            many.names.push_back("hair_x" + std::to_string(c) + "_" + std::to_string(k));
            many.parents.push_back(std::int16_t(parent));
            many.bind_local.push_back(at(-1, 0, 0));
            parent = int(many.names.size() - 1);
        }
        if (many.size() > kMaxBones - 8)
            break;
    }
    const ClothRig capped = build_cloth_rig(many, classify(many));
    require(capped.nodes.size() <= kMaxClothNodes && capped.chain_first.size() <= kMaxClothChains,
            "detection bounded");
    require(capped.dropped > 0, "overflowing trees are dropped");
}

// ----- kernels ------------------------------------------------------------------------

void test_kernels() {
    const float x[3] = {1, 0, 0}, y[3] = {0, 2, 0}, nx[3] = {-3, 0, 0};
    Quat q = rotation_between(x, y);
    float out[3];
    quat_rotate(q, x, out);
    require(std::abs(out[0]) < 1e-5f && std::abs(out[1] - 1) < 1e-5f, "x onto y");
    q = rotation_between(x, nx);
    quat_rotate(q, x, out);
    require(std::abs(out[0] + 1) < 1e-5f, "opposite directions");
    const float zero[3]{};
    q = rotation_between(zero, x);
    require(q.w == 1.0f, "degenerate -> identity");
    float to[3] = {0, 5, 0};
    require(clamp_swing(x, to, 30 * kDeg), "90 degrees clamps");
    const float angle = std::acos((to[0]) / std::sqrt(to[0] * to[0] + to[1] * to[1])) / kDeg;
    require(std::abs(angle - 30) < 0.01f && std::abs(std::sqrt(to[0] * to[0] + to[1] * to[1]) - 5) < 1e-4f,
            "clamped to 30 degrees, length kept");
    float small[3] = {1, 0.1f, 0};
    require(!clamp_swing(x, small, 30 * kDeg), "small swing untouched");
    BoneTransform t = at(3, -2, 7);
    t.scale = 2.0f;
    const float axis[3] = {0.3f, 0.4f, 0.5f};
    t.rotation = quat_axis_angle(axis, 1.1f);
    const BoneTransform identity = concat(inverse_transform(t), t);
    require(std::abs(identity.position[0]) < 1e-4f && std::abs(identity.position[2]) < 1e-4f &&
                std::abs(identity.scale - 1) < 1e-5f && std::abs(std::abs(identity.rotation.w) - 1) < 1e-5f,
            "inverse transform");
    const ClothEnvironment breeze = cloth_environment(false, 200, 500, 2);
    require(std::abs(std::sqrt(breeze.wind[0] * breeze.wind[0] + breeze.wind[1] * breeze.wind[1]) -
                     kClothBreeze) < 1e-3f,
            "weather off: the ambient breeze");
    const ClothEnvironment storm = cloth_environment(true, 90, 420, 1.4f);
    require(std::abs(storm.wind[1] - 420) < 1e-2f && std::abs(storm.wind[0]) < 1e-2f &&
                storm.gust == 1.4f,
            "weather on: its direction and speed");
}

// ----- solver -------------------------------------------------------------------------

// Every simulated parent -> child segment keeps its animated length.
float worst_stretch(const Fixture& f, const std::vector<BoneTransform>& out) {
    float worst = 0.0f;
    for (const auto& node : f.rig.nodes) {
        if (node.parent < 0)
            continue;
        const auto& parent = f.rig.nodes[std::size_t(node.parent)];
        const float rest = node.sheet || parent.sheet
                               ? -1.0f
                               : distance(f.model[std::size_t(node.bone)], f.model[std::size_t(parent.bone)]);
        if (rest < 0)
            continue;
        worst = std::max(worst, std::abs(distance(out[std::size_t(node.bone)],
                                                  out[std::size_t(parent.bone)]) - rest));
    }
    return worst;
}

void test_stability() {
    Fixture f;
    ClothState state;
    ClothSettings settings;
    settings.wind = 2.0f;
    settings.gravity = 2.0f;
    std::uint32_t rng = 0x2468ACEu;
    auto random = [&] {
        rng = rng * 1664525u + 1013904223u;
        return float(rng >> 8) / float(1u << 24);
    };
    float worst = 0.0f;
    float farthest = 0.0f;
    for (int i = 0; i < 10000; ++i) {
        BoneTransform root{};
        const float t = float(i) / 60.0f;
        // Run in circles, bob, turn and sometimes hitch.
        root.position[0] = 120.0f * std::cos(t * 1.7f);
        root.position[1] = 120.0f * std::sin(t * 1.7f);
        root.position[2] = 6.0f * std::sin(t * 9.0f);
        const float yaw[3] = {0, 0, 1};
        root.rotation = quat_axis_angle(yaw, t * 1.7f + 1.57f);
        const float dt = random() < 0.05f ? 0.2f : random() * 0.04f;
        const ClothEnvironment env = wind_toward(std::cos(t * 0.3f), std::sin(t * 0.3f), 900.0f);
        bool applied = false;
        const auto out = step(f, state, settings, env, root, dt, nullptr, &applied);
        require(applied, "every stable step applies");
        require(finite_pose(out), "10k steps stay finite");
        worst = std::max(worst, worst_stretch(f, out));
        for (const auto& node : f.rig.nodes)
            farthest = std::max(farthest, distance(out[std::size_t(node.bone)], f.model[std::size_t(node.bone)]));
        for (int k = 0; k < 3; ++k)
            require(std::isfinite(state.velocity[std::size_t(k)]), "finite velocity");
        if (i % 2000 == 0)
            for (std::size_t m = 0; m < out.size(); ++m) {
                const Matrix3x4 matrix = to_matrix(concat(root, out[m]));
                for (const auto& row : matrix.m)
                    for (float v : row)
                        require(std::isfinite(v), "finite palette matrix");
            }
    }
    std::printf("stability: 10000 steps, worst stretch %.2e u, farthest node %.1f u\n",
                double(worst), double(farthest));
    require(worst < 1e-3f, "chains never stretch");
    require(farthest < 60.0f, "nodes stay near their bones");
}

// The world position of a bone of `out` under `root`.
void world_of(const BoneTransform& root, const BoneTransform& model, float out[3]) {
    const BoneTransform w = concat(root, model);
    for (int i = 0; i < 3; ++i)
        out[i] = w.position[i];
}

void test_gravity_and_wind() {
    Fixture f;
    const int tip = find(f.skeleton, "hair_end");
    const BoneTransform root{};
    auto settle = [&](ClothSettings settings, ClothEnvironment env) {
        ClothState state;
        std::vector<BoneTransform> out;
        for (int i = 0; i < 240; ++i)
            out = step(f, state, settings, env, root, 1.0f / 60.0f);
        float p[3];
        world_of(root, out[std::size_t(tip)], p);
        return std::array<float, 3>{p[0], p[1], p[2]};
    };
    ClothSettings still;
    still.gravity = 0.0f;
    still.wind = 0.0f;
    const auto rest = settle(still, calm());
    float bind[3];
    world_of(root, f.model[std::size_t(tip)], bind);
    require(std::abs(rest[0] - bind[0]) < 0.05f && std::abs(rest[2] - bind[2]) < 0.05f,
            "no gravity and no wind: the rest shape");
    ClothSettings heavy;
    heavy.wind = 0.0f;
    const auto drape = settle(heavy, calm());
    // Default gravity sags the authored shape a little; double gravity and a
    // soft spring let it hang much further.
    require(drape[2] < bind[2] - 0.5f, "gravity drapes the horizontal hair");
    ClothSettings limp;
    limp.wind = 0.0f;
    limp.gravity = 2.0f;
    limp.stiffness = 0.0f;
    const auto hang = settle(limp, calm());
    require(hang[2] < drape[2] - 4.0f, "more gravity and less stiffness hang further");
    std::printf("gravity: hair tip %.2f u below its rest\n", double(bind[2] - drape[2]));
    ClothSettings windy;
    windy.gravity = 0.0f;
    windy.wind = 1.0f;
    const auto east = settle(windy, wind_toward(0, 1, 400.0f));
    const auto west = settle(windy, wind_toward(0, -1, 400.0f));
    require(east[1] > bind[1] + 1.0f && west[1] < bind[1] - 1.0f,
            "wind blows the hair downwind");
    std::printf("wind: hair tip +Y %.2f / -Y %.2f u\n", double(east[1] - bind[1]),
                double(west[1] - bind[1]));
    // The sheet in front of the hips is blown back against the body but never
    // into the torso capsule deeper than it rests.
    const auto toward_body = settle(windy, wind_toward(-1, 0, 900.0f));
    (void)toward_body;
    ClothState state;
    ClothSettings strong;
    strong.wind = 1.0f;  // a storm (420 u/s) straight at the body
    std::vector<BoneTransform> out;
    for (int i = 0; i < 240; ++i)
        out = step(f, state, strong, wind_toward(-1, 0, 420.0f), root, 1.0f / 60.0f);
    float deepest = 0.0f;
    for (std::size_t n = 0; n < f.rig.nodes.size(); ++n)
        for (std::size_t c = 0; c < f.rig.colliders.size(); ++c)
            if (f.rig.nodes[n].sheet && f.rig.nodes[n].parent >= 0)
                deepest = std::max(deepest, cloth_depth(f.rig, out, n, c));
    std::printf("keep-out: deepest sheet node %.2f u inside its allowed radius\n", double(deepest));
    require(deepest < 1.0f, "the sheet stays out of the body");
}

void test_freeze_and_snap() {
    Fixture f;
    ClothState state;
    ClothSettings settings;
    const ClothEnvironment env = wind_toward(1, 1, 500.0f);
    BoneTransform root{};
    std::vector<BoneTransform> live;
    for (int i = 0; i < 90; ++i)
        live = step(f, state, settings, env, root, 1.0f / 60.0f);
    ClothSettings frozen = settings;
    frozen.freeze = true;
    const auto held = step(f, state, frozen, env, root, 1.0f / 60.0f);
    for (std::size_t i = 0; i < held.size(); ++i)
        require(distance(held[i], live[i]) < 1e-3f, "freeze holds the drape it shows");
    for (int i = 0; i < 120; ++i) {
        const auto again = step(f, state, frozen, wind_toward(-1, 0, 900.0f), root, 1.0f / 30.0f);
        for (std::size_t b = 0; b < again.size(); ++b)
            require(distance(again[b], held[b]) < 1e-3f, "a frozen drape ignores time and wind");
    }
    // Moving the frozen character carries its drape rigidly.
    BoneTransform moved{};
    moved.position[0] = 30.0f;
    const auto carried = step(f, state, frozen, env, moved, 1.0f / 60.0f);
    for (std::size_t b = 0; b < carried.size(); ++b)
        require(distance(carried[b], held[b]) < 1e-3f, "frozen drape follows the body");
    require(state.settled, "a frozen drape needs no ticks");

    // Teleport: a 500 u jump snaps and settles exactly like a fresh state.
    ClothState fresh;
    ClothSettings calm_settings;
    calm_settings.wind = 0.0f;
    std::vector<BoneTransform> before;
    for (int i = 0; i < 60; ++i)
        before = step(f, state, calm_settings, calm(), root, 1.0f / 60.0f);
    BoneTransform far{};
    far.position[0] = 500.0f;
    far.position[1] = -320.0f;
    const std::uint32_t snaps = state.snaps;
    const auto jumped = step(f, state, calm_settings, calm(), far, 1.0f / 60.0f);
    require(state.snaps == snaps + 1, "the teleport snapped");
    const auto clean = step(f, fresh, calm_settings, calm(), far, 1.0f / 60.0f);
    for (std::size_t b = 0; b < jumped.size(); ++b)
        require(distance(jumped[b], clean[b]) < 1e-3f, "a teleport equals a fresh start");
    require(worst_stretch(f, jumped) < 1e-3f, "no spaghetti after a teleport");
    // A cut snaps as well.
    std::vector<BoneTransform> model = f.model;
    ClothStep cut;
    cut.dt = 1.0f / 60.0f;
    cut.cut = true;
    require(apply_cloth(f.rig, calm_settings, calm(), cut, far, model, state) &&
                state.snaps == snaps + 2,
            "a clip cut snaps");
}

// Multi-pass fixed-step exports: a shot start cuts the drape whatever ran
// before it (another pass, wall-clock editing, a different history), restarts
// the gust clock, and steps by shot seconds, so every pass is identical.
void test_shot_determinism() {
    require(cloth_shot_cut(true, 0.0, false, -1.0), "a shot start cuts");
    require(cloth_shot_cut(true, 0.5, true, 3.0), "a shot jumping back cuts");
    require(!cloth_shot_cut(true, 0.5, true, 0.4), "a running shot does not cut");
    require(!cloth_shot_cut(false, -1.0, true, 3.0), "no shot, no shot cut");
    require(cloth_step_seconds(true, 0.0, false, 0.0, 99.0, false, -1.0, 1.0, false) == 0.0f,
            "the first shot frame steps nothing (wall time ignored)");
    require(std::abs(cloth_step_seconds(true, 1.0 + 1.0 / 60.0, true, 0.2, 99.0, true, 1.0, 1.0,
                                        false) - 1.0f / 60.0f) < 1e-6f,
            "a live shot steps by shot seconds");
    require(cloth_step_seconds(true, 9.0, false, 0.0, 0.0, true, 1.0, 0.0, false) == 0.25f,
            "a long shot step clamps");
    require(std::abs(cloth_step_seconds(false, -1.0, true, 0.05, 99.0, false, -1.0, 1.0, false) -
                     0.05f) < 1e-6f,
            "a moving replay steps by its own step");
    require(cloth_step_seconds(false, -1.0, true, 0.05, 99.0, false, -1.0, 1.0, true) == 0.0f,
            "a second solve within one tick steps nothing");
    require(std::abs(cloth_step_seconds(false, -1.0, false, 0.0, 1.1, false, -1.0, 1.0, false) -
                     0.1f) < 1e-5f,
            "paused editing follows the wall clock");
    require(cloth_step_seconds(false, -1.0, false, 0.0, 5.0, false, -1.0, -1.0, false) == 0.0f,
            "the first wall-clock solve steps nothing");
    // The Stage timescale scales only the paused wall-clock step: a shot or a
    // moving replay already carries its own speed.
    require(std::abs(cloth_step_seconds(false, -1.0, false, 0.0, 1.1, false, -1.0, 1.0, false,
                                        0.25) - 0.025f) < 1e-5f,
            "0.25x paused editing steps a quarter of the wall clock");
    require(std::abs(cloth_step_seconds(false, -1.0, false, 0.0, 1.1, false, -1.0, 1.0, false,
                                        2.0) - 0.2f) < 1e-5f,
            "2x paused editing steps twice the wall clock");
    require(cloth_step_seconds(false, -1.0, false, 0.0, 1.1, false, -1.0, 1.0, false, 4.0) ==
                0.25f,
            "a timescaled wall-clock step still clamps");
    require(std::abs(cloth_step_seconds(false, -1.0, false, 0.0, 1.1, false, -1.0, 1.0, false,
                                        std::numeric_limits<double>::quiet_NaN()) - 0.1f) < 1e-5f,
            "a NaN timescale runs at 1x");
    require(std::abs(cloth_step_seconds(false, -1.0, true, 0.05, 99.0, false, -1.0, 1.0, false,
                                        0.25) - 0.05f) < 1e-6f,
            "a moving replay ignores the Stage timescale");
    require(std::abs(cloth_step_seconds(true, 1.0 + 1.0 / 60.0, false, 0.0, 99.0, true, 1.0, 1.0,
                                        false, 0.25) - 1.0f / 60.0f) < 1e-6f,
            "a live shot ignores the Stage timescale");

    Fixture f;
    ClothSettings settings;
    settings.wind = 1.0f;
    const ClothEnvironment env = wind_toward(1, 1, 500.0f);
    const BoneTransform root{};
    auto pass = [&](ClothState& state, double& clock_after_cut) {
        std::vector<BoneTransform> frames;
        for (int frame = 0; frame < 48; ++frame) {
            std::vector<BoneTransform> model = f.model;
            ClothStep shot;
            shot.cut = frame == 0;
            shot.dt = frame == 0 ? 0.0f : 1.0f / 60.0f;
            require(apply_cloth(f.rig, settings, env, shot, root, model, state), "pass frame");
            if (frame == 0)
                clock_after_cut = state.clock;
            frames.insert(frames.end(), model.begin(), model.end());
        }
        return frames;
    };
    ClothState first, second;
    for (int i = 0; i < 37; ++i)
        step(f, first, settings, env, root, 1.0f / 45.0f);
    for (int i = 0; i < 211; ++i)
        step(f, second, settings, wind_toward(-1, 0, 900.0f), root, 1.0f / 30.0f);
    require(first.clock != second.clock, "the two histories differ");
    double clock_a = -1.0, clock_b = -2.0;
    const auto a = pass(first, clock_a);
    const auto b = pass(second, clock_b);
    require(clock_a == clock_b, "a cut restarts the gust clock");
    require(a.size() == b.size(), "same frame count");
    float worst = 0.0f;
    for (std::size_t i = 0; i < a.size(); ++i)
        worst = std::max(worst, distance(a[i], b[i]));
    std::printf("shot determinism: worst pass difference %.6f u\n", double(worst));
    require(worst == 0.0f, "two passes of one shot drape identically");
}

void test_overrides_and_bad_input() {
    Fixture f;
    ClothSettings settings;
    settings.wind = 2.0f;
    const ClothEnvironment env = wind_toward(0, 1, 900.0f);
    const BoneTransform root{};
    Pose pose;
    pose.set_bone(bone_key("hair_0"), {10.0f, 0.0f, 0.0f});
    ClothState state;
    std::vector<BoneTransform> out;
    for (int i = 0; i < 120; ++i)
        out = step(f, state, settings, env, root, 1.0f / 60.0f, &pose);
    for (const char* name : {"hair_0", "hair_1", "hair_2", "hair_3", "hair_end", "hair_2_TWIST"}) {
        const auto bone = std::size_t(find(f.skeleton, name));
        require(distance(out[bone], f.model[bone]) < 1e-4f,
                std::string("a user-posed chain keeps its FK pose: ") + name);
    }
    require(distance(out[std::size_t(find(f.skeleton, "chain_end"))],
                     f.model[std::size_t(find(f.skeleton, "chain_end"))]) > 0.1f,
            "other chains still move");

    // Disabled: nothing changes.
    ClothSettings off;
    off.enabled = false;
    bool applied = true;
    const auto untouched = step(f, state, off, env, root, 1.0f / 60.0f, nullptr, &applied);
    require(!applied && !state.valid, "disabled: not applied, state reset");
    for (std::size_t b = 0; b < untouched.size(); ++b)
        require(distance(untouched[b], f.model[b]) == 0.0f, "disabled leaves the pose");

    // NaN and nonsense never reach the palette.
    const float nan = std::numeric_limits<float>::quiet_NaN();
    BoneTransform bad_root{};
    bad_root.position[1] = nan;
    const auto a = step(f, state, settings, env, bad_root, 1.0f / 60.0f, nullptr, &applied);
    require(!applied && finite_pose(a), "NaN root rejected, pose untouched");
    ClothEnvironment bad_env = env;
    bad_env.wind[0] = nan;
    step(f, state, settings, bad_env, root, 1.0f / 60.0f, nullptr, &applied);
    require(!applied, "NaN wind rejected");
    step(f, state, settings, env, root, nan, nullptr, &applied);
    require(!applied, "NaN dt rejected");
    {
        std::vector<BoneTransform> model = f.model;
        model[std::size_t(find(f.skeleton, "head"))].rotation.w = nan;
        ClothStep s;
        s.dt = 1.0f / 60.0f;
        require(!apply_cloth(f.rig, settings, env, s, root, model, state) &&
                    std::isnan(model[std::size_t(find(f.skeleton, "head"))].rotation.w),
                "NaN bone rejected, model untouched");
        std::vector<BoneTransform> short_model(3);
        require(!apply_cloth(f.rig, settings, env, s, root, short_model, state),
                "size mismatch rejected");
    }
    ClothSettings wild;
    wild.stiffness = 50.0f;
    wild.damping = -3.0f;
    wild.gravity = 1e9f;
    wild.wind = 1e9f;
    for (float dt : {-1.0f, 0.0f, 1e6f, 1.0f / 60.0f}) {
        const auto o = step(f, state, wild, env, root, dt, nullptr, &applied);
        require(applied && finite_pose(o) && worst_stretch(f, o) < 1e-3f,
                "out-of-range amounts and steps stay bounded");
    }
    // Non-finite rest pose falls back cleanly without UB or iterator invalidation.
    {
        std::vector<BoneTransform> bad_rest = f.model;
        bad_rest[0].position[0] = nan;
        const ClothRig built = build_cloth_rig(f.skeleton, f.classes, nullptr, nullptr, &bad_rest);
        require(built.fits(f.skeleton) && built.nodes.size() == f.rig.nodes.size(),
                "non-finite rest pose ignored safely");
    }
    // Diagonally angled tapered capsule: push_out projects orthogonally to the
    // tilted axis and moves a sheet node on the far half back onto its goal side.
    {
        Skeleton s = character();
        auto classes = classify(s);
        ClothFeModel fe;
        fe.controls = {"pelvis", "$cloth_m0p4"};
        fe.static_nodes = 1;
        fe.masks = {0, 0xFFFF};
        fe.radii = {0.0f, 1.0f};
        FeShape cap;
        cap.control = 0;
        cap.capsule = true;
        // Diagonal capsule centered at (3, 0, 32) in world (pelvis at (0, 0, 40)),
        // axis (12, 12, 12), radius 3.5 -> 2.5 (allowed ~4.0 at midpoint).
        cap.center[0][0] = -3.0f;
        cap.center[0][1] = -6.0f;
        cap.center[0][2] = -14.0f;
        cap.radius[0] = 3.5f;
        cap.center[1][0] = 9.0f;
        cap.center[1][1] = 6.0f;
        cap.center[1][2] = -2.0f;
        cap.radius[1] = 2.5f;
        cap.mask = 0xFFFF;
        fe.shapes.push_back(cap);
        // Hard drive onto pelvis so goal stays clear at (8, 0, 32) (+X side).
        fe.offsets.push_back({0, 1, -1.0f});
        const ClothRig cap_rig = build_cloth_rig(s, classes, nullptr, &fe);
        const int cloth_bone = find(s, "$cloth_m0p4");
        require(cloth_bone >= 0 && cap_rig.node_of[std::size_t(cloth_bone)] >= 0,
                "angled capsule test sheet node found");
        std::vector<BoneTransform> cap_pose;
        require(solve_model(s, {}, cap_pose), "angled capsule pose solve");
        ClothState st;
        ClothSettings stiff = settings;
        stiff.gravity = 0.0f;
        stiff.wind = 0.0f;
        ClothStep cs;
        cs.dt = 1.0f / 60.0f;
        // Frame 1: settle at bind (8, 0, 32).
        require(apply_cloth(cap_rig, stiff, calm(), cs, BoneTransform{}, cap_pose, st),
                "angled capsule bind settle");
        // Frame 2: shift animated target +6.5 u so drape = position + (goal - target)
        // lands at ~(1.5, 0.5, 32) inside the far (-X) half of the diagonal capsule
        // while goal remains clear on the (+X) side at (8, 0, 32).
        require(solve_model(s, {}, cap_pose), "angled capsule frame 2 base");
        cap_pose[std::size_t(cloth_bone)].position[0] = 14.5f;
        cap_pose[std::size_t(cloth_bone)].position[1] = -0.5f;
        cap_pose[std::size_t(cloth_bone)].position[2] = 32.0f;
        require(apply_cloth(cap_rig, stiff, calm(), cs, BoneTransform{}, cap_pose, st),
                "angled capsule push_out applies");
        require(finite_pose(cap_pose), "angled capsule output finite");
        const float depth = cloth_depth(cap_rig, cap_pose,
                                        std::size_t(cap_rig.node_of[std::size_t(cloth_bone)]), 0);
        require(depth < 0.05f, "angled capsule clears pushed sheet node");
        // Confirm it exited across the diagonal capsule onto the +X goal side.
        require(cap_pose[std::size_t(cloth_bone)].position[0] > 4.5f,
                "angled capsule exits onto goal side");
    }
    // Recovers after bad input.
    ClothState after;
    const auto good = step(f, after, settings, env, root, 1.0f / 60.0f, nullptr, &applied);
    require(applied && finite_pose(good), "a good solve after bad input");
}

// ----- wire ---------------------------------------------------------------------------

void test_wire() {
    ClothSettings c;
    c.enabled = false;
    c.freeze = true;
    c.stiffness = 0.12f;
    c.damping = 1.0f;
    c.gravity = 1.73f;
    c.wind = 2.0f;
    float row[3];
    require(encode_cloth_row(c, row), "encode cloth row");
    require(row[0] == 2.0f && row[1] == float(12 | (100 << 8)) && row[2] == float(173 | (200 << 8)),
            "cloth row packing");
    ClothSettings back;
    require(decode_cloth_row(row, back) && back.same(c), "cloth row round trip");
    // Tail physics: flag bit 2, off by default (an older row never sets it).
    ClothSettings tails;
    tails.tails = true;
    require(!tails.is_default() && !tails.same(ClothSettings{}), "tails is a setting");
    require(encode_cloth_row(tails, row) && row[0] == 5.0f && decode_cloth_row(row, back) &&
                back.tails && back.enabled && back.same(tails),
            "tails round trip");
    row[0] = 1.0f;
    require(decode_cloth_row(row, back) && !back.tails, "an older row keeps tails off");
    ClothSettings defaults;
    require(encode_cloth_row(defaults, row) && decode_cloth_row(row, back) && back.is_default(),
            "default settings round trip");
    ClothSettings messy;
    messy.stiffness = 0.456f;
    messy.wind = 9.0f;
    require(normalize_cloth(messy) && messy.stiffness == 0.46f && messy.wind == 2.0f,
            "normalize rounds and clamps");
    messy.gravity = std::numeric_limits<float>::infinity();
    require(!normalize_cloth(messy), "non-finite amount rejected");
    for (const auto& bad : std::vector<std::array<float, 3>>{{8, 0, 0},
                                                             {0, float(101), 0},
                                                             {0, float(101 << 8), 0},
                                                             {0, 0, float(201)},
                                                             {0, 0, float(201 << 8)},
                                                             {0.5f, 0, 0},
                                                             {-1, 0, 0},
                                                             {0, 0, float(1 << 16)}}) {
        ClothSettings out;
        require(!decode_cloth_row(bad.data(), out), "bad cloth row rejected");
    }
    // A DLYRIG01 block: one cloth row per character, never a default one.
    RigWireBlock block{};
    std::memcpy(block.header.magic, kWireMagic, sizeof(kWireMagic));
    block.header.sequence = 2;
    block.header.abi = kWireAbi;
    auto add = [&](std::uint32_t uid, std::uint32_t key, const float v[3]) {
        RigWireRow& r = block.rows[block.header.count++];
        r.uid = uid;
        r.key = key;
        for (int i = 0; i < 3; ++i)
            r.value[i] = v[i];
    };
    require(encode_cloth_row(c, row), "encode");
    add(7, kClothKey, row);
    add(7, kClothKey, row);  // duplicate
    float plain[3];
    encode_cloth_row(defaults, plain);
    add(8, kClothKey, plain);  // default: never written
    const float preset[3] = {1, 0, 0};
    add(9, kPresetKey, preset);
    PoseConfig config;
    require(decode(block, config), "decode block");
    const Pose* seven = config.find(7);
    require(seven && seven->cloth.same(c) && !seven->edited() && !seven->empty(),
            "cloth row decoded onto its character");
    require(config.find(8) == nullptr && config.rejected == 2,
            "duplicate and default cloth rows rejected");
    require(config.find(9) && config.find(9)->cloth.is_default(), "no row: default cloth");
}

// ----- installed game ------------------------------------------------------------------

std::filesystem::path pak_path() {
#ifdef _WIN32
    wchar_t* env = nullptr;
    std::size_t length = 0;
    if (_wdupenv_s(&env, &length, L"DOLLY_DEADLOCK_PAK") == 0 && env) {
        std::filesystem::path path(env);
        free(env);
        return path;
    }
#else
    if (const char* env = std::getenv("DOLLY_DEADLOCK_PAK"))
        return env;
#endif
    return R"(B:\SteamLibrary\steamapps\common\Deadlock\game\citadel\pak01_dir.vpk)";
}

// How a coat clears the legs in `pose` (model space): the deepest sheet node
// inside a leg shape's allowed shell, how many are inside by more than 0.25 u,
// and the worst link length against its range (1: at its longest / shortest
// allowed length; a tear stretches far past 1).
struct Clearance {
    float deepest = 0.0f;
    int inside = 0;
    float stretch = 1.0f;  // worst link length / goal length (1: as authored)
    float squash = 1.0f;   // shortest
};

bool leg_shape(const ClothRig& rig, const Skeleton& bind, std::size_t c) {
    const std::string& name = bind.names[std::size_t(rig.colliders[c].bone[0])];
    return name.rfind("leg_upper", 0) == 0 || name.rfind("leg_lower", 0) == 0;
}

Clearance clearance(const ClothRig& rig, const Skeleton& bind, const std::vector<BoneTransform>& pose,
                    const std::vector<float>& goals) {
    Clearance out;
    for (std::size_t c = 0; c < rig.colliders.size(); ++c) {
        if (!leg_shape(rig, bind, c))
            continue;
        for (std::size_t n = 0; n < rig.nodes.size(); ++n) {
            if (!rig.nodes[n].sheet)
                continue;
            const float d = cloth_depth(rig, pose, n, c);
            out.deepest = std::max(out.deepest, d);
            out.inside += d > 0.25f ? 1 : 0;
        }
    }
    for (const ClothLink& link : rig.links) {
        const float* a = pose[std::size_t(rig.nodes[link.a].bone)].position;
        const float* b = pose[std::size_t(rig.nodes[link.b].bone)].position;
        const float l = std::sqrt((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) +
                                  (a[2] - b[2]) * (a[2] - b[2]));
        const float* ga = &goals[std::size_t(link.a) * 3];
        const float* gb = &goals[std::size_t(link.b) * 3];
        const float g = std::sqrt((ga[0] - gb[0]) * (ga[0] - gb[0]) + (ga[1] - gb[1]) * (ga[1] - gb[1]) +
                                  (ga[2] - gb[2]) * (ga[2] - gb[2]));
        if (g < 1e-3f)
            continue;
        const float ratio = l / (std::max(g, link.rest_length) * link.max_scale);
        out.stretch = std::max(out.stretch, ratio);
        out.squash = std::min(out.squash, l / (std::min(g, link.rest_length) * link.min_scale));
    }
    return out;
}

// Plays `frames` solves of `sample(t)` at 60 Hz from t = 0 and returns the
// last cloth output; every step must apply and stay finite.
template <class Sample>
std::vector<BoneTransform> play(const ClothRig& rig, const ClothSettings& settings,
                                const ClothEnvironment& env, int frames, Sample&& sample,
                                const std::string& tag) {
    ClothState state;
    std::vector<BoneTransform> out;
    for (int k = 0; k <= frames; ++k) {
        out = sample(double(k) / 60.0);
        ClothStep st;
        st.dt = 1.0f / 60.0f;
        require(apply_cloth(rig, settings, env, st, BoneTransform{}, out, state), tag + ": applies");
        require(finite_pose(out), tag + ": finite");
    }
    return out;
}

void report(const char* tag, const Clearance& off, const Clearance& on) {
    std::printf("  %s: cloth off %d coat nodes inside the legs (deepest %.2f u); cloth v2 %d "
                "(deepest %.2f u), links %.2f..%.2f of their goal range\n",
                tag, off.inside, double(off.deepest), on.inside, double(on.deepest),
                double(on.squash), double(on.stretch));
}

// FE description census over the installed characters.
struct FeAudit {
    std::size_t parsed = 0, with_fe = 0, with_shapes = 0, with_rods = 0, with_offsets = 0;
    std::size_t capsules = 0, spheres = 0, rods = 0, offsets = 0, skipped = 0;
    std::size_t bound_shapes = 0, fitted = 0, bound_links = 0, driven = 0;
    void add(const ClothFeModel& fe, const ClothRig& rig) {
        ++parsed;
        if (fe.empty())
            return;
        ++with_fe;
        std::size_t caps = 0;
        for (const auto& shape : fe.shapes)
            caps += shape.capsule ? 1 : 0;
        capsules += caps;
        spheres += fe.shapes.size() - caps;
        rods += fe.rods.size();
        offsets += fe.offsets.size();
        skipped += fe.skipped;
        with_shapes += fe.shapes.empty() ? 0 : 1;
        with_rods += fe.rods.empty() ? 0 : 1;
        with_offsets += fe.offsets.empty() ? 0 : 1;
        for (const auto& c : rig.colliders)
            bound_shapes += c.authored ? 1 : 0;
        fitted += !rig.empty() && !rig.authored_colliders ? 1 : 0;
        bound_links += rig.authored_links ? rig.links.size() : 0;
        driven += rig.driven_nodes;
    }
    void print(std::size_t characters) const {
        std::printf("FE audit: %zu/%zu parsed, %zu with an FE model, %zu with shapes (%zu capsules, "
                    "%zu spheres), %zu with rods (%zu), %zu with control offsets (%zu), %zu rows "
                    "skipped\n",
                    parsed, characters, with_fe, with_shapes, capsules, spheres, with_rods, rods,
                    with_offsets, offsets, skipped);
        std::printf("FE bound: %zu authored shapes, %zu authored sheet links, %zu driven sheet nodes, "
                    "%zu rigs on fitted shapes\n",
                    bound_shapes, bound_links, driven, fitted);
    }
};

// How a coat lies on a character that lies down (model space, floor at z 0):
// the highest sheet node over the body top (pelvis, spine and legs), the
// lowest sheet node, how many nodes rise more than `spike` u over the body
// and the worst link ratio.
struct Lying {
    float over = -1e9f;      // highest sheet node above the body top
    float lowest = 1e9f;     // lowest sheet node z
    float body_top = -1e9f;  // highest pelvis / spine / leg bone z
    int spikes = 0;
    float stretch = 1.0f, squash = 1.0f;
    bool finite = true;
};

Lying lying_measure(const ClothRig& rig, const Skeleton& bind, const std::vector<BoneTransform>& pose,
                    const std::vector<float>& goals, float spike) {
    Lying out;
    for (std::size_t b = 0; b < bind.size(); ++b) {
        const std::string& n = bind.names[b];
        if (n == "pelvis" || n.rfind("spine_", 0) == 0 || n.rfind("leg_upper", 0) == 0 ||
            n.rfind("leg_lower", 0) == 0 || n.rfind("ankle", 0) == 0)
            out.body_top = std::max(out.body_top, pose[b].position[2]);
    }
    for (const auto& node : rig.nodes) {
        if (!node.sheet)
            continue;
        const float z = pose[std::size_t(node.bone)].position[2];
        out.finite = out.finite && std::isfinite(z);
        out.over = std::max(out.over, z - out.body_top);
        out.lowest = std::min(out.lowest, z);
        out.spikes += z > out.body_top + spike ? 1 : 0;
    }
    const Clearance c = clearance(rig, bind, pose, goals);
    out.stretch = c.stretch;
    out.squash = c.squash;
    return out;
}

void lying_report(const char* tag, const Lying& off, const Lying& on) {
    std::printf("  %s: body top %.1f u; cloth off: top node %+.1f u over it, lowest %.1f u, %d "
                "spikes; cloth: %+.1f u, lowest %.1f u, %d spikes, links %.2f..%.2f\n",
                tag, double(off.body_top), double(off.over), double(off.lowest), off.spikes,
                double(on.over), double(on.lowest), on.spikes, double(on.squash), double(on.stretch));
}

// Abrams on his back: a real knockdown clip and a 90 degree pelvis pitch on
// the idle (the coat's sheet roots stay where the idle hangs them, so only
// the FE goals and the solver carry the coat down with him). The coat must
// drape onto the body and the floor: no node standing up over the body, none
// under the floor, nothing stretched.
void test_abrams_lying(const dolly::vnmclip::ClipLibrary& library, const Skeleton& skeleton,
                       const Skeleton& base, const ConstraintRig& constraints, const ClothRig& rig) {
    namespace vc = dolly::vnmclip;
    std::string error;
    const ClothEnvironment calm = cloth_environment(false, 0, 0, 1);
    const ClothSettings defaults;
    std::vector<float> goals;
    const float kSpike = 14.0f;  // a thigh is ~14 u thick: anything higher stands up
    // 1. The knockdown: lying on the floor.
    const std::string path = "models/heroes_wip/abrams/clips/knockdown_large_loop.vnmclip_c";
    const auto clip = vc::load_clip(library, path, &error);
    require(clip != nullptr, "decode knockdown_large_loop: " + error);
    vc::ClipBinding binding;
    require(vc::make_binding(*clip, skeleton, binding), "bind knockdown_large_loop");
    auto knocked = [&](double t) {
        Skeleton frame = skeleton;
        require(vc::sample_clip(*clip, binding, skeleton, t, true, true, frame.bind_local.data(),
                                frame.size()),
                "sample knockdown_large_loop");
        std::vector<BoneTransform> out;
        require(solve_model(frame, {}, out) && apply_constraints(constraints, out),
                "solve knockdown_large_loop");
        return out;
    };
    const auto down = knocked(0.5);
    require(cloth_goals(rig, down, goals), "knockdown goals");
    const auto down_on = play(rig, defaults, calm, 30, knocked, "Abrams knockdown");
    const Lying k_off = lying_measure(rig, skeleton, down, goals, kSpike);
    const Lying k_on = lying_measure(rig, skeleton, down_on, goals, kSpike);
    lying_report("abrams knockdown_large_loop", k_off, k_on);

    // 2. A 90 degree pelvis pitch back on the idle, the pelvis lowered so the
    //    back rests on the floor.
    Skeleton tipped = base;
    const int pelvis = find(skeleton, "pelvis");
    require(pelvis >= 0, "Abrams pelvis");
    std::vector<Quat> deltas(skeleton.size(), Quat{});
    const float axis[3] = {0.0f, 1.0f, 0.0f};
    deltas[std::size_t(pelvis)] = quat_axis_angle(axis, -90.0f * kDeg);
    tipped.bind_local[std::size_t(pelvis)].position[2] = 12.0f;
    std::vector<BoneTransform> pitched;
    require(solve_model(tipped, deltas, pitched) && apply_constraints(constraints, pitched),
            "Abrams pitched pose");
    require(cloth_goals(rig, pitched, goals), "pitched goals");
    const auto pitched_on = play(rig, defaults, calm, 90, [&](double) { return pitched; },
                                 "Abrams pitched");
    const Lying p_off = lying_measure(rig, skeleton, pitched, goals, kSpike);
    const Lying p_on = lying_measure(rig, skeleton, pitched_on, goals, kSpike);
    lying_report("abrams pelvis pitched 90 deg", p_off, p_on);
    // The floor the solver keeps: the root or the lowest body bone below it.
    auto floor_of = [&](const std::vector<BoneTransform>& pose) {
        float floor = 0.0f;
        for (std::size_t b = 0; b < skeleton.size(); ++b)
            if (rig.node_of[b] < 0 && rig.carry[b] < 0)
                floor = std::min(floor, pose[b].position[2]);
        return floor;
    };
    // Cloth off the FK sheet stands up off the body like a board; on, the
    // coat lies over the body and on the floor, nothing under the floor and
    // every link smooth.
    require(k_off.spikes > 50 && p_off.spikes > 50, "Cloth off: the coat stands up off the body");
    for (const auto& [tag, on, floor] :
         {std::make_tuple("knockdown", k_on, floor_of(down)),
          std::make_tuple("pitched", p_on, floor_of(pitched))}) {
        require(on.finite, std::string("Abrams lying (") + tag + "): finite");
        require(on.spikes == 0 && on.over < kSpike,
                std::string("Abrams lying (") + tag + "): no coat node stands up over the body");
        require(on.lowest >= floor + kClothFloorClearance - 1e-3f,
                std::string("Abrams lying (") + tag + "): the coat rests on the floor, never under it");
        require(on.stretch < 1.6f && on.squash > 0.1f,
                std::string("Abrams lying (") + tag + "): coat links stay smooth");
    }
    // Each sheet node turns with the body (about 90 degrees of pitch), so the
    // coat's skinned triangles lie down with it instead of standing upright.
    {
        const Quat body = quat_axis_angle(axis, -90.0f * kDeg);
        std::vector<float> off_body;
        for (const auto& node : rig.nodes) {
            if (!node.sheet)
                continue;
            const auto b = std::size_t(node.bone);
            const Quat d = quat_multiply(pitched_on[b].rotation, quat_conjugate(pitched[b].rotation));
            const Quat rel = quat_multiply(quat_conjugate(body), d);
            off_body.push_back(2.0f * std::acos(std::min(1.0f, std::abs(rel.w))) / kDeg);
        }
        std::sort(off_body.begin(), off_body.end());
        const float median = off_body[off_body.size() / 2];
        const float p90 = off_body[off_body.size() * 9 / 10];
        std::printf("  abrams pitched: sheet node turns differ from the body's 90 deg pitch by "
                    "%.1f deg (median), %.1f deg (90th percentile)\n",
                    double(median), double(p90));
        require(median < 30.0f && p90 < 50.0f, "Abrams lying: sheet nodes turn with the body");
    }
}

void test_installed() {
    const auto pak = pak_path();
    std::error_code ec;
    if (!std::filesystem::is_regular_file(pak, ec)) {
        std::printf("Deadlock pak01_dir.vpk not present; skipping installed cloth checks.\n");
        return;
    }
    std::string error;
    const auto library = dolly::vnmclip::ClipLibrary::open(pak, &error);
    require(library != nullptr, "open pak01: " + error);
    std::size_t preset_count = 0;
    const PresetEntry* presets = idle_presets(preset_count);
    require(preset_count == 56, "56 bundled characters");
    std::size_t with_cloth = 0, total_nodes = 0, total_pieces = 0;
    float worst_rest_move = 0.0f, worst_rest_turn = 0.0f, worst_sheet_move = 0.0f;
    float worst_sheet_turn = 0.0f;
    std::string tail_heroes;
    std::map<std::string, ClothRig> rigs;
    FeAudit audit;
    const ClothResourceReader reader = [&](const std::string& path, std::vector<std::uint8_t>& out) {
        return library->read(path, out);
    };
    for (std::size_t p = 0; p < preset_count; ++p) {
        const PresetEntry& entry = presets[p];
        const std::string slug = entry.slug;
        std::vector<std::uint8_t> bytes;
        require(library->read(std::string(entry.model) + "_c", bytes), "read " + slug);
        ModelResource model;
        require(load_model_resource(bytes.data(), bytes.size(), model, &error), slug + ": " + error);
        ConstraintList list = model.constraints;
        add_fallback_twists(model.skeleton, list);
        const ConstraintRig constraints = bind_constraints(list, model.skeleton);
        const auto classes = classify(model.skeleton);
        // The model's own cloth description: read once, never a parse error.
        ClothFeModel fe;
        require(load_cloth_fe(bytes.data(), bytes.size(), fe, &error, &reader),
                slug + ": FE description: " + error);
        // The idle the character stands in (FK + constraints): its rest pose.
        Skeleton idle;
        const Skeleton& base =
            apply_preset(model.skeleton, preset_bones(entry), entry.count, idle) ? idle : model.skeleton;
        std::vector<BoneTransform> animated;
        require(solve_model(base, {}, animated), slug + ": idle solve");
        require(apply_constraints(constraints, animated), slug + ": idle constraints");
        const ClothRig rig =
            build_cloth_rig(model.skeleton, classes, &constraints.constrained, &fe, &animated);
        require(rig.fits(model.skeleton), slug + ": rig fits");
        audit.add(fe, rig);
        require(rig.colliders.size() <= kMaxClothColliders && rig.links.size() <= kMaxClothLinks &&
                    rig.drives.size() <= kMaxClothDrives,
                slug + ": shapes, links and goals bounded");
        require(rig.nodes.size() <= kMaxClothNodes && rig.chain_first.size() <= kMaxClothChains,
                slug + ": bounded");
        // Never a core limb, hand, finger, face, twist or constraint slave.
        for (const auto& node : rig.nodes) {
            const auto b = std::size_t(node.bone);
            const std::string& name = model.skeleton.names[b];
            require(classes[b].role == Role::None, slug + ": role bone simulated: " + name);
            require(!constraints.constrained[b], slug + ": constraint slave simulated: " + name);
            std::string lower = name;
            for (char& ch : lower)
                ch = char(std::tolower(static_cast<unsigned char>(ch)));
            for (const char* bad : {"finger", "thumb", "twist", "iktarget", "weapon", "lid_", "brow"})
                require(lower.find(bad) == std::string::npos, slug + ": excluded bone simulated: " + name);
        }
        // Idle pose under a strong wind: finite, bounded, never stretched.
        ClothState state;
        ClothSettings settings;
        settings.wind = 1.5f;
        const ClothEnvironment env = cloth_environment(true, 30, 420, 1.4f);
        BoneTransform root{};
        std::vector<BoneTransform> out;
        float worst = 0.0f;
        for (int i = 0; i < 240; ++i) {
            root.position[0] = float(i) * 4.0f;  // running at 240 u/s
            out = animated;
            ClothStep s;
            s.dt = 1.0f / 60.0f;
            const bool ok = apply_cloth(rig, settings, env, s, root, out, state);
            require(ok || rig.empty(), slug + ": cloth applies");
            require(finite_pose(out), slug + ": finite");
            for (const auto& node : rig.nodes) {
                if (node.parent < 0 || node.sheet)
                    continue;
                const auto pb = std::size_t(rig.nodes[std::size_t(node.parent)].bone);
                const auto b = std::size_t(node.bone);
                worst = std::max(worst, std::abs(distance(out[b], out[pb]) -
                                                 distance(animated[b], animated[pb])));
            }
        }
        require(worst < 1e-2f, slug + ": chains never stretch");
        {
            // At rest (Idle, default settings, no wind) the drape keeps the
            // authored hang: gravity sags a little, never compounding down a
            // long chain (Abrams' 14-bone coat tail) or folding a coat.
            ClothState calm;
            const ClothEnvironment still = cloth_environment(false, 0, 0, 1);
            std::vector<BoneTransform> settled;
            std::vector<float> goals;
            require(cloth_goals(rig, animated, goals) || rig.empty(), slug + ": goals");
            for (int i = 0; i < 180; ++i) {
                settled = animated;
                ClothStep st;
                st.dt = 1.0f / 60.0f;
                apply_cloth(rig, ClothSettings{}, still, st, BoneTransform{}, settled, calm);
            }
            // The floor the solver keeps the drape over: the root (z 0)
            // or a lower body bone.
            float floor = 0.0f;
            for (std::size_t b = 0; b < animated.size(); ++b)
                if (rig.node_of.empty() || (rig.node_of[b] < 0 && rig.carry[b] < 0))
                    floor = std::min(floor, animated[b].position[2]);
            // Each sheet node's turn (shown against FK), to check the turns of
            // linked neighbours agree: the coat's triangles never fold.
            std::vector<Quat> turns(rig.nodes.size());
            // A chain the idle hangs into the floor (Seven's leg chain) lies
            // on it instead: that node and the chain above it are exempt.
            std::vector<char> grounded(rig.nodes.size(), 0);
            std::size_t on_floor = 0;
            for (std::size_t n = rig.nodes.size(); n-- > 0;) {
                const float lift =
                    floor + std::clamp(rig.nodes[n].radius, kClothFloorClearance, 2.0f) + 0.25f;
                if (!rig.nodes[n].sheet && goals[n * 3 + 2] < lift)
                    grounded[n] = 1;
                if (grounded[n] && rig.nodes[n].parent >= 0)
                    grounded[std::size_t(rig.nodes[n].parent)] = 1;
                on_floor += grounded[n] ? 1 : 0;
            }
            float rest_move = 0.0f, rest_turn = 0.0f, sheet_move = 0.0f, sheet_turn = 0.0f;
            for (std::size_t n = 0; n < rig.nodes.size(); ++n) {
                const ClothNode& node = rig.nodes[n];
                const auto b = std::size_t(node.bone);
                // A hem the goal puts under the floor rests on it.
                const float lift = floor + std::clamp(node.radius, kClothFloorClearance, 2.0f);
                const BoneTransform goal =
                    at(goals[n * 3], goals[n * 3 + 1], std::max(goals[n * 3 + 2], lift));
                const float move = distance(settled[b], goal);
                const Quat d = quat_multiply(settled[b].rotation, quat_conjugate(animated[b].rotation));
                turns[n] = d;
                const float turn = 2.0f * std::acos(std::min(1.0f, std::abs(d.w))) * 57.29578f;
                if (node.sheet) {
                    sheet_move = std::max(sheet_move, move);
                } else if (!grounded[n]) {
                    rest_move = std::max(rest_move, move);
                    rest_turn = std::max(rest_turn, turn);
                }
            }
            for (const ClothLink& link : rig.links) {
                if (!rig.nodes[link.a].sheet || !rig.nodes[link.b].sheet)
                    continue;
                const Quat d = quat_multiply(quat_conjugate(turns[link.a]), turns[link.b]);
                const float apart = 2.0f * std::acos(std::min(1.0f, std::abs(d.w))) * 57.29578f;
                sheet_turn = std::max(sheet_turn, apart);
            }
            if (rest_move >= 4.0f || rest_turn >= 35.0f || sheet_move >= 3.0f || sheet_turn >= 30.0f)
                std::printf("  %s at rest: chains move %.2f u turn %.1f deg, sheet moves %.2f u, "
                            "neighbours turn %.1f deg apart\n",
                            entry.slug, double(rest_move), double(rest_turn), double(sheet_move),
                            double(sheet_turn));
            worst_sheet_turn = std::max(worst_sheet_turn, sheet_turn);
            worst_rest_move = std::max(worst_rest_move, rest_move);
            worst_rest_turn = std::max(worst_rest_turn, rest_turn);
            worst_sheet_move = std::max(worst_sheet_move, sheet_move);
        }
        if (slug == "abrams") {
            // A travelling clip (item_run_n, In place off): the coat's sheet
            // roots, which no clip drives, travel with the body through FK
            // and the constraints; In place keeps them where they hang.
            namespace vc = dolly::vnmclip;
            const std::string run = "models/heroes_wip/abrams/clips/item_run_n.vnmclip_c";
            const auto clip = vc::load_clip(*library, run, &error);
            require(clip != nullptr, "decode item_run_n: " + error);
            vc::ClipBinding binding;
            require(vc::make_binding(*clip, model.skeleton, binding), "bind item_run_n");
            auto posed = [&](double t, bool in_place) {
                Skeleton frame = model.skeleton;
                require(vc::sample_clip(*clip, binding, model.skeleton, t, true, in_place,
                                        frame.bind_local.data(), frame.size()),
                        "sample item_run_n");
                std::vector<BoneTransform> out;
                require(solve_model(frame, {}, out) && apply_constraints(constraints, out),
                        "solve item_run_n");
                return out;
            };
            const auto start = posed(0.0, false), ran = posed(0.5, false);
            const auto still = posed(0.5, true);
            const float tx = ran[0].position[0] - start[0].position[0];
            const float ty = ran[0].position[1] - start[0].position[1];
            require(std::hypot(tx, ty) > 60.0f, "Abrams' run travels");
            float lag = 0.0f, drift = 0.0f;
            std::size_t undriven = 0;
            for (std::size_t b = 0; b < model.skeleton.size(); ++b) {
                if (model.skeleton.names[b].rfind("$cloth", 0) != 0)
                    continue;
                ++undriven;
                lag = std::max(lag, std::hypot(ran[b].position[0] - start[b].position[0] - tx,
                                               ran[b].position[1] - start[b].position[1] - ty));
                drift = std::max(drift, std::hypot(still[b].position[0] - start[b].position[0],
                                                   still[b].position[1] - start[b].position[1]));
            }
            require(undriven > 100, "Abrams has coat sheet bones");
            std::printf("  abrams run: travel %.1f u, coat sheet lag %.2f u, in place drift %.2f u\n",
                        double(std::hypot(tx, ty)), double(lag), double(drift));
            require(lag < 20.0f, "Abrams' coat travels with a run (In place off)");
            require(drift < 20.0f, "Abrams' coat stays put on an In place run");

            // The stride where the left thigh swings through the coat's front
            // panels: the in-place frame whose plain FK pose (Cloth off) puts
            // the coat deepest into the left thigh.
            std::vector<float> goals;
            int stride = 0;
            float worst_off = -1.0f;
            const int frames = int(std::floor(double(clip->duration) * 60.0));
            for (int k = 0; k <= frames; ++k) {
                const auto pose = posed(double(k) / 60.0, true);
                require(cloth_goals(rig, pose, goals), "Abrams run goals");
                float deepest = 0.0f;
                for (std::size_t c = 0; c < rig.colliders.size(); ++c) {
                    const std::string& bone = model.skeleton.names[std::size_t(rig.colliders[c].bone[0])];
                    if (bone != "leg_upper_L")
                        continue;
                    for (std::size_t n = 0; n < rig.nodes.size(); ++n)
                        if (rig.nodes[n].sheet)
                            deepest = std::max(deepest, cloth_depth(rig, pose, n, c));
                }
                if (deepest > worst_off) {
                    worst_off = deepest;
                    stride = k;
                }
            }
            const auto stride_pose = posed(double(stride) / 60.0, true);
            require(cloth_goals(rig, stride_pose, goals), "Abrams stride goals");
            test_abrams_lying(*library, model.skeleton, base, constraints, rig);
            const ClothSettings defaults;
            const ClothEnvironment calm = cloth_environment(false, 0, 0, 1);
            const auto ran_on = play(rig, defaults, calm, stride,
                                     [&](double t) { return posed(t, true); }, "Abrams run");
            const Clearance run_off = clearance(rig, model.skeleton, stride_pose, goals);
            const Clearance run_on = clearance(rig, model.skeleton, ran_on, goals);
            std::printf("  abrams item_run_n stride at %.3f s:\n", double(stride) / 60.0);
            report("abrams stride", run_off, run_on);
            require(run_off.deepest > 3.0f && run_off.inside >= 10,
                    "Cloth off: the stride drives the left thigh through the coat");
            require(run_on.deepest < 0.5f && run_on.inside == 0,
                    "Cloth v2: the coat clears both legs mid-stride");
            // The kicked-back calf passes through a back-hem quad (about 9 u
            // across, the calf about 13 u thick), so the quad's links wrap
            // the calf: two to three times their length (one back-hem node
            // carried over the calf), never a tear.
            require(run_on.stretch < 2.75f && run_on.squash > 0.6f,
                    "Cloth v2: coat links stay near their range (no tearing)");

            // Crouched: Pin feet with the pelvis 16 u down, on the idle.
            const RigMap map = build_rig_map(model.skeleton, classes);
            const IkRig ik_rig = build_ik_rig(model.skeleton, map);
            IkReport ik_report;
            require(limb_report(base, {}, ik_rig, {}, 0.0f, ik_report) && (ik_report.mapped & 0xC) == 0xC,
                    "Abrams legs map for IK");
            LimbIk crouch;
            for (Limb leg : {Limb::LegL, Limb::LegR}) {
                const std::size_t i = std::size_t(leg);
                crouch.limbs[i].enabled = true;
                std::memcpy(crouch.limbs[i].target, ik_report.fk_end[i], sizeof(float) * 3);
                crouch.limbs[i].roll = quantize_ik_roll(ik_report.natural_roll[i]);
            }
            crouch.pelvis_z = -16.0f;
            std::vector<Quat> deltas;
            Skeleton lifted;
            require(apply_limb_ik(base, {}, ik_rig, crouch, deltas, lifted), "Abrams crouch solves");
            std::vector<BoneTransform> crouched;
            require(solve_model(lifted, deltas, crouched) && apply_constraints(constraints, crouched),
                    "Abrams crouch pose");
            require(cloth_goals(rig, crouched, goals), "Abrams crouch goals");
            const auto crouched_on = play(rig, defaults, calm, 120,
                                          [&](double) { return crouched; }, "Abrams crouch");
            const Clearance crouch_off = clearance(rig, model.skeleton, crouched, goals);
            const Clearance crouch_on = clearance(rig, model.skeleton, crouched_on, goals);
            report("abrams crouch (Pin feet, pelvis -16 u)", crouch_off, crouch_on);
            require(crouch_off.inside >= 5, "Cloth off: the crouched thighs cut through the coat");
            require(crouch_on.deepest < 0.5f && crouch_on.inside == 0,
                    "Cloth v2: the coat drapes over the crouched thighs");
            // The coat folds onto the lap (links shorten, never cross) and
            // wraps the raised knees.
            require(crouch_on.stretch < 2.25f && crouch_on.squash > 0.25f,
                    "Cloth v2: crouched coat links stay near their range");

            // A lunge in a 900 u/s gale: intact, finite, links bounded.
            const std::string lunge = "models/heroes_wip/abrams/clips/melee_quick_1.vnmclip_c";
            if (const auto melee = vc::load_clip(*library, lunge, &error)) {
                vc::ClipBinding melee_binding;
                require(vc::make_binding(*melee, model.skeleton, melee_binding), "bind melee_quick_1");
                auto swing = [&](double t) {
                    Skeleton frame = model.skeleton;
                    require(vc::sample_clip(*melee, melee_binding, model.skeleton, t, true, true,
                                            frame.bind_local.data(), frame.size()),
                            "sample melee_quick_1");
                    std::vector<BoneTransform> out;
                    require(solve_model(frame, {}, out) && apply_constraints(constraints, out),
                            "solve melee_quick_1");
                    return out;
                };
                ClothSettings gale;
                gale.wind = 2.0f;
                const int lunge_frames = int(std::floor(double(melee->duration) * 60.0));
                const auto blown = play(rig, gale, cloth_environment(true, 0, 900, 2.5f),
                                        lunge_frames, swing, "Abrams lunge");
                require(cloth_goals(rig, swing(double(lunge_frames) / 60.0), goals), "lunge goals");
                const Clearance gust = clearance(rig, model.skeleton, blown, goals);
                std::printf("  abrams melee_quick_1 in a 900 u/s gale: links %.2f..%.2f of range\n",
                            double(gust.squash), double(gust.stretch));
                // Every parentless $cloth coat bone (including lone top-seam nodes)
                // belongs to the cloth rig and tracks the bent lunge pelvis instead
                // of staying stranded at bind height behind the waist.
                std::size_t stranded = 0;
                const auto lunge_pose = swing(0.25);
                for (std::size_t b = 0; b < model.skeleton.size(); ++b) {
                    if (model.skeleton.names[b].rfind("$cloth", 0) != 0 ||
                        model.skeleton.parents[b] >= 0)
                        continue;
                    if (rig.node_of[b] < 0)
                        ++stranded;
                }
                require(stranded == 0, "no Abrams coat sheet bone stranded outside rig");
                const auto lunge_on = play(rig, defaults, calm, 15, swing, "Abrams lunge calm");
                for (const char* seam : {"$cloth_m0p140", "$cloth_m0p141", "$cloth_m0p61"}) {
                    const int sb = find(model.skeleton, seam);
                    require(sb >= 0 && rig.node_of[std::size_t(sb)] >= 0,
                            std::string("Abrams back seam in rig: ") + seam);
                    // Pelvis drops ~15 u in the lunge; the seam nodes drop with it.
                    require(lunge_on[std::size_t(sb)].position[2] <
                                lunge_pose[std::size_t(sb)].position[2] - 8.0f,
                            std::string("Abrams back seam follows lunge: ") + seam);
                }
                // The lunging knee wraps a front quad the same way the
                // running calf does; the gale adds no tear on top.
                require(gust.stretch < 2.25f && gust.squash > 0.4f, "a gale never tears the coat");
            } else {
                std::printf("  melee_quick_1 not in this build (%s); lunge skipped\n", error.c_str());
            }
        }
        if (!rig.empty())
            ++with_cloth;
        total_nodes += rig.nodes.size();
        total_pieces += rig.pieces();
        std::printf("  %-24s bones %4zu  nodes %3zu (sheet %3u)  coat %2u hair %2u chain %2u  "
                    "dropped %u  stretch %.1e\n",
                    entry.slug, model.skeleton.size(), rig.nodes.size(), rig.sheet_nodes,
                    rig.trees[0], rig.trees[1], rig.trees[2], rig.dropped, double(worst));
        rigs.emplace(slug, rig);
        if (rig.trees[std::size_t(ClothKind::Tail)])
            tail_heroes += (tail_heroes.empty() ? "" : " ") + slug;
        if (slug == "abrams" || slug == "haze") {
            auto has = [&](const char* name) {
                for (std::size_t b = 0; b < model.skeleton.size(); ++b)
                    if (model.skeleton.names[b] == name)
                        return rig.node_of[b] >= 0;
                return false;
            };
            if (slug == "abrams") {
                for (const char* name : {"chain_0", "chain_3", "chain_7", "chain_end", "tail_0",
                                         "tail_13", "tie_0"})
                    require(has(name), std::string("Abrams simulates ") + name);
                for (const char* name : {"coat_main", "hand_L", "cuff_attach", "book_0", "pelvis"})
                    require(!has(name), std::string("Abrams keeps ") + name + " on FK");
                require(rig.sheet_nodes >= 150, "Abrams' coat sheet is simulated");
                require(rig.trees[std::size_t(ClothKind::Coat)] >= 1 &&
                            rig.trees[std::size_t(ClothKind::Tail)] == 1 &&
                            rig.trees[std::size_t(ClothKind::Chain)] >= 2,
                        "Abrams: coat, his tail and chains");
            } else {
                for (const char* name : {"forearm_tie_0_L", "forearm_tie_1_L", "forearm_tie_0_R",
                                         "forearm_tie_1_R"})
                    require(has(name), std::string("Haze simulates ") + name);
                for (const char* name : {"hand_L", "arm_lower_R", "hose_top_L_mid", "head"})
                    require(!has(name), std::string("Haze keeps ") + name + " on FK");
                require(rig.trees[std::size_t(ClothKind::Chain)] >= 2, "Haze: two forearm ties");
            }
        }
    }
    require(with_cloth >= 40, "most characters carry secondary chains");
    require(worst_rest_move < 4.0f && worst_rest_turn < 35.0f && worst_sheet_move < 3.0f,
            "every drape keeps its authored hang at rest");
    std::printf("at rest: chains move <= %.2f u and turn <= %.1f deg, sheets move <= %.2f u "
                "and turn <= %.1f deg\n",
                double(worst_rest_move), double(worst_rest_turn), double(worst_sheet_move),
                double(worst_sheet_turn));
    require(rigs.count("abrams") && rigs.count("haze"), "Abrams and Haze checked");
    require(worst_sheet_turn < 35.0f, "linked sheet nodes turn together at rest (no fold)");
    // Anatomical tails, apart from the coats' tails.
    std::printf("anatomical tails (Tail physics): %s\n", tail_heroes.c_str());
    for (const char* slug : {"abrams", "ivy", "vyper", "infernus", "calico", "apollo", "silver",
                             "silver_wolf", "rem"})
        require(rigs.count(slug) && rigs.at(slug).trees[std::size_t(ClothKind::Tail)] >= 1,
                std::string("a Tail piece: ") + slug);
    for (const char* slug : {"solomon", "sinclair", "hidden_king", "wraith", "nurse_harrow", "haze"})
        require(rigs.count(slug) && rigs.at(slug).trees[std::size_t(ClothKind::Tail)] == 0,
                std::string("a coat's tail is no Tail: ") + slug);
    std::printf("installed: %zu characters, %zu with secondary motion, %zu nodes, %zu pieces\n",
                preset_count, with_cloth, total_nodes, total_pieces);
    audit.print(preset_count);
    require(audit.parsed == preset_count, "every character's FE description parses");
    require(audit.with_fe >= 40 && audit.with_shapes >= 35 && audit.with_rods >= 40,
            "most characters author FE shapes and rods");
}

void test_audit_regressions() {
    // 1. Non-sheet FE driver (e.g. Rem's tail_0 / Wraith's coat_0) must remain
    //    a valid hard ClothDrive parent for $cloth sheet nodes, and soft-only
    //    sheet drives must promote their first term to hard (no bind-pose pin).
    {
        Skeleton skel;
        auto push_bone = [&](const char* name, std::int16_t parent, float x, float y, float z) {
            skel.names.emplace_back(name);
            skel.parents.push_back(parent);
            BoneTransform tr{};
            tr.position[0] = x;
            tr.position[1] = y;
            tr.position[2] = z;
            skel.bind_local.push_back(tr);
            return int(skel.names.size() - 1);
        };
        const int pelvis = push_bone("pelvis", -1, 0, 0, 20);
        push_bone("spine_0", std::int16_t(pelvis), 0, 0, 8);
        const int tail0 = push_bone("tail_0", std::int16_t(pelvis), -4, 0, 0);
        push_bone("tail_1", std::int16_t(tail0), -4, 0, -2);
        const int cloth_hard = push_bone("$cloth_m0p20", -1, -6, 0, 20);
        const int cloth_soft = push_bone("$cloth_m0p21", -1, -6, 2, 20);
        const int cloth_static = push_bone("$cloth_m0p22", -1, -6, -2, 16);
        const int cloth_m1 = push_bone("$cloth_m1p0", -1, -6, 0, 17);

        ClothFeModel fe;
        fe.controls = {"pelvis", "spine_0", "tail_0", "$cloth_m0p22",
                       "$cloth_m0p20", "$cloth_m0p21", "$cloth_m1p0"};
        fe.static_nodes = 4;  // pelvis, spine_0, tail_0, $cloth_m0p22 are FE-static
        fe.masks.assign(fe.controls.size(), 0xFFFFu);
        fe.radii.assign(fe.controls.size(), 1.0f);
        // Hard drive from tail_0 (2) -> $cloth_m0p20 (4), plus soft from spine_0 (1).
        fe.offsets.push_back({2, 4, -1.0f});
        fe.offsets.push_back({1, 4, 0.5f});
        // Soft-only drive from spine_0 (1) -> $cloth_m0p21 (5) (simulating missing hard parent).
        fe.offsets.push_back({1, 5, 0.7f});
        // Hard drive from pelvis (0) -> static seam $cloth_m0p22 (3).
        fe.offsets.push_back({0, 3, -1.0f});

        const auto classes = classify(skel);
        const ClothRig rig = build_cloth_rig(skel, classes, nullptr, &fe);
        const int n_hard = rig.node_of[std::size_t(cloth_hard)];
        const int n_soft = rig.node_of[std::size_t(cloth_soft)];
        const int n_static = rig.node_of[std::size_t(cloth_static)];
        const int n_m1 = rig.node_of[std::size_t(cloth_m1)];
        require(n_hard >= 0 && n_soft >= 0 && n_static >= 0 && n_m1 >= 0,
                "audit: all sheet nodes detected");
        // tail_0 hard drive survived and is first term.
        const ClothNode& nh = rig.nodes[std::size_t(n_hard)];
        require(nh.drive_count == 2 && rig.drives[nh.drive_first].bone == tail0 &&
                    rig.drives[nh.drive_first].alpha < 0.0f,
                "audit: non-sheet tail_0 hard FE drive preserved");
        // Soft-only sheet node promoted its first term to hard (-1.0f) so goals move 100%.
        const ClothNode& ns = rig.nodes[std::size_t(n_soft)];
        require(ns.drive_count == 1 && rig.drives[ns.drive_first].alpha < 0.0f,
                "audit: soft-only sheet node promotes first drive to hard");
        // Static FE $cloth seam stays Pinned with mask 0 and radius 0.
        const ClothNode& nst = rig.nodes[std::size_t(n_static)];
        require(nst.mode == ClothMode::Pinned && nst.mask == 0 && nst.radius == 0.0f,
                "audit: static FE sheet seam stays Pinned and non-colliding");
        // Multi-mesh isolation: $cloth_m1p0 sits directly below $cloth_m0p20 yet must not parent to m0.
        require(rig.nodes[std::size_t(n_m1)].parent < 0,
                "audit: $cloth_m1 never virtually parents across meshes to $cloth_m0");
        // Verify goals follow a large pelvis+tail translation with zero standing bind-pose lag.
        std::vector<BoneTransform> moved;
        require(solve_model(skel, {}, moved), "audit: bind model");
        for (std::size_t b = 0; b < moved.size(); ++b) {
            if (rig.node_of[b] < 0 || !rig.nodes[std::size_t(rig.node_of[b])].sheet)
                moved[b].position[2] -= 10.0f;
        }
        std::vector<float> goals;
        require(cloth_goals(rig, moved, goals), "audit: cloth_goals");
        require(std::abs(goals[std::size_t(n_hard) * 3 + 2] - 10.0f) < 1e-3f,
                "audit: hard-driven back cloth moves 100% with tail_0 (no stuck pin)");
        require(std::abs(goals[std::size_t(n_soft) * 3 + 2] - 10.0f) < 1e-3f,
                "audit: promoted soft-only sheet moves 100% with spine (no bind-pose lag)");
    }

    // 2. Roster chain keywords & un-indexed root promotion (front_tassel_L -> front_tassel_end_L).
    {
        Skeleton skel;
        auto push_bone = [&](const char* name, std::int16_t parent, float z) {
            skel.names.emplace_back(name);
            skel.parents.push_back(parent);
            BoneTransform tr{};
            tr.position[2] = z;
            skel.bind_local.push_back(tr);
            return int(skel.names.size() - 1);
        };
        const int pelvis = push_bone("pelvis", -1, 40);
        const int t_root = push_bone("front_tassel_L", std::int16_t(pelvis), -2);
        const int t_end = push_bone("front_tassel_end_L", std::int16_t(t_root), -4);
        const int flap0 = push_bone("shoulderFlapA_0_L", std::int16_t(pelvis), 4);
        const int flap1 = push_bone("shoulderFlapA_1_L", std::int16_t(flap0), -3);
        const int cloth0 = push_bone("waist_cloth_0", std::int16_t(pelvis), -3);
        const int cloth1 = push_bone("waist_cloth_1", std::int16_t(cloth0), -3);
        const int sash0 = push_bone("sash_a_0", std::int16_t(pelvis), -3);
        const int sash1 = push_bone("sash_a_1", std::int16_t(sash0), -3);
        const auto classes = classify(skel);
        const ClothRig rig = build_cloth_rig(skel, classes);
        require(rig.node_of[std::size_t(t_root)] >= 0 && rig.node_of[std::size_t(t_end)] >= 0,
                "audit: un-indexed front_tassel_L promoted as chain root");
        require(rig.node_of[std::size_t(flap0)] >= 0 && rig.node_of[std::size_t(flap1)] >= 0,
                "audit: camelCase shoulderFlapA chain detected");
        require(rig.node_of[std::size_t(cloth0)] >= 0 && rig.node_of[std::size_t(cloth1)] >= 0,
                "audit: waist_cloth chain detected");
        require(rig.node_of[std::size_t(sash0)] >= 0 && rig.node_of[std::size_t(sash1)] >= 0,
                "audit: sash chain detected");
    }
}

}  // namespace

int main() {
    try {
        test_names();
        test_tails_and_calm();
        test_detection();
        test_kernels();
        test_stability();
        test_gravity_and_wind();
        test_freeze_and_snap();
        test_shot_determinism();
        test_overrides_and_bad_input();
        test_wire();
        test_audit_regressions();
        test_installed();
    } catch (const std::exception& e) {
        std::cerr << "rig_cloth_tests FAILED: " << e.what() << "\n";
        return 1;
    }
    std::printf("rig_cloth_tests passed (%d checks)\n", gChecks);
    return 0;
}
