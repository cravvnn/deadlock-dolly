// Multi-thread Scene Sandbox runtime stress CTest:
// Exercises the real dolly_scene_sandbox_runtime_win.cpp owner against a
// synthetic in-process engine fixture (no game DLLs or MinHook patches) with
// three concurrent threads:
//   - Thread A (game thread): observe_scene_world() + tick_on_game_thread()
//     across live items and world swaps;
//   - Thread B (bridge worker): rapid submit_desired() mutations (add/remove/
//     reorder/transforms/visibility/lights/props/custom meshes), drag overrides,
//     poses, and periodic shutdown() / re-init cycles;
//   - Thread C (world teardown): concurrent destroy_hook() invocations on live
//     synthetic worlds with fresh world creation.
// Asserts zero crashes, zero deadlocks (watchdog-guarded), zero double-frees or
// dead-world deletes, clean final teardown, and zero leaked slots or handles.

#include "../src/dolly_scene_sandbox_runtime_win.cpp"

#include <chrono>
#include <cstdlib>
#include <iostream>
#include <random>
#include <unordered_map>
#include <unordered_set>

// Minimal stubs for editor / weather symbols outside this standalone test.
namespace dolly {
std::shared_ptr<const anim_layers::LayerStack> editor_anim_layers_snapshot() noexcept {
    return {};
}
std::shared_ptr<const dense_anim::DenseBundle> editor_dense_anim_snapshot() noexcept {
    return {};
}
std::shared_ptr<const map_edit_wire::Config> editor_map_edit_snapshot() noexcept {
    return {};
}
namespace weather_runtime {
bool panel_settings(weather::Settings&) noexcept {
    return false;
}
void set_emitters(const env::DirectionalEmitter*, uint32_t) noexcept {}
void clear_emitters() noexcept {}
void set_fog_volumes(const fog::FogVolume*, uint32_t) noexcept {}
void clear_fog_volumes() noexcept {}
void set_fog_scatter_lights(const fog::StageLightScatter*, uint32_t) noexcept {}
void clear_fog_scatter_lights() noexcept {}
std::uint32_t live_hero_poses(float (*)[3], std::uint32_t*, std::uint32_t) noexcept {
    return 0;
}
}  // namespace weather_runtime
}  // namespace dolly

namespace {

using namespace dolly::scene_sandbox_runtime;
namespace sb = dolly::scene_sandbox;

void require(bool cond, const char* msg) {
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        std::fflush(stderr);
        std::exit(1);
    }
}

constexpr std::size_t kMaxWorldSlots = 8;
constexpr std::size_t kWorldRingSize = 128;

struct alignas(64) FakeSceneModule {
    std::uint32_t worlds_count = kMaxWorldSlots;
    std::uint32_t pad = 0;
    void* worlds_ptr = nullptr;
};

struct alignas(64) FakeSceneSingleton {
    unsigned char raw[0x1200]{};
};

struct alignas(16) FakeWorld {
    void* vtable = nullptr;
    unsigned char raw[0x100]{};
    std::atomic<bool> alive{false};
    std::uint32_t slot = 0;
};

struct alignas(16) FakeSceneObject {
    unsigned char raw[0x300]{};
    FakeWorld* owner_world = nullptr;
    bool deleted = false;
};

struct alignas(16) FakeModelHandle {
    void* data_ptr = nullptr;
    unsigned char pad[0x18]{};
    volatile LONG refcount = 1;
};
static_assert(offsetof(FakeModelHandle, refcount) == kResourceRefcount,
              "FakeModelHandle refcount offset must match kResourceRefcount");

struct alignas(16) FakeManifest {
    unsigned char raw[0x80]{};
    bool destroyed = false;
};

struct SyntheticEngine {
    FakeSceneModule scene_module{};
    FakeSceneSingleton scene_singleton{};
    SceneSystemLayout layout{};
    void* live_world_ptrs[kMaxWorldSlots]{};
    FakeWorld world_ring[kWorldRingSize]{};
    std::atomic<std::size_t> next_world_idx{0};
    std::atomic<FakeWorld*> active_world{nullptr};

    unsigned char dummy_model_data[0x400]{};
    FakeModelHandle model_handle{};
    unsigned char dummy_resource[64]{};
    unsigned char dummy_mesh[64]{};

    std::mutex mtx;
    std::vector<std::unique_ptr<FakeSceneObject>> object_storage;
    std::unordered_map<void*, FakeSceneObject*> live_objects;
    std::vector<std::unique_ptr<FakeManifest>> manifest_storage;
    std::unordered_set<void*> live_manifests;
    std::unordered_map<std::string, std::uint32_t> model_polls;

    std::atomic<std::uint64_t> prop_creates{0};
    std::atomic<std::uint64_t> light_creates{0};
    std::atomic<std::uint64_t> object_deletes{0};
    std::atomic<std::uint64_t> world_destroys{0};
    std::atomic<std::uint64_t> manifest_creates{0};
    std::atomic<std::uint64_t> manifest_destroys{0};
    std::atomic<std::uint64_t> double_deletes{0};
    std::atomic<std::uint64_t> dead_world_deletes{0};
    std::atomic<std::uint64_t> double_manifest_frees{0};

    void init() {
        scene_module.worlds_count = static_cast<std::uint32_t>(kMaxWorldSlots);
        scene_module.worlds_ptr = live_world_ptrs;
        std::memset(live_world_ptrs, 0, sizeof(live_world_ptrs));
        layout = SceneSystemLayout{};
        layout.all_worlds_count = offsetof(FakeSceneModule, worlds_count);
        layout.all_worlds_array = offsetof(FakeSceneModule, worlds_ptr);

        model_handle.data_ptr = dummy_model_data;
        model_handle.refcount = 1;

        gSceneBase = reinterpret_cast<std::uintptr_t>(&scene_module);
        gSceneLayout = &layout;
        gScene = &scene_singleton;
        gResource = dummy_resource;
        gMesh = dummy_mesh;

        for (std::size_t i = 0; i < kWorldRingSize; ++i) {
            world_ring[i].vtable = reinterpret_cast<void*>(gSceneBase + kSceneWorldVtable);
            world_ring[i].alive.store(false, std::memory_order_relaxed);
            world_ring[i].slot = static_cast<std::uint32_t>(i % kMaxWorldSlots);
        }
    }

    FakeWorld* spawn_world(std::size_t slot) {
        const std::size_t idx = next_world_idx.fetch_add(1, std::memory_order_relaxed) % kWorldRingSize;
        FakeWorld* w = &world_ring[idx];
        w->vtable = reinterpret_cast<void*>(gSceneBase + kSceneWorldVtable);
        w->slot = static_cast<std::uint32_t>(slot % kMaxWorldSlots);
        w->alive.store(true, std::memory_order_release);
        InterlockedExchangePointer(&live_world_ptrs[w->slot], w);
        active_world.store(w, std::memory_order_release);
        return w;
    }

    void unregister_world(FakeWorld* w) {
        if (!w)
            return;
        for (std::size_t i = 0; i < kMaxWorldSlots; ++i) {
            if (live_world_ptrs[i] == w)
                InterlockedCompareExchangePointer(&live_world_ptrs[i], nullptr, w);
        }
        {
            std::lock_guard<std::mutex> lock(mtx);
            for (auto it = live_objects.begin(); it != live_objects.end();) {
                if (it->second->owner_world == w) {
                    it->second->deleted = true;
                    it = live_objects.erase(it);
                } else {
                    ++it;
                }
            }
        }
        w->alive.store(false, std::memory_order_release);
        world_destroys.fetch_add(1, std::memory_order_relaxed);
    }

    void* alloc_object(void* world, bool is_light) {
        auto* fw = static_cast<FakeWorld*>(world);
        if (!fw || !fw->alive.load(std::memory_order_acquire))
            return nullptr;
        auto obj = std::make_unique<FakeSceneObject>();
        obj->owner_world = fw;
        *reinterpret_cast<void**>(obj->raw + kObjectWorld) = world;
        void* ptr = obj->raw;
        {
            std::lock_guard<std::mutex> lock(mtx);
            live_objects[ptr] = obj.get();
            object_storage.push_back(std::move(obj));
        }
        if (is_light)
            light_creates.fetch_add(1, std::memory_order_relaxed);
        else
            prop_creates.fetch_add(1, std::memory_order_relaxed);
        return ptr;
    }

    void free_object(void* obj) {
        if (!obj)
            return;
        std::lock_guard<std::mutex> lock(mtx);
        auto it = live_objects.find(obj);
        if (it == live_objects.end()) {
            double_deletes.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        if (!it->second->owner_world ||
            !it->second->owner_world->alive.load(std::memory_order_acquire)) {
            dead_world_deletes.fetch_add(1, std::memory_order_relaxed);
        }
        it->second->deleted = true;
        live_objects.erase(it);
        object_deletes.fetch_add(1, std::memory_order_relaxed);
    }

    void* alloc_manifest() {
        auto m = std::make_unique<FakeManifest>();
        m->raw[0x44] = 1;
        void* ptr = m->raw;
        {
            std::lock_guard<std::mutex> lock(mtx);
            live_manifests.insert(ptr);
            manifest_storage.push_back(std::move(m));
        }
        manifest_creates.fetch_add(1, std::memory_order_relaxed);
        return ptr;
    }

    void free_manifest(void* manifest) {
        if (!manifest)
            return;
        std::lock_guard<std::mutex> lock(mtx);
        if (live_manifests.erase(manifest) == 0) {
            double_manifest_frees.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        manifest_destroys.fetch_add(1, std::memory_order_relaxed);
    }

    std::size_t live_manifest_count() {
        std::lock_guard<std::mutex> lock(mtx);
        return live_manifests.size();
    }
};

SyntheticEngine gEngine;

void* __fastcall fake_create_light(void*, const void* desc, void* world) {
    void* obj = gEngine.alloc_object(world, true);
    if (obj && desc)
        std::memcpy(static_cast<unsigned char*>(obj) + kObjectLightDesc, desc, sb::kLightDescBytes);
    return obj;
}

void* __fastcall fake_create_mesh(void*, void*, const void* transform, const char*,
                                  std::uint64_t flags, std::uint64_t type_flags, void* world) {
    void* obj = gEngine.alloc_object(world, false);
    if (obj) {
        auto* bytes = static_cast<unsigned char*>(obj);
        *reinterpret_cast<std::uint64_t*>(bytes + kObjectFlags) = flags;
        *reinterpret_cast<std::uint64_t*>(bytes + kObjectTypeFlags) = type_flags;
        (void)transform;
    }
    return obj;
}

void __fastcall fake_delete_object(void*, void* obj) {
    gEngine.free_object(obj);
}

void __fastcall fake_sync_flags(void*, void*) {}
void __fastcall fake_mesh_bounds(void*) {}
void __fastcall fake_light_bounds(void*, void*, void*) {}
void __fastcall fake_set_bounds(void*, void*, const float*, const float*) {}

bool __fastcall fake_name_init(void* name_buf, const char* path) {
    if (!name_buf || !path)
        return false;
    auto* dst = static_cast<char*>(name_buf) + 16;
    std::snprintf(dst, kResourceNameBytes - 16, "%s", path);
    return true;
}

void* __fastcall fake_request_group(void*, const void*) {
    return gEngine.alloc_manifest();
}

void __fastcall fake_destroy_manifest(void*, void* manifest) {
    gEngine.free_manifest(manifest);
}

std::int32_t __fastcall fake_status_name(void*, const void* name_buf) {
    if (!name_buf)
        return -1;
    const char* path = static_cast<const char*>(name_buf) + 16;
    if (std::strcmp(path, "models/dev/error.vmdl") == 0 ||
        std::strcmp(path, "models/error.vmdl") == 0)
        return -1;
    // First query for every even-indexed model stays pending so request_model
    // exercises async manifests and poll_pending_models promotes it to Ready.
    std::lock_guard<std::mutex> lock(gEngine.mtx);
    const std::uint32_t n = ++gEngine.model_polls[path];
    if ((std::strlen(path) & 1u) == 0u && n == 1u)
        return 1;
    return kResourceStatusResident;
}

void* __fastcall fake_get_handle(void*, const void* name_buf, bool) {
    if (!name_buf)
        return nullptr;
    const char* path = static_cast<const char*>(name_buf) + 16;
    if (std::strcmp(path, "models/dev/error.vmdl") == 0 ||
        std::strcmp(path, "models/error.vmdl") == 0)
        return nullptr;
    return &gEngine.model_handle;
}

void __fastcall fake_original_destroy(void* world) {
    gEngine.unregister_world(static_cast<FakeWorld*>(world));
}

void install_fake_callbacks() {
    gCreateLight = &fake_create_light;
    gCreateMesh = &fake_create_mesh;
    gDeleteObject = &fake_delete_object;
    gSyncFlags = &fake_sync_flags;
    gMeshBounds = &fake_mesh_bounds;
    gLightBounds = &fake_light_bounds;
    gSetBounds = &fake_set_bounds;
    gNameInit = &fake_name_init;
    gRequestGroup = &fake_request_group;
    gDestroyManifest = &fake_destroy_manifest;
    gStatusName = &fake_status_name;
    gGetHandle = &fake_get_handle;
    gOriginalDestroy = &fake_original_destroy;
    gDestroyHooked = false;
    gBarnReady = false;
    gDropUpdate = nullptr;
    gDropDestroy = nullptr;
}

void reenable_ready_locked() noexcept {
    for (int spin = 0; spin < 200; ++spin) {
        if (!gLock.test_and_set(std::memory_order_acquire)) {
            gFatal.store(false, std::memory_order_release);
            gReady.store(true, std::memory_order_release);
            gLock.clear(std::memory_order_release);
            return;
        }
        SwitchToThread();
    }
}

sb::Config make_mutated_config(std::uint32_t seq, std::mt19937& rng) {
    sb::Config cfg{};
    cfg.sequence = seq * 2u;
    cfg.active = true;
    const std::uint32_t count = static_cast<std::uint32_t>(rng() % 14u) + 1u;

    std::vector<std::uint32_t> uids;
    uids.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i)
        uids.push_back(1u + static_cast<std::uint32_t>(rng() % 24u));
    std::sort(uids.begin(), uids.end());
    uids.erase(std::unique(uids.begin(), uids.end()), uids.end());
    std::shuffle(uids.begin(), uids.end(), rng);

    for (std::uint32_t uid : uids) {
        if (cfg.count >= sb::kMaxItems)
            break;
        sb::Item& item = cfg.items[cfg.count++];
        item = sb::Item{};
        item.uid = uid;
        const std::uint32_t kind = (uid + seq / 16u) % 4u;
        const bool visible = (rng() % 5u) != 0u;
        const bool shadows = (rng() % 2u) == 0u;
        item.flags = (visible ? sb::kRowVisible : 0u) | (shadows ? sb::kRowShadows : 0u);
        item.position[0] = static_cast<float>(static_cast<int>(rng() % 2000u) - 1000);
        item.position[1] = static_cast<float>(static_cast<int>(rng() % 2000u) - 1000);
        item.position[2] = static_cast<float>(static_cast<int>(rng() % 400u));
        item.angles[0] = static_cast<float>(static_cast<int>(rng() % 90u) - 45);
        item.angles[1] = static_cast<float>(static_cast<int>(rng() % 360u) - 180);
        item.angles[2] = 0.0f;
        item.scale = 0.5f + static_cast<float>(rng() % 20u) * 0.1f;
        item.color[0] = 1.0f;
        item.color[1] = 0.8f;
        item.color[2] = 0.6f;
        item.intensity = 2.0f + static_cast<float>(rng() % 10u);
        item.radius = 256.0f + static_cast<float>(rng() % 512u);
        item.inner_cone = 18.0f;
        item.outer_cone = 42.0f;
        item.softness = 0.25f;

        if (kind == 0u) {
            // Stock prop with rotating model paths to exercise slot cache & manifests.
            item.is_light = false;
            item.library_index = sb::kStockPropIndex;
            const std::uint32_t m = uid % 12u;
            std::snprintf(item.model, sizeof(item.model), "models/props_street/crate_%u.vmdl", m);
            std::snprintf(item.wire_model, sizeof(item.wire_model),
                          "models/props_street/crate_%u.vmdl_c", m);
            std::snprintf(item.name, sizeof(item.name), "prop_%u", uid);
        } else if (kind == 1u) {
            // Standard light (omni / spot / directional / ortho).
            item.is_light = true;
            item.flags |= sb::kRowLight;
            item.library_index = sb::kFirstLightIndex;
            item.light_type = uid % 4u;
            std::snprintf(item.name, sizeof(item.name), "light_%u", uid);
        } else if (kind == 2u) {
            // Hero-isolation light.
            item.is_light = true;
            item.flags |= sb::kRowLight | sb::kRowHeroIsolationLight;
            item.library_index = sb::kFirstLightIndex;
            item.light_type = sb::kWireSpot;
            std::snprintf(item.name, sizeof(item.name), "hero_iso_%u", uid);
        } else {
            // Custom mesh / 3D text item (spawnable() == false, forwarded to custom_mesh_dx11).
            item.is_light = false;
            item.flags |= sb::kRowCustomMesh;
            item.library_index = sb::kText3dIndex;
            std::snprintf(item.name, sizeof(item.name), "text3d_%u", uid);
        }
    }
    return cfg;
}

}  // namespace

int main() {
    gEngine.init();
    install_fake_callbacks();
    FakeWorld* initial = gEngine.spawn_world(0);
    observe_scene_world(initial);
    reenable_ready_locked();

    std::atomic<bool> done{false};
    std::atomic<bool> stop_workers{false};
    std::atomic<bool> stop_game{false};
    std::atomic<std::uint64_t> game_ticks{0};
    std::atomic<std::uint64_t> desired_submits{0};
    std::atomic<std::uint64_t> shutdown_cycles{0};
    std::atomic<std::uint64_t> destroy_calls{0};

    // Watchdog: fail hard on any deadlock across the 3 concurrent threads.
    std::thread watchdog([&]() {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(25);
        while (!done.load(std::memory_order_acquire)) {
            if (std::chrono::steady_clock::now() >= deadline) {
                std::fprintf(
                    stderr,
                    "FAIL: watchdog timeout (possible deadlock: ticks=%llu submits=%llu "
                    "shutdowns=%llu destroys=%llu)\n",
                    static_cast<unsigned long long>(game_ticks.load()),
                    static_cast<unsigned long long>(desired_submits.load()),
                    static_cast<unsigned long long>(shutdown_cycles.load()),
                    static_cast<unsigned long long>(destroy_calls.load()));
                std::fflush(stderr);
                std::_Exit(2);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    });

    // Thread A (simulated game thread): continuous ticks and live world observations.
    std::thread thread_game([&]() {
        std::uint64_t iter = 0;
        while (!stop_game.load(std::memory_order_acquire) || iter < 1500) {
            if (FakeWorld* w = gEngine.active_world.load(std::memory_order_acquire)) {
                if (w->alive.load(std::memory_order_acquire))
                    observe_scene_world(w);
            }
            const double cam_pos[3] = {static_cast<double>(iter % 500), 100.0, 64.0};
            const double cam_ang[3] = {0.0, static_cast<double>(iter % 360), 0.0};
            set_view_camera(cam_pos, cam_ang);
            set_session_clock(static_cast<double>(iter) * (1.0 / 60.0), true);
            tick_on_game_thread();
            game_ticks.fetch_add(1, std::memory_order_relaxed);
            ++iter;
            if ((iter & 31u) == 0u)
                std::this_thread::yield();
        }
    });

    // Thread B (simulated bridge worker): rapid submit_desired mutations,
    // custom mesh config updates, drag overrides, and periodic shutdown/re-init.
    std::thread thread_bridge([&]() {
        std::mt19937 rng(0xD0117E57u);
        for (std::uint32_t i = 1; i <= 1600; ++i) {
            const sb::Config cfg = make_mutated_config(i, rng);
            submit_desired(cfg);
            desired_submits.fetch_add(1, std::memory_order_relaxed);

            if ((i % 7u) == 0u && cfg.count > 0) {
                const float pos[3] = {static_cast<float>(i), 12.0f, 34.0f};
                const float ang[3] = {0.0f, static_cast<float>(i % 360u), 0.0f};
                set_drag_override(cfg.items[0].uid, pos, ang, 1.25f);
            } else if ((i % 11u) == 0u) {
                clear_drag_override();
            }

            if ((i % 25u) == 0u) {
                dolly::rig::PoseConfig pose{};
                pose.sequence = i * 2u;
                submit_pose(pose);
            }

            if ((i % 37u) == 0u) {
                dolly::custom_mesh_wire::Config mcfg{};
                mcfg.sequence = i * 2u;
                mcfg.count = 1;
                mcfg.rows[0].uid = 4;
                mcfg.rows[0].mesh_kind = dolly::custom_mesh_wire::kMeshKindText3d;
                mcfg.rows[0].shader_mode = dolly::custom_mesh_wire::kShaderUnlit;
                mcfg.rows[0].text_size = 24.0f;
                mcfg.rows[0].text_extrude = 4.0f;
                std::snprintf(mcfg.rows[0].font_name, sizeof(mcfg.rows[0].font_name), "Arial");
                std::snprintf(mcfg.rows[0].source_text_or_path,
                              sizeof(mcfg.rows[0].source_text_or_path), "STRESS_%u", i);
                dolly::custom_mesh_dx11::update_config(mcfg);
            }

            (void)status();

            if ((i % 130u) == 0u) {
                shutdown();
                shutdown_cycles.fetch_add(1, std::memory_order_relaxed);
                reenable_ready_locked();
            }

            if ((i & 15u) == 0u)
                std::this_thread::yield();
        }
        stop_workers.store(true, std::memory_order_release);
    });

    // Thread C (simulated world teardown): concurrent destroy_hook() + world swaps.
    std::thread thread_teardown([&]() {
        std::size_t slot = 1;
        while (!stop_workers.load(std::memory_order_acquire) ||
               destroy_calls.load(std::memory_order_relaxed) < 30) {
            FakeWorld* victim = gEngine.active_world.load(std::memory_order_acquire);
            FakeWorld* fresh = gEngine.spawn_world(slot++);
            if (victim && victim != fresh) {
                destroy_hook(victim);
                destroy_calls.fetch_add(1, std::memory_order_relaxed);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(4));
            if (destroy_calls.load(std::memory_order_relaxed) >= 40 &&
                stop_workers.load(std::memory_order_acquire))
                break;
        }
    });

    thread_bridge.join();
    thread_teardown.join();

    // Final deterministic teardown while the game thread is still pumping
    // tick_on_game_thread() to drain handles and release model manifests.
    shutdown();
    stop_game.store(true, std::memory_order_release);
    thread_game.join();
    dolly::custom_mesh_dx11::shutdown();
    done.store(true, std::memory_order_release);
    watchdog.join();

    const SceneSandboxRuntimeStatus st = status();
    require(gEngine.double_deletes.load() == 0, "Zero double-deletes during multi-thread stress");
    require(gEngine.dead_world_deletes.load() == 0,
            "Zero deletes on destroyed worlds during multi-thread stress");
    require(gEngine.double_manifest_frees.load() == 0,
            "Zero double-frees of resource manifests during multi-thread stress");
    require(gLiveCount == 0, "Zero live owned entries remaining after shutdown");
    require(gEngine.live_manifest_count() == 0, "Zero leaked resource manifests after shutdown");
    require(gEngine.model_handle.refcount == 1,
            "Model handle refcount returned to baseline (zero leaked model refs)");
    require(st.available == 0 && st.spawned_props == 0 && st.spawned_lights == 0 &&
                st.pending_items == 0 && st.loading_models == 0 && st.model_cache_entries == 0 &&
                st.world_ready == 0,
            "Final runtime status is completely clean after shutdown");
    require(dolly::custom_mesh_dx11::active_count() == 0,
            "Custom mesh active count is zero after shutdown");
    require(dolly::hero_relight::active_light_count() == 0,
            "Hero relight active light count is zero after shutdown");

    // Verify all 3 concurrent threads exercised real work.
    require(game_ticks.load() >= 1000, "Game thread executed >= 1000 ticks");
    require(desired_submits.load() == 1600, "Bridge thread executed all 1600 desired submits");
    require(shutdown_cycles.load() >= 10, "Bridge thread exercised >= 10 shutdown/re-init cycles");
    require(destroy_calls.load() >= 25, "Teardown thread exercised >= 25 concurrent world destroys");
    require(gEngine.prop_creates.load() > 0 && gEngine.light_creates.load() > 0,
            "Both props and lights were spawned under concurrent stress");

    std::printf(
        "Scene Sandbox multi-thread stress passed (ticks=%llu, submits=%llu, shutdowns=%llu, "
        "destroys=%llu, props=%llu, lights=%llu, deletes=%llu, manifests=%llu).\n",
        static_cast<unsigned long long>(game_ticks.load()),
        static_cast<unsigned long long>(desired_submits.load()),
        static_cast<unsigned long long>(shutdown_cycles.load()),
        static_cast<unsigned long long>(destroy_calls.load()),
        static_cast<unsigned long long>(gEngine.prop_creates.load()),
        static_cast<unsigned long long>(gEngine.light_creates.load()),
        static_cast<unsigned long long>(gEngine.object_deletes.load()),
        static_cast<unsigned long long>(gEngine.manifest_creates.load()));
    return 0;
}
