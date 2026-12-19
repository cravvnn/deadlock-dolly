// Browse clips popup, engine-free half: the one-word status badges and the
// faceted filter counts, the stick-figure bone filter, orbit and projection
// math on synthetic skeletons, then, when Deadlock is installed, the real
// Abrams catalog (own and All heroes & shared), his skeleton's silhouette and
// his own and Haze's clips sampled through the clip worker and projected.
#include "dolly_clip_browse.hpp"
#include "dolly_clip_service.hpp"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>

namespace cb = dolly::clip_browse;
namespace cs = dolly::clip_service;
namespace rig = dolly::rig;
namespace sr = dolly::scene_sandbox_runtime;
namespace vc = dolly::vnmclip;

namespace {

void require(bool value, const std::string& message) {
    if (!value)
        throw std::runtime_error(message);
}

sr::ClipRow row(const char* name, int category, std::uint32_t frames, bool own,
                bool additive_only, std::uint32_t id) {
    sr::ClipRow r;
    r.id = id;
    r.category = std::uint8_t(category);
    r.frames = frames;
    r.duration = frames > 1 ? float(frames - 1) / 30.0f : 0.0f;
    r.own = own;
    r.additive = additive_only;
    r.additive_only = additive_only;
    r.name = name;
    r.owner = own ? "" : "Haze";
    r.haystack = name;
    for (char& c : r.haystack)
        c = char(std::tolower(static_cast<unsigned char>(c)));
    r.haystack += own ? "" : " haze";
    return r;
}

void badges() {
    require(cb::classify(row("Idle", 0, 100, true, false, 1)) == cb::Badge::Ok, "own clip is OK");
    require(cb::classify(row("Run", 1, 22, false, false, 2)) == cb::Badge::Retarget,
            "another hero's clip retargets");
    require(cb::classify(row("Aim", 2, 30, true, true, 3)) == cb::Badge::Additive,
            "an additive-only clip");
    require(cb::classify(row("Aim", 2, 30, false, true, 4)) == cb::Badge::Additive,
            "additive outranks retarget");
    require(cb::classify(row("Pose", 6, 1, true, false, 5)) == cb::Badge::Static,
            "a one-frame clip is a static pose");
    require(cb::classify(row("Pose", 6, 0, false, true, 6)) == cb::Badge::Static,
            "static outranks every other badge");
    // An additive clip that plays its +non_additive sibling stays OK.
    auto folded = row("Reload", 2, 48, true, false, 7);
    folded.additive = true;
    require(cb::classify(folded) == cb::Badge::Ok, "a folded additive clip is OK");
    // The prototype's words (Browse clips badges and the Studio Status dropdown).
    require(std::string(cb::badge_label(cb::Badge::Ok)) == "OK" &&
                std::string(cb::badge_label(cb::Badge::Retarget)) == "Retarget" &&
                std::string(cb::badge_label(cb::Badge::Additive)) == "Additive" &&
                std::string(cb::badge_label(cb::Badge::Static)) == "Static" &&
                std::string(cb::badge_label(cb::Badge::Count)).empty(),
            "one word per badge");
}

void filters() {
    std::vector<sr::ClipRow> rows{
        row("Idle Stand", 0, 100, true, false, 1),      // OK, Idle
        row("Run N", 1, 22, true, false, 2),             // OK, Move
        row("Melee Light A", 4, 25, true, false, 3),     // OK, Melee
        row("Aim Matrix", 2, 30, true, true, 4),         // ADDITIVE, Combat
        row("Melee Light A", 4, 27, false, false, 5),    // RETARGET, Melee
        row("Run N", 1, 21, false, false, 6),            // RETARGET, Move
        row("Hideout Pose", 5, 1, true, false, 7),       // STATIC, Hideout / UI
    };
    const std::set<std::uint32_t> favorites{3, 5, 7};
    cb::Filtered out;
    cb::Query q;
    cb::filter(rows, favorites, q, out);
    require(out.visible.size() == rows.size() && out.total == 7, "no filter lists every clip");
    require(out.badge_counts[0] == 7 && out.badge_counts[1] == 3 && out.badge_counts[2] == 2 &&
                out.badge_counts[3] == 1 && out.badge_counts[4] == 1,
            "status counts");
    require(out.category_counts[0] == 7 && out.category_counts[1] == 1 &&
                out.category_counts[2] == 2 && out.category_counts[3] == 1 &&
                out.category_counts[5] == 2 && out.category_counts[6] == 1,
            "category counts");
    require(out.favorites == 3, "favorite count");
    // Multi-word search, any order, any case.
    q.search = "  LIGHT   melee ";
    cb::filter(rows, favorites, q, out);
    require(out.visible.size() == 2 && out.visible[0] == 2 && out.visible[1] == 4,
            "multi-word search");
    require(out.badge_counts[0] == 2 && out.badge_counts[1] == 1 && out.badge_counts[2] == 1,
            "status counts follow the search");
    // A status facet: the category counts follow it, its own counts do not.
    q.search = "";
    q.badge = 1 + int(cb::Badge::Retarget);
    cb::filter(rows, favorites, q, out);
    require(out.visible.size() == 2 && out.category_counts[0] == 2 &&
                out.category_counts[2] == 1 && out.category_counts[5] == 1,
            "category counts under a status");
    require(out.badge_counts[0] == 7 && out.badge_counts[1] == 3,
            "status counts ignore the status itself");
    // A category facet narrows the status counts.
    q.badge = 0;
    q.category = 5;  // Melee
    cb::filter(rows, favorites, q, out);
    require(out.visible.size() == 2 && out.badge_counts[0] == 2 && out.badge_counts[1] == 1 &&
                out.badge_counts[2] == 1 && out.category_counts[0] == 7,
            "status counts under a category");
    // Favorites only.
    q.category = 0;
    q.favorites = true;
    cb::filter(rows, favorites, q, out);
    require(out.visible.size() == 3 && out.badge_counts[0] == 3 && out.badge_counts[4] == 1 &&
                out.category_counts[0] == 3 && out.favorites == 3,
            "favorites only");
    // Out of range facets clamp instead of indexing past the counts.
    q = cb::Query{};
    q.category = 99;
    q.badge = -4;
    cb::filter(rows, favorites, q, out);
    require(out.visible.size() == 0 || out.visible.size() <= rows.size(), "clamped facets");
    const auto words = cb::search_words("Melee\tLIGHT a");
    require(words.size() == 3 && words[0] == "melee" && words[1] == "light" && words[2] == "a",
            "search words");
}

// A Deadlock-like skeleton: the core chain plus face, cloth, twist, finger,
// weapon and IK helper bones a clean silhouette must leave out.
struct Synthetic {
    std::vector<std::string> names;
    std::vector<std::int16_t> parents;
    std::vector<rig::BoneClass> classes;
    std::vector<float> positions;  // model space
    int add(const char* name, int parent, float x, float y, float z) {
        names.emplace_back(name);
        parents.push_back(std::int16_t(parent));
        positions.insert(positions.end(), {x, y, z});
        return int(names.size()) - 1;
    }
    void classify() {
        rig::Skeleton s;
        s.names = names;
        s.parents = parents;
        s.bind_local.resize(names.size());
        classes = rig::classify(s);
    }
};

Synthetic humanoid() {
    Synthetic s;
    const int root = s.add("root_motion", -1, 0, 0, 0);
    const int pelvis = s.add("pelvis", root, 0, 0, 40);
    const int spine0 = s.add("spine_0", pelvis, 0, 0, 46);
    const int spine1 = s.add("spine_1", spine0, 0, 0, 52);
    const int spine2 = s.add("spine_2", spine1, 0, 0, 57);
    const int neck = s.add("neck_0", spine2, 0, 0, 66);
    const int head = s.add("head", neck, 0, 0, 72);
    s.add("face_jaw", head, 3, 0, 70);
    s.add("face_eye_L", head, 4, 1.5f, 74);
    s.add("face_eye_R", head, 4, -1.5f, 74);
    s.add("cloth_cape_0", spine2, -4, 0, 60);
    for (int side = 0; side < 2; ++side) {
        const float y = side ? -1.0f : 1.0f;
        const char* L = side ? "R" : "L";
        auto n = [&](const char* base) { return std::string(base) + L; };
        const int clav = s.add(n("clavicle_").c_str(), spine2, 0, 4 * y, 63);
        const int upper = s.add(n("arm_upper_").c_str(), clav, 0, 9 * y, 63);
        s.add((n("arm_upper_") + "_TWIST").c_str(), upper, 0, 11 * y, 57);
        const int lower = s.add(n("arm_lower_").c_str(), upper, 1, 13 * y, 50);
        const int hand = s.add(n("hand_").c_str(), lower, 3, 16 * y, 38);
        s.add(n("finger_index_0_").c_str(), hand, 5, 16 * y, 36);
        s.add(n("weapon_ik_").c_str(), hand, 6, 16 * y, 37);
        const int thigh = s.add(n("leg_upper_").c_str(), pelvis, 0, 5 * y, 39);
        const int shin = s.add(n("leg_lower_").c_str(), thigh, 1, 6 * y, 21);
        const int ankle = s.add(n("ankle_").c_str(), shin, 0, 6 * y, 4);
        s.add(n("ball_").c_str(), ankle, 4, 6 * y, 0.5f);
    }
    s.classify();
    return s;
}

void stick_rig() {
    auto s = humanoid();
    const auto rig_ = cb::build_stick_rig(s.parents, s.classes);
    require(!rig_.empty() && rig_.skeleton_size == s.names.size(), "a stick rig");
    std::size_t lefts = 0, rights = 0, centres = 0;
    for (std::size_t k = 0; k < rig_.bones.size(); ++k) {
        const std::string& name = s.names[std::size_t(rig_.bones[k])];
        require(name.rfind("face_", 0) != 0 && name.rfind("cloth_", 0) != 0 &&
                    name.find("TWIST") == std::string::npos &&
                    name.rfind("finger_", 0) != 0 && name.find("_ik_") == std::string::npos &&
                    name != "root_motion",
                "the silhouette drops " + name);
        require(rig_.parent[k] < int(k), "kept parents precede their children");
        lefts += rig_.side[k] == rig::Side::Left;
        rights += rig_.side[k] == rig::Side::Right;
        centres += rig_.side[k] == rig::Side::Center;
    }
    // pelvis, 3 spine, neck, head + 2 x (clavicle, upper, lower, hand, thigh,
    // shin, ankle, ball).
    require(rig_.bones.size() == 22 && lefts == 8 && rights == 8 && centres == 6,
            "22 silhouette bones, 8 per side");
    require(rig_.root >= 0 && s.names[std::size_t(rig_.bones[std::size_t(rig_.root)])] == "pelvis",
            "pelvis is the root");
    require(rig_.head >= 0 && s.names[std::size_t(rig_.bones[std::size_t(rig_.head)])] == "head",
            "head");
    // The pelvis has no kept ancestor (root_motion is dropped); a thigh hangs
    // off the pelvis; a clavicle off the top spine bone.
    for (std::size_t k = 0; k < rig_.bones.size(); ++k) {
        const std::string& name = s.names[std::size_t(rig_.bones[k])];
        const int p = rig_.parent[k];
        const std::string parent = p < 0 ? "" : s.names[std::size_t(rig_.bones[std::size_t(p)])];
        if (name == "pelvis")
            require(p < 0, "pelvis has no stick parent");
        if (name == "leg_upper_L")
            require(parent == "pelvis", "thigh connects to the pelvis");
        if (name == "clavicle_R")
            require(parent == "spine_2", "clavicle connects to the spine");
        if (name == "ball_R")
            require(parent == "ankle_R", "toe connects to the ankle");
    }
    // A creature (no humanoid chain) keeps its non-helper bones.
    Synthetic creature;
    const int a = creature.add("body", -1, 0, 0, 20);
    const int b = creature.add("tail_0", a, -10, 0, 20);
    creature.add("tail_1", b, -20, 0, 18);
    creature.add("jaw", a, 10, 0, 22);
    creature.classify();
    const auto beast = cb::build_stick_rig(creature.parents, creature.classes);
    require(beast.bones.size() >= 3 && beast.root == 0, "a creature keeps its bones");
    // Mismatched or empty input never reads out of range.
    require(cb::build_stick_rig({}, {}).empty(), "empty skeleton");
    std::vector<std::int16_t> loop{1, 0};
    std::vector<rig::BoneClass> two(2);
    two[0].role = two[1].role = rig::Role::Spine;
    const auto odd = cb::build_stick_rig(loop, two);
    require(odd.bones.size() <= 2, "a malformed parent list stays bounded");

    // Bounds of the bind pose.
    const auto bounds = cb::stick_bounds(rig_, s.positions);
    require(bounds.valid && bounds.max[2] >= 72.0f - 1e-3f && bounds.min[2] <= 0.5f + 1e-3f &&
                bounds.radius() > 30.0f && bounds.radius() < 60.0f,
            "silhouette bounds");
    std::vector<float> broken = s.positions;
    for (float& v : broken)
        v = std::nanf("");
    require(!cb::stick_bounds(rig_, broken).valid, "non-finite poses have no bounds");
}

void projection() {
    auto s = humanoid();
    const auto rig_ = cb::build_stick_rig(s.parents, s.classes);
    const auto bounds = cb::stick_bounds(rig_, s.positions);
    const float target[3] = {0, 0, (bounds.min[2] + bounds.max[2]) * 0.5f};
    const float radius = bounds.radius();
    cb::Orbit orbit;
    auto camera = cb::make_camera(orbit, target, radius, 100, 50, 500, 350);
    require(camera.valid, "camera");
    cb::Projected p;
    cb::project_rig(camera, rig_, s.positions, p);
    require(p.count == rig_.bones.size(), "every joint projects");
    for (std::size_t k = 0; k < rig_.bones.size(); ++k)
        require(std::isfinite(p.x[k]) && std::isfinite(p.y[k]) && p.depth[k] > 0,
                "finite coordinates");
    require(p.min_x >= 100 && p.max_x <= 500 && p.min_y >= 50 && p.max_y <= 350,
            "the figure fits the canvas");
    const float height = p.max_y - p.min_y;
    require(height > 300 * 0.45f, "the figure fills the canvas");
    // Head above feet (screen +y is down).
    const auto find = [&](const char* name) {
        for (std::size_t k = 0; k < rig_.bones.size(); ++k)
            if (s.names[std::size_t(rig_.bones[k])] == name)
                return k;
        return std::size_t(0);
    };
    const std::size_t head = find("head"), ball = find("ball_L"), hand_l = find("hand_L"),
                      hand_r = find("hand_R");
    require(p.y[head] < p.y[ball], "head above the feet");
    // From the default front three-quarter view (yaw 35, eye at +X +Y), the
    // figure's left hand (+Y) is on the viewer's right.
    require(p.x[hand_l] > p.x[hand_r], "front view mirrors left and right");
    // Far to near order.
    for (std::size_t i = 1; i < p.order.size(); ++i)
        require(p.depth[std::size_t(p.order[i - 1])] >= p.depth[std::size_t(p.order[i])],
                "drawn far to near");

    // Yaw 180 looks at the back: left and right swap sides.
    cb::Orbit back;
    back.yaw = 180.0f;
    back.pitch = 0.0f;
    camera = cb::make_camera(back, target, radius, 100, 50, 500, 350);
    cb::project_rig(camera, rig_, s.positions, p);
    require(p.x[hand_l] < p.x[hand_r], "the back view keeps left on the left");

    // Pitch raises the eye: the top-down view squeezes the height.
    cb::Orbit flat;
    flat.yaw = 0.0f;
    flat.pitch = 0.0f;
    camera = cb::make_camera(flat, target, radius, 100, 50, 500, 350);
    cb::project_rig(camera, rig_, s.positions, p);
    const float level = p.max_y - p.min_y;
    cb::Orbit high = flat;
    high.pitch = 80.0f;
    camera = cb::make_camera(high, target, radius, 100, 50, 500, 350);
    cb::project_rig(camera, rig_, s.positions, p);
    require(p.count == rig_.bones.size() && p.max_y - p.min_y < level * 0.6f,
            "a high pitch looks down on the figure");

    // Zoom scales the figure about the canvas centre.
    cb::Orbit near_orbit = flat;
    near_orbit.zoom = 1.6f;
    camera = cb::make_camera(near_orbit, target, radius, 100, 50, 500, 350);
    cb::project_rig(camera, rig_, s.positions, p);
    require(p.max_y - p.min_y > level * 1.4f, "zoom brings the figure closer");

    // Orbit gestures: drag turns and tilts (clamped), the wheel zooms
    // (clamped), reset restores the default three-quarter view.
    cb::Orbit o;
    cb::orbit_drag(o, 100.0f, 0.0f, 1.0f);
    require(std::abs(o.yaw - (35.0f - 45.0f)) < 1e-3f, "dragging right turns the figure");
    cb::orbit_drag(o, 0.0f, 10000.0f, 1.0f);
    require(o.pitch == cb::kMaxPitch, "pitch clamps");
    cb::orbit_drag(o, 0.0f, -10000.0f, 2.0f);
    require(o.pitch == cb::kMinPitch, "pitch clamps low");
    cb::orbit_drag(o, 1e4f, 0.0f, 1.0f);
    require(o.yaw >= -180.0f && o.yaw <= 180.0f, "yaw wraps");
    cb::orbit_drag(o, std::nanf(""), 1.0f, 1.0f);
    require(std::isfinite(o.yaw) && std::isfinite(o.pitch), "non-finite drags are ignored");
    for (int i = 0; i < 40; ++i)
        cb::orbit_wheel(o, 1.0f);
    require(o.zoom == cb::kMaxZoom, "zoom clamps in");
    for (int i = 0; i < 80; ++i)
        cb::orbit_wheel(o, -1.0f);
    require(o.zoom == cb::kMinZoom, "zoom clamps out");
    cb::orbit_reset(o);
    require(o.yaw == 35.0f && o.pitch == 12.0f && o.zoom == 1.0f, "reset");

    // Degenerate input: no camera, nothing projects, nothing non-finite.
    const float bad[3] = {std::nanf(""), 0, 0};
    require(!cb::make_camera(cb::Orbit{}, bad, radius, 0, 0, 100, 100).valid, "bad target");
    require(!cb::make_camera(cb::Orbit{}, target, 0.0f, 0, 0, 100, 100).valid, "zero radius");
    require(!cb::make_camera(cb::Orbit{}, target, radius, 0, 0, 0, 100).valid, "empty canvas");
    cb::Orbit wild;
    wild.yaw = std::nanf("");
    wild.pitch = 1e9f;
    wild.zoom = -5.0f;
    camera = cb::make_camera(wild, target, radius, 0, 0, 200, 200);
    require(camera.valid, "wild orbit values are clamped");
    float x = 0, y = 0, depth = 0;
    require(!cb::project(camera, bad, x, y, depth), "a non-finite point does not project");
    const float behind[3] = {camera.eye[0] - camera.forward[0] * 10,
                             camera.eye[1] - camera.forward[1] * 10,
                             camera.eye[2] - camera.forward[2] * 10};
    require(!cb::project(camera, behind, x, y, depth), "a point behind the eye does not project");
    cb::project_rig(camera, rig_, std::vector<float>(3, 0.0f), p);
    require(p.count <= 1, "a short pose never reads past its end");
}

std::filesystem::path game_pak() {
    char* env = nullptr;
    std::size_t length = 0;
    if (_dupenv_s(&env, &length, "DOLLY_DEADLOCK_PAK") == 0 && env) {
        std::filesystem::path path(env);
        std::free(env);
        return path;
    }
    return R"(B:\SteamLibrary\steamapps\common\Deadlock\game\citadel\pak01_dir.vpk)";
}

template <class Fn> auto wait_for(Fn&& fn, int ms) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    auto value = fn();
    while (!value && std::chrono::steady_clock::now() < end) {
        cs::wait_idle(50);
        value = fn();
    }
    return value;
}

void installed() {
    const auto pak = game_pak();
    if (!std::filesystem::is_regular_file(pak)) {
        std::printf("Deadlock pak01_dir.vpk not present; skipping installed popup checks.\n");
        return;
    }
    const auto cache = std::filesystem::temp_directory_path() / "dolly_clip_browse_test";
    std::error_code ec;
    std::filesystem::remove_all(cache, ec);
    cs::configure(pak, cache);
    const std::string abrams = "models/heroes_wip/abrams/abrams.vmdl";
    const auto all = wait_for(
        [&]() -> std::shared_ptr<const sr::ClipCatalog> {
            auto c = cs::catalog(abrams, true, "");
            return c && c->ready ? c : nullptr;
        },
        90000);
    require(all && all->ready && all->rows.size() > all->own_count, "Abrams' full catalog");
    cb::Filtered out;
    const auto started = std::chrono::steady_clock::now();
    cb::filter(all->rows, {}, cb::Query{}, out);
    const double filter_ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started)
            .count();
    std::printf("  Abrams all heroes & shared: %zu clips -> OK %d, RETARGET %d, ADDITIVE %d, "
                "STATIC %d (filter %.2f ms)\n",
                all->rows.size(), out.badge_counts[1], out.badge_counts[2], out.badge_counts[3],
                out.badge_counts[4], filter_ms);
    require(out.visible.size() == all->rows.size() &&
                out.badge_counts[1] + out.badge_counts[2] + out.badge_counts[3] +
                        out.badge_counts[4] ==
                    int(all->rows.size()),
            "every clip has exactly one badge");
    require(out.badge_counts[1] > 100 && out.badge_counts[2] > 1000,
            "Abrams' own clips are OK and the shared ones retarget");
    std::size_t own_retarget = 0, folded = 0;
    for (std::size_t i = 0; i < all->rows.size(); ++i) {
        const auto badge = cb::classify(all->rows[i]);
        folded += all->rows[i].additive && !all->rows[i].additive_only;
        if (i < all->own_count)
            own_retarget += badge == cb::Badge::Retarget;
        if (badge == cb::Badge::Static)
            require(all->rows[i].frames <= 1, "STATIC is a one-frame clip");
    }
    require(own_retarget == 0, "his own clips never show RETARGET");
    std::printf("  additive clips that play their +non_additive sibling: %zu\n", folded);
    cb::Query q;
    q.search = "haze melee";
    cb::filter(all->rows, {}, q, out);
    require(!out.visible.empty() && out.badge_counts[2] == int(out.visible.size()),
            "Haze's melee clips retarget onto Abrams");

    // His skeleton's silhouette: the clean anatomical chain only.
    auto library = vc::ClipLibrary::open(pak);
    require(library != nullptr, "library");
    const auto skeleton = library->skeleton(library->model_skeleton(abrams));
    require(skeleton != nullptr, "Abrams skeleton");
    const auto classes = rig::classify(*skeleton);
    const auto stick = cb::build_stick_rig(skeleton->parents, classes);
    std::printf("  Abrams silhouette: %zu of %zu bones\n", stick.bones.size(), skeleton->size());
    require(stick.bones.size() >= 18 && stick.bones.size() <= 40 && stick.root >= 0 &&
                stick.head >= 0,
            "Abrams' stick figure keeps the core chain");
    for (int bone : stick.bones) {
        const std::string& name = skeleton->names[std::size_t(bone)];
        require(name.find("finger") == std::string::npos && name.find("face") == std::string::npos &&
                    name.find("TWIST") == std::string::npos,
                "the silhouette drops " + name);
    }

    auto shape = std::make_shared<cs::Shape>();
    shape->model = abrams;
    shape->bind = skeleton;
    std::shared_ptr<const cs::Shape> fixed = shape;
    const auto ready = [&](std::uint32_t id) {
        std::shared_ptr<const cs::Prepared> p;
        cs::prepared(fixed, id, p);
        return wait_for(
            [&]() -> std::shared_ptr<const cs::Prepared> {
                std::shared_ptr<const cs::Prepared> q2;
                return cs::prepared(fixed, id, q2) == cs::State::Ready ? q2 : nullptr;
            },
            15000);
    };
    std::uint32_t melee_id = 0;
    for (std::size_t i = 0; i < all->own_count; ++i)
        if (all->rows[i].category == 4 && cb::classify(all->rows[i]) == cb::Badge::Ok) {
            melee_id = all->rows[i].id;
            break;
        }
    require(melee_id != 0, "an OK Abrams melee clip");
    const std::uint32_t haze_run =
        vc::clip_id("models/heroes_staging/haze/clips/out_of_combat_run_n.vnmclip_c");
    for (const auto& [label, id] : {std::pair<const char*, std::uint32_t>{"own melee", melee_id},
                                    {"Haze run", haze_run}}) {
        const auto prepared = ready(id);
        require(prepared && prepared->clip, std::string(label) + " decodes");
        std::vector<rig::BoneTransform> scratch;
        std::vector<float> positions;
        const auto t0 = std::chrono::steady_clock::now();
        int samples = 0;
        cb::Projected p;
        for (double t = 0.0; t < 1.0; t += 0.01, ++samples) {
            require(cs::sample_positions(*prepared, *skeleton, t, true, true, scratch, positions),
                    std::string(label) + " samples");
            const auto bounds = cb::stick_bounds(stick, positions);
            require(bounds.valid && bounds.radius() > 20.0f, std::string(label) + " bounds");
            const float target[3] = {positions[std::size_t(stick.bones[std::size_t(stick.root)]) * 3],
                                     positions[std::size_t(stick.bones[std::size_t(stick.root)]) * 3 + 1],
                                     (bounds.min[2] + bounds.max[2]) * 0.5f};
            const auto camera =
                cb::make_camera(cb::Orbit{}, target, bounds.radius(), 0, 0, 420, 300);
            cb::project_rig(camera, stick, positions, p);
            require(p.count == stick.bones.size() && p.max_y - p.min_y > 60.0f &&
                        p.min_x > -40 && p.max_x < 460,
                    std::string(label) + " projects a full figure");
        }
        const double per_frame =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0)
                .count() /
            samples;
        std::printf("  %s: %zu bones matched, retargeted %d, %.3f ms per sampled + projected "
                    "frame\n",
                    label, prepared->binding.matched, int(prepared->retargeted), per_frame);
        require(per_frame < 5.0, "a preview frame stays cheap");
    }
    cs::stop();
    std::filesystem::remove_all(cache, ec);
}

}  // namespace

int main() {
    try {
        badges();
        filters();
        stick_rig();
        projection();
        installed();
    } catch (const std::exception& error) {
        std::cerr << "clip_browse_tests failed: " << error.what() << "\n";
        cs::stop();
        return 1;
    }
    std::cout << "clip_browse_tests passed\n";
    return 0;
}
