// Scene sandbox clip worker: owner labels and kept accessories (synthetic),
// then, when Deadlock is installed, the real catalogs, skeleton binding,
// cross-hero retargeting, In-place root lock and the decode LRU through the
// worker thread exactly as the runtime and the Rig drawer use them.
#include "dolly_clip_service.hpp"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>

namespace cs = dolly::clip_service;
namespace rig = dolly::rig;
namespace vc = dolly::vnmclip;

namespace {

void require(bool value, const std::string& message) {
    if (!value)
        throw std::runtime_error(message);
}

void labels() {
    require(cs::owner_label("models/heroes_staging/haze/clips") == "Haze", "Haze label");
    require(cs::owner_label("models/heroes_staging/lash_v2/clips") == "Lash", "versioned label");
    require(cs::owner_label("models/heroes_staging/hornet_v3/clips") == "Vindicta",
            "codename label");
    require(cs::owner_label("models/animgraph2/trooper_humanoid/dmx/animation") == "Shared",
            "shared label");
    require(cs::owner_label("Models\\Heroes_WIP\\Abrams\\Clips") == "Abrams", "case and slashes");
}

void kept() {
    std::vector<rig::Attachment> attach(2);
    attach[0].bone = 3;
    attach[0].carrier = 1;
    attach[1].bone = 4;
    attach[1].carrier = 2;
    vc::ClipBinding own;
    own.track = {0, 1, 2, 3, -1};
    own.same_skeleton = true;
    const auto a = cs::kept_attachments(attach, own);
    require(a.size() == 1 && a[0].bone == 4,
            "the character's own clip keeps only the accessories it does not animate");
    vc::ClipBinding other = own;
    other.same_skeleton = false;
    require(cs::kept_attachments(attach, other).size() == 2,
            "another character's clip keeps every accessory in the hand");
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

int find(const rig::Skeleton& s, const char* name) {
    for (std::size_t i = 0; i < s.size(); ++i)
        if (s.names[i] == name)
            return int(i);
    return -1;
}

void installed() {
    const auto pak = game_pak();
    if (!std::filesystem::is_regular_file(pak)) {
        std::printf("Deadlock pak01_dir.vpk not present; skipping installed clip worker checks.\n");
        return;
    }
    const auto cache = std::filesystem::temp_directory_path() / "dolly_clip_service_test";
    std::error_code ec;
    std::filesystem::remove_all(cache, ec);
    cs::configure(pak, cache);
    const std::string abrams = "models/heroes_wip/abrams/abrams.vmdl";

    // Own catalog: never blocks, lands on the worker.
    auto first = cs::catalog(abrams, false, "");
    require(first && !first->ready, "the first catalog request returns at once");
    const auto own = wait_for(
        [&]() -> std::shared_ptr<const dolly::scene_sandbox_runtime::ClipCatalog> {
            auto c = cs::catalog(abrams, false, "");
            return c && c->ready ? c : nullptr;
        },
        20000);
    require(own && own->rows.size() == own->own_count && own->own_count >= 200,
            "Abrams' own clips");
    std::printf("  Abrams own: %u clips, %.1f ms\n", own->own_count, own->build_ms);
    for (const auto& row : own->rows)
        require(row.own && row.owner.empty() && row.id == vc::clip_id(row.path) &&
                    row.category < dolly::scene_sandbox_runtime::kClipCategoryCount &&
                    !row.haystack.empty(),
                "own catalog row " + row.path);

    // All heroes & shared: other heroes retarget by bone name.
    const auto all = wait_for(
        [&]() -> std::shared_ptr<const dolly::scene_sandbox_runtime::ClipCatalog> {
            auto c = cs::catalog(abrams, true, "");
            return c && c->ready ? c : nullptr;
        },
        60000);
    require(all && all->own_count == own->own_count && all->rows.size() > own->rows.size(),
            "shared catalog");
    std::size_t haze = 0, shared = 0;
    for (std::size_t i = all->own_count; i < all->rows.size(); ++i) {
        require(!all->rows[i].own && !all->rows[i].owner.empty(), "shared row owner");
        haze += all->rows[i].owner == "Haze";
        shared += all->rows[i].owner == "Shared";
    }
    std::printf("  Abrams all heroes & shared: %zu clips (%zu Haze, %zu shared), %.1f ms\n",
                all->rows.size(), haze, shared, all->build_ms);
    require(haze > 100, "Haze's clips retarget onto Abrams");

    // Abrams' skeleton and idle accessories, as the runtime builds its Shape.
    auto library = vc::ClipLibrary::open(pak);
    require(library != nullptr, "library");
    const auto skeleton = library->skeleton(library->model_skeleton(abrams));
    require(skeleton != nullptr, "Abrams skeleton");
    auto shape = std::make_shared<cs::Shape>();
    shape->model = abrams;
    shape->bind = skeleton;
    const rig::PresetEntry* preset = rig::find_idle_preset(abrams);
    rig::Skeleton idle;
    require(preset && rig::apply_preset(*skeleton, rig::preset_bones(*preset), preset->count,
                                        idle),
            "Abrams idle preset");
    shape->attach =
        rig::resolve_attachments(idle, rig::preset_attachments(*preset), preset->attach_count);
    require(!shape->attach.empty(), "Abrams carries his weapon in the idle");
    std::shared_ptr<const cs::Shape> fixed = shape;

    // Unknown id: Failed after the worker looked.
    std::shared_ptr<const cs::Prepared> out;
    require(cs::prepared(fixed, 0x1234567u, out) == cs::State::Loading, "queued");
    cs::wait_idle(10000);
    require(cs::prepared(fixed, 0x1234567u, out) == cs::State::Failed, "unknown id fails");

    const auto ready = [&](std::uint32_t id) {
        std::shared_ptr<const cs::Prepared> p;
        cs::prepared(fixed, id, p);
        return wait_for(
            [&]() -> std::shared_ptr<const cs::Prepared> {
                std::shared_ptr<const cs::Prepared> q;
                return cs::prepared(fixed, id, q) == cs::State::Ready ? q : nullptr;
            },
            10000);
    };
    // His own clip: same skeleton, animates his weapon, so it is not carried.
    const std::string melee = "models/heroes_wip/abrams/clips/melee_light_a.vnmclip_c";
    std::uint32_t melee_id = 0;
    for (const auto& row : own->rows)
        if (row.category == 4 && !melee_id)
            melee_id = row.id;
    require(melee_id != 0, "an Abrams melee clip");
    const auto mine = ready(melee_id);
    require(mine && !mine->retargeted && mine->binding.same_skeleton, "own clip binds directly");
    require(mine->attach.size() < shape->attach.size(),
            "the own clip drives the weapon instead of the hand carrying it");

    // Haze's run on Abrams: retargeted, every accessory stays in the hand.
    const std::uint32_t haze_run =
        vc::clip_id("models/heroes_staging/haze/clips/out_of_combat_run_n.vnmclip_c");
    const auto run = ready(haze_run);
    require(run && run->retargeted && run->attach.size() == shape->attach.size(),
            "Haze's run retargets onto Abrams with his weapon carried");
    std::printf("  haze run on abrams: %zu bones matched, %zu accessories carried\n",
                run->binding.matched, run->attach.size());

    // In place: the root keeps its XY through the clip while height and the
    // pelvis sway stay; without it the run travels.
    std::vector<rig::BoneTransform> a(skeleton->size()), b(skeleton->size());
    const int root = 0;
    const int pelvis = find(*skeleton, "pelvis");
    require(pelvis >= 0, "pelvis");
    double drift = 0, travel = 0, bob = 0;
    std::vector<rig::BoneTransform> start(skeleton->size());
    require(vc::sample_clip(*run->clip, run->binding, idle, 0.0, true, true, start.data(),
                            start.size()),
            "sample start");
    for (double t = 0.05; t < 3.0; t += 0.1) {
        require(vc::sample_clip(*run->clip, run->binding, idle, t, true, true, a.data(), a.size()) &&
                    vc::sample_clip(*run->clip, run->binding, idle, t, true, false, b.data(),
                                    b.size()),
                "sample run");
        std::vector<rig::BoneTransform> model_a, model_b;
        rig::Skeleton sa = idle, sb = idle;
        sa.bind_local = a;
        sb.bind_local = b;
        require(rig::solve_model(sa, {}, model_a) && rig::solve_model(sb, {}, model_b), "solve");
        drift = std::max(drift, std::hypot(double(model_a[std::size_t(pelvis)].position[0]),
                                           double(model_a[std::size_t(pelvis)].position[1])));
        travel = std::max(travel, std::hypot(double(model_b[std::size_t(pelvis)].position[0]),
                                             double(model_b[std::size_t(pelvis)].position[1])));
        bob = std::max(bob, std::fabs(double(model_a[std::size_t(pelvis)].position[2]) -
                                      double(start[std::size_t(pelvis)].position[2])));
        (void)root;
    }
    std::printf("  in place: pelvis XY within %.2f u (travel %.0f u without), bob %.2f u\n",
                drift, travel, bob);
    require(drift < 12.0, "In place keeps the character on its spot");
    require(travel > 300.0, "without In place the run travels");

    cs::stop();
    std::filesystem::remove_all(cache, ec);
}

}  // namespace

int main() {
    try {
        labels();
        kept();
        installed();
    } catch (const std::exception& error) {
        std::cerr << "clip_service_tests failed: " << error.what() << "\n";
        cs::stop();
        return 1;
    }
    std::cout << "clip_service_tests passed\n";
    return 0;
}
