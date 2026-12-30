// Interactive Map Pieces & Click-to-Mute Map Lamps runtime implementation.
// Self-contained Windows runtime with SEH-isolated engine reads/writes,
// fixed-capacity lock-free/try-lock caches, and strict world-generation guards.

#include "dolly_map_edit_runtime.hpp"
#include "dolly_source_axes.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace dolly::map_edit_runtime {
namespace {

constexpr std::size_t kCacheMask = kMaxObservedObjects - 1;
static_assert((kMaxObservedObjects & kCacheMask) == 0, "kMaxObservedObjects must be power of 2");
constexpr std::size_t kProbeWindow = 16;
constexpr std::uint32_t kStaleFrameWindow = 300;
constexpr double kPi = 3.14159265358979323846;

struct ObservedObject {
    bool occupied = false;
    bool is_light = false;
    void* obj = nullptr;
    void* world_ptr = nullptr;
    std::uint32_t owner = kNoOwner;
    std::uint32_t last_seen_frame = 0;
    std::uint64_t piece_key = 0;
    float orig_pos[3]{};
    float orig_size[3]{};
    float live_mins[3]{};
    float live_maxs[3]{};
};

struct ObservedLamp {
    bool occupied = false;
    std::uintptr_t ent = 0;
    void* scene_light_obj = nullptr;
    void* world_ptr = nullptr;
    std::uint32_t world_generation = 0;
    std::uint32_t last_seen_frame = 0;
    std::uint64_t piece_key = 0;
    float orig_pos[3]{};
    float radius = 256.0f;
};

struct MapBackup {
    bool active = false;
    bool is_light = false;
    std::uint64_t piece_key = 0;
    std::uint32_t uid = 0;
    void* obj = nullptr;
    void* world_ptr = nullptr;
    std::uint32_t world_generation = 0;
    float pivot_pos[3]{};
    float orig_matrix[3][4]{};
    float orig_mins[3]{};
    float orig_maxs[3]{};
    std::uint64_t orig_object_flags = 0;
    std::uint64_t orig_type_flags = 0;
    std::uint8_t orig_render_byte = 0;
    std::uint8_t orig_light_cast_shadows = 0;
    std::uint8_t orig_obj_cast_shadows = 0;
    std::uint8_t orig_light_contrib[3]{};
    // Last applied desired state for change detection.
    bool applied_hidden = false;
    bool applied_transformed = false;
    float applied_pos[3]{};
    float applied_angles[3]{};
    float applied_scale = 1.0f;
};

struct RawObjectRead {
    void* world_ptr = nullptr;
    float matrix[3][4]{};
    float mins[3]{};
    float maxs[3]{};
    bool has_bounds = false;
};

struct BackupSnapshot {
    float matrix[3][4]{};
    float mins[3]{};
    float maxs[3]{};
    bool has_bounds = false;
    std::uint64_t object_flags = 0;
    std::uint64_t type_flags = 0;
    std::uint8_t render_byte = 0;
    std::uint8_t light_cast_shadows = 0;
    std::uint8_t obj_cast_shadows = 0;
    std::uint8_t light_contrib[3]{};
};

// Fixed-capacity static storage (zero heap allocations on hot paths).
std::atomic_flag gCacheLock = ATOMIC_FLAG_INIT;
ObservedObject gObjects[kMaxObservedObjects]{};
ObservedLamp gLamps[kMaxObservedLamps]{};
std::atomic<std::uint32_t> gLatestFrame{0};

std::atomic_flag gSyncLock = ATOMIC_FLAG_INIT;
MapBackup gBackups[map_edit_wire::kMaxEdits]{};
std::atomic<void*> gActiveWorld{nullptr};
std::atomic<std::uint32_t> gActiveWorldGen{0};
std::atomic<std::uint32_t> gAutoWorldGen{0};
std::atomic<std::uint64_t> gStaleSkips{0};

// Wait-free hidden & backed-up object pointer tables (1:1 with gBackups slots).
// Producer hot paths read only these atomics, eliminating any data race on gBackups.
std::atomic<std::uint32_t> gHiddenCount{0};
std::atomic<std::uintptr_t> gHiddenSlots[map_edit_wire::kMaxEdits]{};
std::atomic<std::uint32_t> gBackupCount{0};
std::atomic<std::uintptr_t> gBackupObjs[map_edit_wire::kMaxEdits]{};

// Wait-free exclusion tables for Dolly-owned sandbox objects and hero owners.
std::atomic<std::uint32_t> gExcludedObjCount{0};
std::atomic<std::uintptr_t> gExcludedObjs[kMaxExcludedObjects]{};
std::atomic<std::uint32_t> gExcludedOwnerCount{0};
std::atomic<std::uint32_t> gExcludedOwners[kMaxExcludedOwners]{};

inline bool finite3(const float v[3]) noexcept {
    return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
}

inline std::size_t ptr_hash(void* p) noexcept {
    std::uint64_t x = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(p));
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdULL;
    x ^= x >> 33;
    x *= 0xc4ceb9fe1a85ec53ULL;
    x ^= x >> 33;
    return static_cast<std::size_t>(x);
}

inline bool is_dolly_owned_fast(void* obj) noexcept {
    const std::uint32_t count = gExcludedObjCount.load(std::memory_order_acquire);
    if (!count)
        return false;
    const auto addr = reinterpret_cast<std::uintptr_t>(obj);
    const std::uint32_t n = std::min<std::uint32_t>(count, std::uint32_t(kMaxExcludedObjects));
    for (std::uint32_t i = 0; i < n; ++i)
        if (gExcludedObjs[i].load(std::memory_order_relaxed) == addr)
            return true;
    return false;
}

inline bool is_hero_owner_fast(std::uint32_t owner) noexcept {
    if (owner == 0 || owner == kNoOwner)
        return false;
    const std::uint32_t count = gExcludedOwnerCount.load(std::memory_order_acquire);
    if (!count)
        return false;
    const std::uint32_t n = std::min<std::uint32_t>(count, std::uint32_t(kMaxExcludedOwners));
    for (std::uint32_t i = 0; i < n; ++i)
        if (gExcludedOwners[i].load(std::memory_order_relaxed) == owner)
            return true;
    return false;
}

inline bool valid_pointer(const void* p) noexcept {
    const auto addr = reinterpret_cast<std::uintptr_t>(p);
    return addr >= 0x10000ULL && addr <= 0x7FFFFFFFFFFFULL;
}

// ----- SEH-isolated POD helpers (no C++ destructors in __try frames) --------

bool seh_read_object_info(void* obj, RawObjectRead& out) noexcept {
    if (!valid_pointer(obj))
        return false;
    __try {
        const auto* bytes = static_cast<const unsigned char*>(obj);
        void* world_ptr = *reinterpret_cast<void* const*>(bytes + kObjectWorld);
        if (!valid_pointer(world_ptr))
            return false;
        out.world_ptr = world_ptr;
        std::memcpy(out.matrix, bytes + kObjectPropMatrix, sizeof(out.matrix));
        const auto* bounds_block =
            *reinterpret_cast<const unsigned char* const*>(bytes + kObjectBoundsBlock);
        if (valid_pointer(bounds_block)) {
            std::memcpy(out.mins, bounds_block + kBoundsBlockMins, sizeof(out.mins));
            std::memcpy(out.maxs, bounds_block + kBoundsBlockMaxs, sizeof(out.maxs));
            out.has_bounds = true;
        } else {
            out.has_bounds = false;
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool seh_read_world_ptr(void* obj, void*& out_world) noexcept {
    if (!valid_pointer(obj))
        return false;
    __try {
        const auto* bytes = static_cast<const unsigned char*>(obj);
        out_world = *reinterpret_cast<void* const*>(bytes + kObjectWorld);
        return valid_pointer(out_world);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out_world = nullptr;
        return false;
    }
}

bool seh_capture_backup(void* obj, bool is_light, void* expected_world,
                        BackupSnapshot& out) noexcept {
    if (!valid_pointer(obj))
        return false;
    __try {
        const auto* bytes = static_cast<const unsigned char*>(obj);
        void* live_world = *reinterpret_cast<void* const*>(bytes + kObjectWorld);
        if (live_world != expected_world)
            return false;
        std::memcpy(out.matrix, bytes + kObjectPropMatrix, sizeof(out.matrix));
        const auto* bounds_block =
            *reinterpret_cast<const unsigned char* const*>(bytes + kObjectBoundsBlock);
        if (valid_pointer(bounds_block)) {
            std::memcpy(out.mins, bounds_block + kBoundsBlockMins, sizeof(out.mins));
            std::memcpy(out.maxs, bounds_block + kBoundsBlockMaxs, sizeof(out.maxs));
            out.has_bounds = true;
        } else {
            out.has_bounds = false;
        }
        out.object_flags = *reinterpret_cast<const std::uint64_t*>(bytes + kObjectFlags);
        out.type_flags = *reinterpret_cast<const std::uint64_t*>(bytes + kObjectTypeFlags);
        out.render_byte = bytes[kObjectRenderByte];
        if (is_light) {
            out.light_cast_shadows = bytes[kObjectLightDesc + kLightDescCastShadows];
            out.obj_cast_shadows = bytes[kObjectLightCastShadows];
            out.light_contrib[0] = bytes[kObjectLightDesc + kLightDescContrib0 + 0];
            out.light_contrib[1] = bytes[kObjectLightDesc + kLightDescContrib0 + 1];
            out.light_contrib[2] = bytes[kObjectLightDesc + kLightDescContrib0 + 2];
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool seh_write_matrix_and_bounds(void* obj, void* expected_world, const float matrix[3][4],
                                 const float mins[3], const float maxs[3], bool write_bounds,
                                 void* scene, SetBoundsFn set_bounds,
                                 BoundsRefreshFn bounds_refresh) noexcept {
    if (!valid_pointer(obj))
        return false;
    __try {
        auto* bytes = static_cast<unsigned char*>(obj);
        if (*reinterpret_cast<void* const*>(bytes + kObjectWorld) != expected_world)
            return false;
        std::memcpy(bytes + kObjectPropMatrix, matrix, sizeof(float) * 12);
        if (bounds_refresh)
            bounds_refresh(obj);
        if (write_bounds && set_bounds)
            set_bounds(scene, obj, mins, maxs);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool seh_apply_visibility(void* obj, void* expected_world, bool is_light, bool hidden,
                          std::uint64_t orig_object_flags, std::uint64_t orig_type_flags,
                          std::uint8_t orig_render_byte, std::uint8_t orig_light_cast_shadows,
                          std::uint8_t orig_obj_cast_shadows,
                          const std::uint8_t orig_light_contrib[3], void* scene,
                          SyncFlagsFn sync_flags) noexcept {
    if (!valid_pointer(obj))
        return false;
    __try {
        auto* bytes = static_cast<unsigned char*>(obj);
        if (*reinterpret_cast<void* const*>(bytes + kObjectWorld) != expected_world)
            return false;
        if (hidden) {
            // Use universal CSceneObject visibility bits (+0x90, +0xB2) for both
            // props and map lights so CSceneBarnLightObject (+0x110 desc) and
            // smaller CSceneObject subclasses are never corrupted past +0x100.
            bytes[kObjectRenderByte] = std::uint8_t(orig_render_byte | kObjectRenderHiddenBit);
            *reinterpret_cast<std::uint64_t*>(bytes + kObjectFlags) =
                orig_object_flags & ~kObjectFlagVisible;
        } else {
            bytes[kObjectRenderByte] = orig_render_byte;
            *reinterpret_cast<std::uint64_t*>(bytes + kObjectFlags) = orig_object_flags;
            *reinterpret_cast<std::uint64_t*>(bytes + kObjectTypeFlags) = orig_type_flags;
        }
        (void)is_light;
        (void)orig_light_cast_shadows;
        (void)orig_obj_cast_shadows;
        (void)orig_light_contrib;
        if (sync_flags)
            sync_flags(scene, obj);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool seh_restore_backup_raw(const MapBackup& b, void* expected_world, void* scene,
                            SyncFlagsFn sync_flags, SetBoundsFn set_bounds,
                            BoundsRefreshFn bounds_refresh) noexcept {
    if (!b.active || !valid_pointer(b.obj))
        return false;
    __try {
        auto* bytes = static_cast<unsigned char*>(b.obj);
        if (*reinterpret_cast<void* const*>(bytes + kObjectWorld) != expected_world)
            return false;
        if (!b.is_light)
            std::memcpy(bytes + kObjectPropMatrix, b.orig_matrix, sizeof(b.orig_matrix));
        *reinterpret_cast<std::uint64_t*>(bytes + kObjectFlags) = b.orig_object_flags;
        *reinterpret_cast<std::uint64_t*>(bytes + kObjectTypeFlags) = b.orig_type_flags;
        bytes[kObjectRenderByte] = b.orig_render_byte;
        if (!b.is_light) {
            if (bounds_refresh)
                bounds_refresh(b.obj);
            if (set_bounds)
                set_bounds(scene, b.obj, b.orig_mins, b.orig_maxs);
        }
        if (sync_flags)
            sync_flags(scene, b.obj);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void recount_hidden_slots() noexcept {
    std::uint32_t count = 0;
    for (std::size_t i = 0; i < map_edit_wire::kMaxEdits; ++i)
        if (gHiddenSlots[i].load(std::memory_order_relaxed) != 0)
            ++count;
    gHiddenCount.store(count, std::memory_order_release);
}

void set_hidden_slot(std::size_t index, void* obj) noexcept {
    if (index >= map_edit_wire::kMaxEdits)
        return;
    gHiddenSlots[index].store(reinterpret_cast<std::uintptr_t>(obj), std::memory_order_release);
    recount_hidden_slots();
}

void clear_all_hidden_slots() noexcept {
    for (std::size_t i = 0; i < map_edit_wire::kMaxEdits; ++i)
        gHiddenSlots[i].store(0, std::memory_order_release);
    gHiddenCount.store(0, std::memory_order_release);
}

void set_backup_slot_obj(std::size_t index, void* obj) noexcept {
    if (index >= map_edit_wire::kMaxEdits)
        return;
    gBackupObjs[index].store(reinterpret_cast<std::uintptr_t>(obj), std::memory_order_release);
    std::uint32_t count = 0;
    for (std::size_t i = 0; i < map_edit_wire::kMaxEdits; ++i)
        if (gBackupObjs[i].load(std::memory_order_relaxed) != 0)
            ++count;
    gBackupCount.store(count, std::memory_order_release);
}

void clear_all_backup_slots() noexcept {
    for (std::size_t i = 0; i < map_edit_wire::kMaxEdits; ++i)
        gBackupObjs[i].store(0, std::memory_order_release);
    gBackupCount.store(0, std::memory_order_release);
}

void clear_world_caches_locked(void* keep_world) noexcept {
    for (auto& o : gObjects)
        if (o.occupied && (!keep_world || o.world_ptr != keep_world))
            o = ObservedObject{};
    for (auto& l : gLamps)
        if (l.occupied && (!keep_world || l.world_ptr != keep_world))
            l = ObservedLamp{};
}

bool is_backed_up_obj(void* obj) noexcept {
    if (!obj || gBackupCount.load(std::memory_order_acquire) == 0)
        return false;
    const auto needle = reinterpret_cast<std::uintptr_t>(obj);
    for (std::size_t i = 0; i < map_edit_wire::kMaxEdits; ++i)
        if (gBackupObjs[i].load(std::memory_order_acquire) == needle)
            return true;
    return false;
}

void drop_all_backups_no_write() noexcept {
    for (auto& b : gBackups)
        b = MapBackup{};
    clear_all_backup_slots();
    clear_all_hidden_slots();
}

void update_cached_live_bounds(void* obj, const float mins[3], const float maxs[3]) noexcept {
    if (!obj)
        return;
    while (gCacheLock.test_and_set(std::memory_order_acquire)) {
    }
    const std::size_t base = ptr_hash(obj) & kCacheMask;
    for (std::size_t step = 0; step < kProbeWindow; ++step) {
        auto& slot = gObjects[(base + step) & kCacheMask];
        if (slot.occupied && slot.obj == obj) {
            for (int a = 0; a < 3; ++a) {
                slot.live_mins[a] = mins[a];
                slot.live_maxs[a] = maxs[a];
            }
            break;
        }
    }
    gCacheLock.clear(std::memory_order_release);
}

bool project_world_point(const float world_pt[3], const float cam_pos[3],
                         const dolly::SourceAxes& axes, float tan_x, float tan_y,
                         float viewport_w, float viewport_h, float& out_sx, float& out_sy,
                         float& out_dist) noexcept {
    const double dx = double(world_pt[0]) - double(cam_pos[0]);
    const double dy = double(world_pt[1]) - double(cam_pos[1]);
    const double dz = double(world_pt[2]) - double(cam_pos[2]);
    const double depth = dx * axes.forward[0] + dy * axes.forward[1] + dz * axes.forward[2];
    if (depth <= 1.0)
        return false;
    const double rx = dx * axes.right[0] + dy * axes.right[1] + dz * axes.right[2];
    const double uy = dx * axes.up[0] + dy * axes.up[1] + dz * axes.up[2];
    const double ndc_x = rx / (depth * double(tan_x));
    const double ndc_y = uy / (depth * double(tan_y));
    if (!std::isfinite(ndc_x) || !std::isfinite(ndc_y))
        return false;
    out_sx = float((ndc_x * 0.5 + 0.5) * double(viewport_w));
    out_sy = float((0.5 - ndc_y * 0.5) * double(viewport_h));
    out_dist = float(std::sqrt(dx * dx + dy * dy + dz * dz));
    return true;
}

bool ray_aabb_hit(const float origin[3], const float dir[3], const float mins[3],
                  const float maxs[3], float& out_t) noexcept {
    float tmin = 0.0f;
    float tmax = 1.0e12f;
    for (int a = 0; a < 3; ++a) {
        if (std::abs(dir[a]) < 1e-7f) {
            if (origin[a] < mins[a] || origin[a] > maxs[a])
                return false;
        } else {
            const float inv = 1.0f / dir[a];
            float t0 = (mins[a] - origin[a]) * inv;
            float t1 = (maxs[a] - origin[a]) * inv;
            if (t0 > t1)
                std::swap(t0, t1);
            tmin = std::max(tmin, t0);
            tmax = std::min(tmax, t1);
            if (tmax < tmin)
                return false;
        }
    }
    if (tmax < 0.0f)
        return false;
    out_t = tmin > 0.0f ? tmin : tmax;
    return std::isfinite(out_t);
}

bool aabb_contains_padded(const float mins[3], const float maxs[3], const float pt[3],
                          float pad) noexcept {
    for (int a = 0; a < 3; ++a)
        if (pt[a] < mins[a] - pad || pt[a] > maxs[a] + pad)
            return false;
    return true;
}

float aabb_volume_metric(const float mins[3], const float maxs[3]) noexcept {
    const float sx = std::max(0.0f, maxs[0] - mins[0]) + 1.0f;
    const float sy = std::max(0.0f, maxs[1] - mins[1]) + 1.0f;
    const float sz = std::max(0.0f, maxs[2] - mins[2]) + 1.0f;
    return sx * sy * sz;
}

float aabb_diag(const float mins[3], const float maxs[3]) noexcept {
    const float dx = maxs[0] - mins[0];
    const float dy = maxs[1] - mins[1];
    const float dz = maxs[2] - mins[2];
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

bool row_has_effect(const map_edit_wire::Row& r) noexcept {
    return r.hidden || r.transformed;
}

bool row_matches_applied(const MapBackup& b, const map_edit_wire::Row& r) noexcept {
    if (b.applied_hidden != r.hidden || b.applied_transformed != r.transformed)
        return false;
    if (!r.transformed)
        return true;
    for (int a = 0; a < 3; ++a) {
        if (std::abs(b.applied_pos[a] - r.pos[a]) > 1e-4f ||
            std::abs(b.applied_angles[a] - r.angles[a]) > 1e-4f)
            return false;
    }
    return std::abs(b.applied_scale - r.scale) <= 1e-4f;
}

struct MatchResult {
    void* obj = nullptr;
    bool is_light = false;
    float pivot_pos[3]{};
};

// Finds a live observed object in `world` by exact piece_key or <= 4 HU
// position + size tolerance fallback.
bool find_observed_for_row(const map_edit_wire::Row& row, void* world,
                           std::uint32_t world_generation, MatchResult& out) noexcept {
    const bool want_light = (row.kind == map_edit_wire::kKindLamp);
    while (gCacheLock.test_and_set(std::memory_order_acquire)) {
    }
    struct Unlock {
        ~Unlock() { gCacheLock.clear(std::memory_order_release); }
    } unlock;

    // 1. If lamp, check ObservedLamp table first (exact key, then <= 4 HU).
    if (want_light) {
        const ObservedLamp* best_lamp = nullptr;
        float best_d2 = kRematchPosToleranceHU * kRematchPosToleranceHU + 1e-3f;
        for (const auto& l : gLamps) {
            if (!l.occupied || !l.scene_light_obj)
                continue;
            if (!l.world_ptr || l.world_ptr != world)
                continue;
            if (l.world_generation != 0u && l.world_generation != world_generation)
                continue;
            if (is_dolly_owned_fast(l.scene_light_obj))
                continue;
            if (l.piece_key == row.piece_key) {
                best_lamp = &l;
                break;
            }
            const float dx = l.orig_pos[0] - row.orig_pos[0];
            const float dy = l.orig_pos[1] - row.orig_pos[1];
            const float dz = l.orig_pos[2] - row.orig_pos[2];
            const float d2 = dx * dx + dy * dy + dz * dz;
            if (d2 <= best_d2 && std::abs(l.radius - row.orig_size[0]) <= 8.0f) {
                best_d2 = d2;
                best_lamp = &l;
            }
        }
        if (best_lamp) {
            out.obj = best_lamp->scene_light_obj;
            out.is_light = true;
            for (int a = 0; a < 3; ++a)
                out.pivot_pos[a] = best_lamp->orig_pos[a];
            return true;
        }
    }

    // 2. Search MapSceneCache (exact key first, then <= 4 HU pos + size match).
    const ObservedObject* best_obj = nullptr;
    float best_d2 = kRematchPosToleranceHU * kRematchPosToleranceHU + 1e-3f;
    for (const auto& o : gObjects) {
        if (!o.occupied || o.world_ptr != world || o.is_light != want_light)
            continue;
        if (is_dolly_owned_fast(o.obj) || is_hero_owner_fast(o.owner))
            continue;
        if (o.piece_key == row.piece_key) {
            best_obj = &o;
            break;
        }
        const float dx = o.orig_pos[0] - row.orig_pos[0];
        const float dy = o.orig_pos[1] - row.orig_pos[1];
        const float dz = o.orig_pos[2] - row.orig_pos[2];
        const float d2 = dx * dx + dy * dy + dz * dz;
        if (d2 <= best_d2 &&
            std::abs(o.orig_size[0] - row.orig_size[0]) <= kRematchSizeToleranceHU &&
            std::abs(o.orig_size[1] - row.orig_size[1]) <= kRematchSizeToleranceHU &&
            std::abs(o.orig_size[2] - row.orig_size[2]) <= kRematchSizeToleranceHU) {
            best_d2 = d2;
            best_obj = &o;
        }
    }
    if (!best_obj)
        return false;
    out.obj = best_obj->obj;
    out.is_light = best_obj->is_light;
    for (int a = 0; a < 3; ++a)
        out.pivot_pos[a] = best_obj->orig_pos[a];
    return true;
}

} // namespace

void compose_piece_transform(const float orig_matrix[3][4], const float pivot_pos[3],
                             const float target_pos[3], const float delta_angles[3], float scale,
                             const float orig_mins[3], const float orig_maxs[3],
                             float out_matrix[3][4], float out_mins[3],
                             float out_maxs[3]) noexcept {
    const float s = std::clamp(std::isfinite(scale) ? scale : 1.0f, 0.05f, 20.0f);
    const auto axes = dolly::source_axes(
        std::isfinite(delta_angles[0]) ? double(delta_angles[0]) : 0.0,
        std::isfinite(delta_angles[1]) ? double(delta_angles[1]) : 0.0,
        std::isfinite(delta_angles[2]) ? double(delta_angles[2]) : 0.0);
    // Rotation columns: forward (+X), left (+Y = -right), up (+Z).
    const double R[3][3] = {
        {axes.forward[0], -axes.right[0], axes.up[0]},
        {axes.forward[1], -axes.right[1], axes.up[1]},
        {axes.forward[2], -axes.right[2], axes.up[2]},
    };

    // R_new = s * R_delta * R_orig
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            const double sum = R[r][0] * double(orig_matrix[0][c]) +
                               R[r][1] * double(orig_matrix[1][c]) +
                               R[r][2] * double(orig_matrix[2][c]);
            out_matrix[r][c] = float(double(s) * sum);
        }
    }

    // t_new = s * R_delta * (t_orig - pivot_pos) + target_pos
    const double dt[3] = {
        double(orig_matrix[0][3]) - double(pivot_pos[0]),
        double(orig_matrix[1][3]) - double(pivot_pos[1]),
        double(orig_matrix[2][3]) - double(pivot_pos[2]),
    };
    for (int r = 0; r < 3; ++r) {
        const double rot = R[r][0] * dt[0] + R[r][1] * dt[1] + R[r][2] * dt[2];
        out_matrix[r][3] = float(double(s) * rot + double(target_pos[r]));
    }

    // Transform the 8 corners of orig_mins..orig_maxs around pivot_pos.
    float lo[3]{1.0e30f, 1.0e30f, 1.0e30f};
    float hi[3]{-1.0e30f, -1.0e30f, -1.0e30f};
    for (int mask = 0; mask < 8; ++mask) {
        const double corner[3] = {
            double((mask & 1) ? orig_maxs[0] : orig_mins[0]) - double(pivot_pos[0]),
            double((mask & 2) ? orig_maxs[1] : orig_mins[1]) - double(pivot_pos[1]),
            double((mask & 4) ? orig_maxs[2] : orig_mins[2]) - double(pivot_pos[2]),
        };
        for (int r = 0; r < 3; ++r) {
            const float w =
                float(double(s) * (R[r][0] * corner[0] + R[r][1] * corner[1] + R[r][2] * corner[2]) +
                      double(target_pos[r]));
            if (w < lo[r])
                lo[r] = w;
            if (w > hi[r])
                hi[r] = w;
        }
    }
    for (int a = 0; a < 3; ++a) {
        out_mins[a] = std::isfinite(lo[a]) ? lo[a] : orig_mins[a];
        out_maxs[a] = std::isfinite(hi[a]) ? hi[a] : orig_maxs[a];
    }
}

void observe_scene_object(void* obj, std::uint32_t owner, std::uint32_t frame) noexcept {
    if (!valid_pointer(obj))
        return;
    if (is_dolly_owned_fast(obj) || is_hero_owner_fast(owner))
        return;
    if (frame > gLatestFrame.load(std::memory_order_relaxed))
        gLatestFrame.store(frame, std::memory_order_relaxed);

    // Non-blocking try-lock: producer hot path NEVER stalls on UI/sync threads.
    if (gCacheLock.test_and_set(std::memory_order_acquire))
        return;
    struct Unlock {
        ~Unlock() { gCacheLock.clear(std::memory_order_release); }
    } unlock;

    RawObjectRead raw{};
    if (!seh_read_object_info(obj, raw) || !raw.has_bounds)
        return;
    if (!finite3(raw.mins) || !finite3(raw.maxs))
        return;
    for (int a = 0; a < 3; ++a)
        if (raw.mins[a] > raw.maxs[a])
            return;
    const float diag = aabb_diag(raw.mins, raw.maxs);
    if (!std::isfinite(diag) || diag < 1.0f)
        return;

    const std::size_t base = ptr_hash(obj) & kCacheMask;
    std::size_t empty_slot = kMaxObservedObjects;
    std::size_t evict_slot = kMaxObservedObjects;
    std::uint32_t oldest_frame = 0xFFFFFFFFu;

    for (std::size_t step = 0; step < kProbeWindow; ++step) {
        const std::size_t idx = (base + step) & kCacheMask;
        auto& slot = gObjects[idx];
        if (slot.occupied && slot.obj == obj && slot.world_ptr == raw.world_ptr) {
            // Preserve original position, size, and piece_key; refresh frame & live AABB.
            slot.owner = owner;
            slot.last_seen_frame = frame;
            for (int a = 0; a < 3; ++a) {
                slot.live_mins[a] = raw.mins[a];
                slot.live_maxs[a] = raw.maxs[a];
            }
            return;
        }
        if (!slot.occupied) {
            if (empty_slot == kMaxObservedObjects)
                empty_slot = idx;
        } else if (!is_backed_up_obj(slot.obj) && slot.last_seen_frame < oldest_frame) {
            oldest_frame = slot.last_seen_frame;
            evict_slot = idx;
        }
    }

    const std::size_t target_idx =
        (empty_slot != kMaxObservedObjects) ? empty_slot : evict_slot;
    if (target_idx == kMaxObservedObjects)
        return;

    const float mat_pos[3] = {raw.matrix[0][3], raw.matrix[1][3], raw.matrix[2][3]};
    const float center[3] = {
        0.5f * (raw.mins[0] + raw.maxs[0]),
        0.5f * (raw.mins[1] + raw.maxs[1]),
        0.5f * (raw.mins[2] + raw.maxs[2]),
    };
    const float mat_mag = std::sqrt(mat_pos[0] * mat_pos[0] + mat_pos[1] * mat_pos[1] +
                                    mat_pos[2] * mat_pos[2]);
    const float ctr_mag =
        std::sqrt(center[0] * center[0] + center[1] * center[1] + center[2] * center[2]);
    const bool use_center = !finite3(mat_pos) || (mat_mag < 0.01f && ctr_mag > 1.0f);

    ObservedObject entry{};
    entry.occupied = true;
    entry.is_light = false;
    entry.obj = obj;
    entry.world_ptr = raw.world_ptr;
    entry.owner = owner;
    entry.last_seen_frame = frame;
    for (int a = 0; a < 3; ++a) {
        entry.orig_pos[a] = use_center ? center[a] : mat_pos[a];
        entry.orig_size[a] = raw.maxs[a] - raw.mins[a];
        entry.live_mins[a] = raw.mins[a];
        entry.live_maxs[a] = raw.maxs[a];
    }
    entry.piece_key =
        map_edit_wire::make_piece_key(map_edit_wire::kKindPiece, entry.orig_pos, entry.orig_size);
    gObjects[target_idx] = entry;
}

void observe_lamp_entity(std::uintptr_t ent, const float pos[3], float radius,
                         void* scene_light_obj, void* world_ptr,
                         std::uint32_t frame) noexcept {
    if (!ent && !valid_pointer(scene_light_obj))
        return;
    if (!pos || !finite3(pos))
        return;
    if (scene_light_obj && is_dolly_owned_fast(scene_light_obj))
        return;
    const float rad = (std::isfinite(radius) && radius > 1.0f) ? std::min(radius, 16384.0f) : 256.0f;

    void* resolved_world = world_ptr;
    if (!resolved_world && valid_pointer(scene_light_obj))
        seh_read_world_ptr(scene_light_obj, resolved_world);
    if (!resolved_world)
        resolved_world = gActiveWorld.load(std::memory_order_acquire);
    if (!resolved_world)
        return;
    const std::uint32_t world_gen = gActiveWorldGen.load(std::memory_order_acquire);
    const std::uint32_t f = frame ? frame : gLatestFrame.load(std::memory_order_relaxed);

    if (gCacheLock.test_and_set(std::memory_order_acquire))
        return;
    struct Unlock {
        ~Unlock() { gCacheLock.clear(std::memory_order_release); }
    } unlock;
    void* cur_world = gActiveWorld.load(std::memory_order_acquire);
    if (cur_world && cur_world != resolved_world)
        return;

    std::size_t empty_idx = kMaxObservedLamps;
    std::size_t oldest_idx = 0;
    std::uint32_t oldest_frame = 0xFFFFFFFFu;

    for (std::size_t i = 0; i < kMaxObservedLamps; ++i) {
        auto& slot = gLamps[i];
        if (slot.occupied &&
            ((ent != 0 && slot.ent == ent) ||
             (scene_light_obj != nullptr && slot.scene_light_obj == scene_light_obj)) &&
            slot.world_ptr == resolved_world) {
            slot.last_seen_frame = f;
            slot.world_generation = world_gen;
            if (scene_light_obj)
                slot.scene_light_obj = scene_light_obj;
            return;
        }
        if (!slot.occupied) {
            if (empty_idx == kMaxObservedLamps)
                empty_idx = i;
        } else if (slot.last_seen_frame < oldest_frame) {
            oldest_frame = slot.last_seen_frame;
            oldest_idx = i;
        }
    }

    const std::size_t target = (empty_idx != kMaxObservedLamps) ? empty_idx : oldest_idx;
    ObservedLamp lamp{};
    lamp.occupied = true;
    lamp.ent = ent;
    lamp.scene_light_obj = scene_light_obj;
    lamp.world_ptr = resolved_world;
    lamp.world_generation = world_gen;
    lamp.last_seen_frame = f;
    for (int a = 0; a < 3; ++a)
        lamp.orig_pos[a] = pos[a];
    lamp.radius = rad;
    const float sz[3] = {rad, rad, rad};
    lamp.piece_key = map_edit_wire::make_piece_key(map_edit_wire::kKindLamp, pos, sz);
    gLamps[target] = lamp;
}

bool is_object_hidden(void* obj) noexcept {
    if (!obj)
        return false;
    if (gHiddenCount.load(std::memory_order_acquire) == 0)
        return false;
    const auto addr = reinterpret_cast<std::uintptr_t>(obj);
    for (std::size_t i = 0; i < map_edit_wire::kMaxEdits; ++i)
        if (gHiddenSlots[i].load(std::memory_order_relaxed) == addr)
            return true;
    return false;
}

void set_dolly_owned_objects(void* const* objects, std::size_t count) noexcept {
    const std::uint32_t n =
        objects ? std::uint32_t(std::min<std::size_t>(count, kMaxExcludedObjects)) : 0u;
    for (std::uint32_t i = 0; i < n; ++i)
        gExcludedObjs[i].store(reinterpret_cast<std::uintptr_t>(objects[i]),
                               std::memory_order_relaxed);
    for (std::uint32_t i = n; i < kMaxExcludedObjects; ++i)
        gExcludedObjs[i].store(0, std::memory_order_relaxed);
    gExcludedObjCount.store(n, std::memory_order_release);
}

void set_hero_owner_handles(const std::uint32_t* handles, std::size_t count) noexcept {
    const std::uint32_t n =
        handles ? std::uint32_t(std::min<std::size_t>(count, kMaxExcludedOwners)) : 0u;
    for (std::uint32_t i = 0; i < n; ++i)
        gExcludedOwners[i].store(handles[i], std::memory_order_relaxed);
    for (std::uint32_t i = n; i < kMaxExcludedOwners; ++i)
        gExcludedOwners[i].store(0, std::memory_order_relaxed);
    gExcludedOwnerCount.store(n, std::memory_order_release);
}

bool pick_piece_ray(const float ray_origin[3], const float ray_dir[3], bool depth_hit_valid,
                    const float depth_hit_world[3], PickedCandidate& out_candidate) noexcept {
    out_candidate = PickedCandidate{};
    if (!ray_origin || !ray_dir || !finite3(ray_origin) || !finite3(ray_dir))
        return false;
    const float dir_len = std::sqrt(ray_dir[0] * ray_dir[0] + ray_dir[1] * ray_dir[1] +
                                    ray_dir[2] * ray_dir[2]);
    if (!(dir_len > 1e-6f))
        return false;
    const float ndir[3] = {ray_dir[0] / dir_len, ray_dir[1] / dir_len, ray_dir[2] / dir_len};
    const bool use_depth = depth_hit_valid && depth_hit_world && finite3(depth_hit_world);
    void* active_world = gActiveWorld.load(std::memory_order_acquire);
    const std::uint32_t latest_frame = gLatestFrame.load(std::memory_order_relaxed);

    while (gCacheLock.test_and_set(std::memory_order_acquire)) {
    }
    struct Unlock {
        ~Unlock() { gCacheLock.clear(std::memory_order_release); }
    } unlock;

    bool found_depth = false;
    float best_depth_vol = 1.0e30f;
    float best_depth_ctr_d2 = 1.0e30f;
    ObservedObject best_depth_obj{};
    float best_depth_dist = 0.0f;

    bool found_ray = false;
    float best_ray_t = 1.0e30f;
    float best_ray_vol = 1.0e30f;
    ObservedObject best_ray_obj{};

    for (const auto& o : gObjects) {
        if (!o.occupied || o.is_light)
            continue;
        if (active_world && o.world_ptr != active_world)
            continue;
        if (latest_frame > kStaleFrameWindow && o.last_seen_frame + kStaleFrameWindow < latest_frame)
            continue;
        if (is_dolly_owned_fast(o.obj) || is_hero_owner_fast(o.owner))
            continue;
        const float diag = aabb_diag(o.live_mins, o.live_maxs);
        if (!std::isfinite(diag) || diag < 1.0f || diag > kMaxPickableHullDiag)
            continue;

        const float vol = aabb_volume_metric(o.live_mins, o.live_maxs);

        if (use_depth && aabb_contains_padded(o.live_mins, o.live_maxs, depth_hit_world, kDepthHitPadHU)) {
            const float cx = 0.5f * (o.live_mins[0] + o.live_maxs[0]);
            const float cy = 0.5f * (o.live_mins[1] + o.live_maxs[1]);
            const float cz = 0.5f * (o.live_mins[2] + o.live_maxs[2]);
            const float dx = depth_hit_world[0] - cx;
            const float dy = depth_hit_world[1] - cy;
            const float dz = depth_hit_world[2] - cz;
            const float ctr_d2 = dx * dx + dy * dy + dz * dz;
            if (!found_depth || vol < best_depth_vol * 0.999f ||
                (std::abs(vol - best_depth_vol) <= best_depth_vol * 0.001f &&
                 ctr_d2 < best_depth_ctr_d2)) {
                found_depth = true;
                best_depth_vol = vol;
                best_depth_ctr_d2 = ctr_d2;
                best_depth_obj = o;
                const float ox = depth_hit_world[0] - ray_origin[0];
                const float oy = depth_hit_world[1] - ray_origin[1];
                const float oz = depth_hit_world[2] - ray_origin[2];
                best_depth_dist = std::sqrt(ox * ox + oy * oy + oz * oz);
            }
        }

        float hit_t = 0.0f;
        if (ray_aabb_hit(ray_origin, ndir, o.live_mins, o.live_maxs, hit_t)) {
            const bool closer = !found_ray || (hit_t + 2.0f < best_ray_t) ||
                                (std::abs(hit_t - best_ray_t) <= 2.0f && vol < best_ray_vol);
            if (closer) {
                found_ray = true;
                best_ray_t = hit_t;
                best_ray_vol = vol;
                best_ray_obj = o;
            }
        }
    }

    const ObservedObject* winner = nullptr;
    float winner_dist = 0.0f;
    if (found_depth) {
        winner = &best_depth_obj;
        winner_dist = best_depth_dist;
    } else if (found_ray) {
        winner = &best_ray_obj;
        winner_dist = best_ray_t;
    } else {
        return false;
    }

    out_candidate.piece_key = winner->piece_key;
    out_candidate.kind = map_edit_wire::kKindPiece;
    out_candidate.is_light = false;
    out_candidate.scene_object = winner->obj;
    out_candidate.entity_ptr = 0;
    for (int a = 0; a < 3; ++a) {
        out_candidate.orig_pos[a] = winner->orig_pos[a];
        out_candidate.orig_size[a] = winner->orig_size[a];
        out_candidate.mins[a] = winner->live_mins[a];
        out_candidate.maxs[a] = winner->live_maxs[a];
    }
    out_candidate.hit_distance = winner_dist;
    return true;
}

std::size_t snapshot_visible_lamps(const float cam_pos[3], const float cam_angles[3],
                                   float horizontal_fov_deg, float viewport_w, float viewport_h,
                                   float max_dist, VisibleLamp* out_lamps,
                                   std::size_t capacity) noexcept {
    if (!cam_pos || !cam_angles || !out_lamps || !capacity || !finite3(cam_pos) ||
        !finite3(cam_angles) || !(viewport_w > 1.0f) || !(viewport_h > 1.0f))
        return 0;
    const float fov = std::clamp(std::isfinite(horizontal_fov_deg) ? horizontal_fov_deg : 90.0f,
                                 5.0f, 175.0f);
    const float tan_x = float(std::tan(double(fov) * kPi / 360.0));
    const float tan_y = tan_x * (viewport_h / viewport_w);
    const auto axes = dolly::source_axes(cam_angles[0], cam_angles[1], cam_angles[2]);
    const float dist_limit = (std::isfinite(max_dist) && max_dist > 1.0f) ? max_dist : 4096.0f;
    void* active_world = gActiveWorld.load(std::memory_order_acquire);

    // Collect muted lamp keys without nesting locks.
    std::uint64_t muted_keys[map_edit_wire::kMaxEdits]{};
    std::size_t muted_count = 0;
    if (!gSyncLock.test_and_set(std::memory_order_acquire)) {
        for (const auto& b : gBackups)
            if (b.active && b.is_light && b.applied_hidden && muted_count < map_edit_wire::kMaxEdits)
                muted_keys[muted_count++] = b.piece_key;
        gSyncLock.clear(std::memory_order_release);
    }

    auto is_key_muted = [&](std::uint64_t key) noexcept {
        for (std::size_t i = 0; i < muted_count; ++i)
            if (muted_keys[i] == key)
                return true;
        return false;
    };

    VisibleLamp scratch[kMaxObservedLamps]{};
    std::size_t count = 0;

    while (gCacheLock.test_and_set(std::memory_order_acquire)) {
    }
    for (const auto& l : gLamps) {
        if (!l.occupied)
            continue;
        if (active_world && l.world_ptr && l.world_ptr != active_world)
            continue;
        float sx = 0.0f, sy = 0.0f, dist = 0.0f;
        if (!project_world_point(l.orig_pos, cam_pos, axes, tan_x, tan_y, viewport_w, viewport_h,
                                 sx, sy, dist))
            continue;
        if (dist > dist_limit)
            continue;
        if (sx < -64.0f || sx > viewport_w + 64.0f || sy < -64.0f || sy > viewport_h + 64.0f)
            continue;
        if (count >= kMaxObservedLamps)
            break;
        VisibleLamp& dst = scratch[count++];
        dst.piece_key = l.piece_key;
        dst.entity_ptr = l.ent;
        dst.scene_light_obj = l.scene_light_obj;
        for (int a = 0; a < 3; ++a)
            dst.pos[a] = l.orig_pos[a];
        dst.radius = l.radius;
        dst.screen_x = sx;
        dst.screen_y = sy;
        dst.distance = dist;
        dst.muted = is_key_muted(l.piece_key) || is_object_hidden(l.scene_light_obj);
    }
    gCacheLock.clear(std::memory_order_release);

    std::sort(scratch, scratch + count, [](const VisibleLamp& a, const VisibleLamp& b) noexcept {
        return a.distance < b.distance;
    });
    const std::size_t out_n = std::min(count, capacity);
    for (std::size_t i = 0; i < out_n; ++i)
        out_lamps[i] = scratch[i];
    return out_n;
}

bool pick_lamp_screen(float cursor_x, float cursor_y, float pick_radius_px,
                      const float cam_pos[3], const float cam_angles[3],
                      float horizontal_fov_deg, float viewport_w, float viewport_h,
                      VisibleLamp& out_lamp) noexcept {
    out_lamp = VisibleLamp{};
    if (!std::isfinite(cursor_x) || !std::isfinite(cursor_y) || !std::isfinite(pick_radius_px) ||
        pick_radius_px <= 0.0f)
        return false;
    VisibleLamp visible[kMaxObservedLamps]{};
    const std::size_t n = snapshot_visible_lamps(cam_pos, cam_angles, horizontal_fov_deg,
                                                 viewport_w, viewport_h, 8192.0f, visible,
                                                 kMaxObservedLamps);
    if (!n)
        return false;
    const float r2_max = pick_radius_px * pick_radius_px;
    bool found = false;
    float best_px2 = r2_max + 1.0f;
    float best_dist = 1.0e30f;
    for (std::size_t i = 0; i < n; ++i) {
        const float dx = visible[i].screen_x - cursor_x;
        const float dy = visible[i].screen_y - cursor_y;
        const float px2 = dx * dx + dy * dy;
        if (px2 > r2_max)
            continue;
        if (!found || px2 + 4.0f < best_px2 ||
            (std::abs(px2 - best_px2) <= 4.0f && visible[i].distance < best_dist)) {
            found = true;
            best_px2 = px2;
            best_dist = visible[i].distance;
            out_lamp = visible[i];
        }
    }
    return found;
}

void sync_desired_with_generation(const map_edit_wire::Config* desired, void* world,
                                  std::uint32_t world_generation, void* scene,
                                  SyncFlagsFn sync_flags, SetBoundsFn set_bounds,
                                  BoundsRefreshFn bounds_refresh) noexcept {
    while (gSyncLock.test_and_set(std::memory_order_acquire)) {
    }
    struct Unlock {
        ~Unlock() { gSyncLock.clear(std::memory_order_release); }
    } unlock;

    void* prev_world = gActiveWorld.load(std::memory_order_acquire);
    const std::uint32_t prev_gen = gActiveWorldGen.load(std::memory_order_acquire);

    // World pointer or generation changed: NEVER touch old-world pointers.
    if (!world || world != prev_world || world_generation != prev_gen) {
        drop_all_backups_no_write();
        while (gCacheLock.test_and_set(std::memory_order_acquire)) {
        }
        clear_world_caches_locked(world);
        gCacheLock.clear(std::memory_order_release);
        gActiveWorld.store(world, std::memory_order_release);
        gActiveWorldGen.store(world_generation, std::memory_order_release);
        if (!world)
            return;
    }

    const std::uint32_t desired_count =
        desired ? std::min<std::uint32_t>(desired->count, std::uint32_t(map_edit_wire::kMaxEdits))
                : 0u;

    auto find_desired_row = [&](std::uint64_t piece_key) noexcept -> const map_edit_wire::Row* {
        if (!desired)
            return nullptr;
        for (std::uint32_t i = 0; i < desired_count; ++i)
            if (desired->rows[i].piece_key == piece_key)
                return &desired->rows[i];
        return nullptr;
    };

    // Pass 1: Restore and release any backup whose row was removed or reset.
    for (std::size_t i = 0; i < map_edit_wire::kMaxEdits; ++i) {
        auto& b = gBackups[i];
        if (!b.active)
            continue;
        if (b.world_ptr != world || b.world_generation != world_generation) {
            // Defensive stale-world guard: drop without writing.
            gStaleSkips.fetch_add(1, std::memory_order_relaxed);
            b = MapBackup{};
            set_hidden_slot(i, nullptr);
            continue;
        }
        const auto* row = find_desired_row(b.piece_key);
        if (!row || !row_has_effect(*row)) {
            seh_restore_backup_raw(b, world, scene, sync_flags, set_bounds, bounds_refresh);
            update_cached_live_bounds(b.obj, b.orig_mins, b.orig_maxs);
            b = MapBackup{};
            set_hidden_slot(i, nullptr);
        }
    }

    if (!desired || desired_count == 0)
        return;

    // Pass 2: Match, backup-before-mutate, and apply every active desired row.
    for (std::uint32_t r_idx = 0; r_idx < desired_count; ++r_idx) {
        const auto& row = desired->rows[r_idx];
        if (!row.piece_key || !row_has_effect(row))
            continue;

        // Locate existing backup for this piece_key in the current generation.
        std::size_t slot_idx = map_edit_wire::kMaxEdits;
        std::size_t free_idx = map_edit_wire::kMaxEdits;
        for (std::size_t i = 0; i < map_edit_wire::kMaxEdits; ++i) {
            if (gBackups[i].active && gBackups[i].piece_key == row.piece_key) {
                slot_idx = i;
                break;
            }
            if (!gBackups[i].active && free_idx == map_edit_wire::kMaxEdits)
                free_idx = i;
        }

        if (slot_idx == map_edit_wire::kMaxEdits) {
            if (free_idx == map_edit_wire::kMaxEdits)
                continue;
            MatchResult match{};
            if (!find_observed_for_row(row, world, world_generation, match) || !match.obj)
                continue;
            // Verify this CSceneObject* is not already owned by another backup slot.
            if (is_backed_up_obj(match.obj))
                continue;
            BackupSnapshot snap{};
            if (!seh_capture_backup(match.obj, match.is_light, world, snap)) {
                gStaleSkips.fetch_add(1, std::memory_order_relaxed);
                continue;
            }
            auto& b = gBackups[free_idx];
            b = MapBackup{};
            b.active = true;
            b.is_light = match.is_light;
            b.piece_key = row.piece_key;
            b.uid = row.uid;
            b.obj = match.obj;
            b.world_ptr = world;
            b.world_generation = world_generation;
            set_backup_slot_obj(free_idx, match.obj);
            for (int a = 0; a < 3; ++a) {
                b.pivot_pos[a] = match.pivot_pos[a];
                b.orig_mins[a] = snap.has_bounds ? snap.mins[a] : row.orig_pos[a] - 0.5f * row.orig_size[a];
                b.orig_maxs[a] = snap.has_bounds ? snap.maxs[a] : row.orig_pos[a] + 0.5f * row.orig_size[a];
            }
            std::memcpy(b.orig_matrix, snap.matrix, sizeof(b.orig_matrix));
            b.orig_object_flags = snap.object_flags;
            b.orig_type_flags = snap.type_flags;
            b.orig_render_byte = snap.render_byte;
            b.orig_light_cast_shadows = snap.light_cast_shadows;
            b.orig_obj_cast_shadows = snap.obj_cast_shadows;
            for (int a = 0; a < 3; ++a)
                b.orig_light_contrib[a] = snap.light_contrib[a];
            slot_idx = free_idx;
        }

        auto& b = gBackups[slot_idx];
        if (b.world_ptr != world || b.world_generation != world_generation) {
            gStaleSkips.fetch_add(1, std::memory_order_relaxed);
            continue;
        }
        if (row_matches_applied(b, row))
            continue;

        // Apply transform (mesh pieces only, composed from original matrix to avoid drift).
        if (!b.is_light && row.transformed) {
            float new_matrix[3][4]{};
            float new_mins[3]{};
            float new_maxs[3]{};
            compose_piece_transform(b.orig_matrix, b.pivot_pos, row.pos, row.angles, row.scale,
                                    b.orig_mins, b.orig_maxs, new_matrix, new_mins, new_maxs);
            if (!seh_write_matrix_and_bounds(b.obj, world, new_matrix, new_mins, new_maxs, true,
                                             scene, set_bounds, bounds_refresh)) {
                gStaleSkips.fetch_add(1, std::memory_order_relaxed);
                continue;
            }
            update_cached_live_bounds(b.obj, new_mins, new_maxs);
        } else if (!b.is_light && b.applied_transformed) {
            if (!seh_write_matrix_and_bounds(b.obj, world, b.orig_matrix, b.orig_mins, b.orig_maxs,
                                             true, scene, set_bounds, bounds_refresh)) {
                gStaleSkips.fetch_add(1, std::memory_order_relaxed);
                continue;
            }
            update_cached_live_bounds(b.obj, b.orig_mins, b.orig_maxs);
        }

        // Apply visibility / lamp mute + SyncSceneObjectFlags.
        if (!seh_apply_visibility(b.obj, world, b.is_light, row.hidden, b.orig_object_flags,
                                  b.orig_type_flags, b.orig_render_byte, b.orig_light_cast_shadows,
                                  b.orig_obj_cast_shadows, b.orig_light_contrib, scene,
                                  sync_flags)) {
            gStaleSkips.fetch_add(1, std::memory_order_relaxed);
            continue;
        }

        set_hidden_slot(slot_idx, row.hidden ? b.obj : nullptr);
        b.applied_hidden = row.hidden;
        b.applied_transformed = row.transformed;
        for (int a = 0; a < 3; ++a) {
            b.applied_pos[a] = row.pos[a];
            b.applied_angles[a] = row.angles[a];
        }
        b.applied_scale = row.scale;
    }
}

void sync_desired(const map_edit_wire::Config& desired, void* world, void* scene,
                  SyncFlagsFn sync_flags, SetBoundsFn set_bounds,
                  BoundsRefreshFn bounds_refresh) noexcept {
    void* prev = gActiveWorld.load(std::memory_order_acquire);
    std::uint32_t gen = gAutoWorldGen.load(std::memory_order_acquire);
    if (world != prev) {
        gen = gAutoWorldGen.fetch_add(1, std::memory_order_acq_rel) + 1;
    }
    sync_desired_with_generation(&desired, world, gen, scene, sync_flags, set_bounds,
                                 bounds_refresh);
}

void on_world_destroyed(void* dying_world) noexcept {
    while (gSyncLock.test_and_set(std::memory_order_acquire)) {
    }
    if (!dying_world || dying_world == gActiveWorld.load(std::memory_order_acquire)) {
        drop_all_backups_no_write();
        gActiveWorld.store(nullptr, std::memory_order_release);
        gActiveWorldGen.fetch_add(1, std::memory_order_acq_rel);
        gAutoWorldGen.fetch_add(1, std::memory_order_acq_rel);
    }
    while (gCacheLock.test_and_set(std::memory_order_acquire)) {
    }
    for (auto& o : gObjects)
        if (o.occupied && (!dying_world || o.world_ptr == dying_world))
            o = ObservedObject{};
    for (auto& l : gLamps)
        if (l.occupied && (!dying_world || l.world_ptr == dying_world))
            l = ObservedLamp{};
    gCacheLock.clear(std::memory_order_release);
    gSyncLock.clear(std::memory_order_release);
}

void reset_on_disconnect(bool world_still_alive, void* scene, SyncFlagsFn sync_flags,
                         SetBoundsFn set_bounds, BoundsRefreshFn bounds_refresh) noexcept {
    while (gSyncLock.test_and_set(std::memory_order_acquire)) {
    }
    void* world = gActiveWorld.load(std::memory_order_acquire);
    const std::uint32_t gen = gActiveWorldGen.load(std::memory_order_acquire);
    if (world_still_alive && world) {
        for (std::size_t i = 0; i < map_edit_wire::kMaxEdits; ++i) {
            auto& b = gBackups[i];
            if (b.active && b.world_ptr == world && b.world_generation == gen) {
                seh_restore_backup_raw(b, world, scene, sync_flags, set_bounds, bounds_refresh);
                update_cached_live_bounds(b.obj, b.orig_mins, b.orig_maxs);
            }
            b = MapBackup{};
        }
    } else {
        for (auto& b : gBackups)
            b = MapBackup{};
    }
    clear_all_backup_slots();
    clear_all_hidden_slots();
    gSyncLock.clear(std::memory_order_release);
}

RuntimeStatus status() noexcept {
    RuntimeStatus out{};
    out.hidden_count = gHiddenCount.load(std::memory_order_acquire);
    out.world_generation = gActiveWorldGen.load(std::memory_order_acquire);
    out.world_ptr = static_cast<std::uint64_t>(
        reinterpret_cast<std::uintptr_t>(gActiveWorld.load(std::memory_order_acquire)));
    out.stale_skips = gStaleSkips.load(std::memory_order_relaxed);
    if (!gSyncLock.test_and_set(std::memory_order_acquire)) {
        for (const auto& b : gBackups)
            if (b.active)
                ++out.active_backups;
        gSyncLock.clear(std::memory_order_release);
    }
    if (!gCacheLock.test_and_set(std::memory_order_acquire)) {
        for (const auto& o : gObjects)
            if (o.occupied)
                ++out.observed_pieces;
        for (const auto& l : gLamps)
            if (l.occupied)
                ++out.observed_lamps;
        gCacheLock.clear(std::memory_order_release);
    }
    return out;
}

void reset_for_test() noexcept {
    while (gSyncLock.test_and_set(std::memory_order_acquire)) {
    }
    while (gCacheLock.test_and_set(std::memory_order_acquire)) {
    }
    drop_all_backups_no_write();
    clear_world_caches_locked(nullptr);
    gLatestFrame.store(0, std::memory_order_release);
    gActiveWorld.store(nullptr, std::memory_order_release);
    gActiveWorldGen.store(0, std::memory_order_release);
    gAutoWorldGen.store(0, std::memory_order_release);
    gStaleSkips.store(0, std::memory_order_release);
    set_dolly_owned_objects(nullptr, 0);
    set_hero_owner_handles(nullptr, 0);
    gCacheLock.clear(std::memory_order_release);
    gSyncLock.clear(std::memory_order_release);
}

} // namespace dolly::map_edit_runtime
