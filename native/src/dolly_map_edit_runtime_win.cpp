// Interactive Map Pieces & Click-to-Mute Map Lamps runtime implementation.
// Self-contained Windows runtime with SEH-isolated engine reads/writes,
// fixed-capacity lock-free/try-lock caches, strict verified build-6965 vtable
// filtering, CSceneWorld static/dynamic scanning, multi-frustum BarnLight
// muting, and strict world-generation guards.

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
constexpr std::size_t kProbeWindow = 32;
constexpr std::uint32_t kStaleFrameWindow = 300;
constexpr std::uint32_t kMaxWorldScanEntries = 32768;
constexpr double kPi = 3.14159265358979323846;

enum LightKind : std::uint8_t {
    kLightSynthetic = 0,
    kLightBarn = 1,
    kLightScene = 2,
    kLightProbe = 3,
    kLightEmissiveMesh = 4,
};

inline bool is_piece_class_movable(std::uint8_t piece_class) noexcept {
    return piece_class != kPieceArchitecture && piece_class != kPieceUnknown;
}

constexpr std::size_t kMaxBackedBones = 96;
constexpr std::size_t kMaxBonePools = 32;

struct BonePoolSlot {
    bool in_use = false;
    std::uint32_t bone_count = 0;
    float orig_bones[kMaxBackedBones][3][4]{};
};

struct PiecePartBackup {
    void* obj = nullptr;
    bool is_animatable = false;
    int bone_pool_idx = -1;
    float orig_matrix[3][4]{};
    float orig_mins[3]{};
    float orig_maxs[3]{};
    std::uint64_t orig_object_flags = 0;
    std::uint64_t orig_type_flags = 0;
    std::uint8_t orig_render_byte = 0;
};

struct ObservedObject {
    bool occupied = false;
    bool is_light = false;
    bool from_world_scan = false;
    std::uint8_t piece_class = kPieceUnknown;
    void* obj = nullptr;
    void* world_ptr = nullptr;
    std::uint32_t owner = kNoOwner;
    std::uint32_t last_seen_frame = 0;
    std::uint32_t scan_epoch = 0;
    std::uint64_t piece_key = 0;
    float orig_pos[3]{};
    float orig_size[3]{};
    float live_mins[3]{};
    float live_maxs[3]{};
};

struct ObservedLamp {
    bool occupied = false;
    std::uint8_t light_kind = kLightSynthetic;
    std::uint8_t obj_count = 0;
    std::uintptr_t ent = 0;
    void* objs[kMaxLampFrusta]{};
    void* world_ptr = nullptr;
    std::uint32_t world_generation = 0;
    std::uint32_t last_seen_frame = 0;
    std::uint64_t piece_key = 0;
    float orig_pos[3]{};
    float radius = 256.0f;
};

struct ObservedProbe {
    bool occupied = false;
    void* obj = nullptr;
    void* world_ptr = nullptr;
    std::uint32_t world_generation = 0;
    std::uint32_t last_seen_frame = 0;
};

struct LightFaceBackup {
    void* obj = nullptr;
    std::uint64_t orig_object_flags = 0;
    std::uint64_t orig_type_flags = 0;
    std::uint8_t orig_render_byte = 0;
    std::uint8_t orig_barn_flags = 0;
    std::uint8_t orig_light_cast_shadows = 0;
    std::uint8_t orig_obj_cast_shadows = 0;
    std::uint8_t orig_light_contrib[3]{};
    float orig_color[3]{};
};

struct MapBackup {
    bool active = false;
    bool is_light = false;
    bool movable = true;
    std::uint8_t light_kind = kLightSynthetic;
    std::uint8_t face_count = 0;
    std::uint64_t piece_key = 0;
    std::uint32_t uid = 0;
    void* obj = nullptr;
    void* world_ptr = nullptr;
    std::uint32_t world_generation = 0;
    float pivot_pos[3]{};
    PiecePartBackup part{};
    LightFaceBackup faces[kMaxLampFrusta]{};
    // Last applied desired state for change detection.
    bool applied_hidden = false;
    bool applied_transformed = false;
    float applied_pos[3]{};
    float applied_angles[3]{};
    float applied_scale = 1.0f;
};

struct RawObjectRead {
    std::uintptr_t vtable = 0;
    void* world_ptr = nullptr;
    std::uint32_t owner = kNoOwner;
    std::uint64_t object_flags = 0;
    std::uint64_t type_flags = 0;
    std::uint8_t render_byte = 0;
    float matrix[3][4]{};
    float mins[3]{};
    float maxs[3]{};
    bool has_bounds = false;
    float light_color[3]{};
    float light_range = 256.0f;
    char model_name[128]{};
};

struct BackupSnapshot {
    float matrix[3][4]{};
    float mins[3]{};
    float maxs[3]{};
    bool has_bounds = false;
    std::uint64_t object_flags = 0;
    std::uint64_t type_flags = 0;
    std::uint8_t render_byte = 0;
    std::uint8_t barn_flags = 0;
    std::uint8_t light_cast_shadows = 0;
    std::uint8_t obj_cast_shadows = 0;
    std::uint8_t light_contrib[3]{};
    float light_color[3]{};
};

struct BulkLightBackup {
    bool active = false;
    std::uint8_t light_kind = kLightSynthetic;
    void* world_ptr = nullptr;
    std::uint32_t world_generation = 0;
    LightFaceBackup face{};
};

struct BoolCvarBackup {
    bool saved = false;
    std::uint8_t orig_val = 0;
};

constexpr std::size_t kMaxBulkLightBackups = 4096;

// Fixed-capacity static storage (zero heap allocations on hot paths).
std::atomic<std::uintptr_t> gSceneBase{0};
std::atomic<std::uintptr_t> gRtVtableAggregateObject{kVtableAggregateObject};
std::atomic<std::uintptr_t> gRtVtableSceneObject{kVtableSceneObject};
std::atomic<std::uintptr_t> gRtVtableAnimatableObject{kVtableAnimatableObject};
std::atomic<std::uintptr_t> gRtVtableClutterObject{kVtableClutterObject};
std::atomic<std::uintptr_t> gRtVtableInstancedMeshObject{kVtableInstancedMeshObject};
std::atomic<std::uintptr_t> gRtVtableMeshBuilderObject{kVtableMeshBuilderObject};
std::atomic<std::uintptr_t> gRtVtableBarnLightObject{kVtableBarnLightObject};
std::atomic<std::uintptr_t> gRtVtableLightProbeVolumeObject{kVtableLightProbeVolumeObject};
std::atomic<std::uintptr_t> gRtVtableFarfieldProbeVolumeObject{kVtableFarfieldProbeVolumeObject};
std::atomic<std::uintptr_t> gRtVtableLightObject{kVtableLightObject};
std::atomic<FindCvarDataFn> gCvarResolver{nullptr};
std::atomic<void**> gTestBakedCvarSlot{nullptr};
std::atomic<void**> gTestStationaryCvarSlot{nullptr};
std::atomic<void**> gTestSunlightCvarSlot{nullptr};
std::atomic_flag gCacheLock = ATOMIC_FLAG_INIT;
ObservedObject gObjects[kMaxObservedObjects]{};
ObservedLamp gLamps[kMaxObservedLamps]{};
ObservedProbe gProbes[kMaxObservedProbes]{};
ObservedProbe gEmissives[kMaxObservedEmissives]{};
std::atomic<std::uint32_t> gLatestFrame{0};
std::atomic<std::uint32_t> gScanEpoch{0};

std::atomic_flag gSyncLock = ATOMIC_FLAG_INIT;
MapBackup gBackups[map_edit_wire::kMaxEdits]{};
BonePoolSlot gBonePools[kMaxBonePools]{};
BulkLightBackup gBulkLights[kMaxBulkLightBackups]{};
std::size_t gBulkCount = 0;
std::atomic<bool> gBulkActive{false};
std::atomic<std::uint32_t> gBulkBackupCount{0};
std::atomic<std::uintptr_t> gBulkBackupObjs[kMaxBulkLightBackups]{};
BoolCvarBackup gBakedCvar{};
BoolCvarBackup gStationaryCvar{};
BoolCvarBackup gSunlightCvar{};
std::atomic<bool> gBakedLightingDisabled{false};
std::atomic<void*> gActiveWorld{nullptr};
std::atomic<std::uint32_t> gActiveWorldGen{0};
std::atomic<std::uint32_t> gAutoWorldGen{0};
std::atomic<std::uint64_t> gStaleSkips{0};

// Wait-free hidden & backed-up object pointer tables (up to kMaxLampFrusta per row).
constexpr std::size_t kMaxTrackedPerSlot = kMaxLampFrusta;
constexpr std::size_t kMaxHiddenObjs = map_edit_wire::kMaxEdits * kMaxTrackedPerSlot;
constexpr std::size_t kMaxBackupObjs = map_edit_wire::kMaxEdits * kMaxTrackedPerSlot;
std::atomic<std::uint32_t> gHiddenCount{0};
std::atomic<std::uintptr_t> gHiddenSlots[kMaxHiddenObjs]{};
std::atomic<std::uint32_t> gBackupCount{0};
std::atomic<std::uintptr_t> gBackupObjs[kMaxBackupObjs]{};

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

inline bool is_individual_backed_up_obj(void* obj) noexcept {
    if (!obj || gBackupCount.load(std::memory_order_acquire) == 0)
        return false;
    const auto needle = reinterpret_cast<std::uintptr_t>(obj);
    for (std::size_t i = 0; i < kMaxBackupObjs; ++i)
        if (gBackupObjs[i].load(std::memory_order_acquire) == needle)
            return true;
    return false;
}

inline bool is_backed_up_obj(void* obj) noexcept {
    if (is_individual_backed_up_obj(obj))
        return true;
    const std::uint32_t bn = gBulkBackupCount.load(std::memory_order_acquire);
    if (!obj || bn == 0)
        return false;
    const auto needle = reinterpret_cast<std::uintptr_t>(obj);
    const std::size_t limit = std::min<std::size_t>(bn, kMaxBulkLightBackups);
    for (std::size_t i = 0; i < limit; ++i)
        if (gBulkBackupObjs[i].load(std::memory_order_acquire) == needle)
            return true;
    return false;
}

inline bool matches_vtable(std::uintptr_t vt, std::uintptr_t base,
                           const std::atomic<std::uintptr_t>& rva_atom) noexcept {
    const std::uintptr_t rva = rva_atom.load(std::memory_order_acquire);
    return rva != 0 && vt == base + rva;
}

void reset_runtime_vtables_to_defaults() noexcept {
    gRtVtableAggregateObject.store(kVtableAggregateObject, std::memory_order_release);
    gRtVtableSceneObject.store(kVtableSceneObject, std::memory_order_release);
    gRtVtableAnimatableObject.store(kVtableAnimatableObject, std::memory_order_release);
    gRtVtableClutterObject.store(kVtableClutterObject, std::memory_order_release);
    gRtVtableInstancedMeshObject.store(kVtableInstancedMeshObject, std::memory_order_release);
    gRtVtableMeshBuilderObject.store(kVtableMeshBuilderObject, std::memory_order_release);
    gRtVtableBarnLightObject.store(kVtableBarnLightObject, std::memory_order_release);
    gRtVtableLightProbeVolumeObject.store(kVtableLightProbeVolumeObject, std::memory_order_release);
    gRtVtableFarfieldProbeVolumeObject.store(kVtableFarfieldProbeVolumeObject,
                                             std::memory_order_release);
    gRtVtableLightObject.store(kVtableLightObject, std::memory_order_release);
}

// Safely probes whether scene_base points to a live mapped PE64 image with
// .rdata and .data sections. Returns false cleanly on synthetic fake bases.
bool seh_probe_pe_sections(std::uintptr_t scene_base, std::uintptr_t& out_rdata_va,
                           std::size_t& out_rdata_size, std::uintptr_t& out_data_va,
                           std::size_t& out_data_size) noexcept {
    out_rdata_va = 0;
    out_rdata_size = 0;
    out_data_va = 0;
    out_data_size = 0;
    if (!valid_pointer(reinterpret_cast<const void*>(scene_base)))
        return false;
    __try {
        const auto* base = reinterpret_cast<const unsigned char*>(scene_base);
        IMAGE_DOS_HEADER dos{};
        std::memcpy(&dos, base, sizeof(dos));
        if (dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew <= 0 || dos.e_lfanew >= 4096)
            return false;
        IMAGE_NT_HEADERS64 nt{};
        std::memcpy(&nt, base + dos.e_lfanew, sizeof(nt));
        if (nt.Signature != IMAGE_NT_SIGNATURE ||
            nt.FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 ||
            nt.FileHeader.NumberOfSections == 0 || nt.FileHeader.NumberOfSections > 128)
            return false;
        const std::uint32_t image_size = nt.OptionalHeader.SizeOfImage;
        const auto* sec = reinterpret_cast<const IMAGE_SECTION_HEADER*>(
            base + dos.e_lfanew + 4u + sizeof(IMAGE_FILE_HEADER) +
            nt.FileHeader.SizeOfOptionalHeader);
        for (unsigned i = 0; i < nt.FileHeader.NumberOfSections; ++i, ++sec) {
            char name[9]{};
            std::memcpy(name, sec->Name, 8);
            const std::size_t sz =
                sec->Misc.VirtualSize ? std::size_t(sec->Misc.VirtualSize)
                                      : std::size_t(sec->SizeOfRawData);
            if (!sz || sz > 0x10000000u)
                continue;
            if (image_size &&
                (std::size_t(sec->VirtualAddress) > image_size ||
                 sz > image_size - std::size_t(sec->VirtualAddress)))
                continue;
            if (std::strcmp(name, ".rdata") == 0) {
                out_rdata_va = sec->VirtualAddress;
                out_rdata_size = sz;
            } else if (std::strcmp(name, ".data") == 0) {
                out_data_va = sec->VirtualAddress;
                out_data_size = sz;
            }
        }
        return out_rdata_size != 0 && out_data_size != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out_rdata_va = 0;
        out_rdata_size = 0;
        out_data_va = 0;
        out_data_size = 0;
        return false;
    }
}

// Resolves all 10 primary (offset=0, cd_offset=0) scene object vtable RVAs in
// one MSVC x64 RTTI CompleteObjectLocator sweep under SEH. Unresolved entries
// remain 0.
bool seh_resolve_scene_vtables_rtti(std::uintptr_t scene_base, std::uintptr_t rdata_va,
                                    std::size_t rdata_size, std::uintptr_t data_va,
                                    std::size_t data_size, std::uintptr_t out_rvas[10]) noexcept {
    struct MangledTarget {
        const char* str;
        std::size_t len_with_nul;
    };
    static constexpr MangledTarget kTargets[10] = {
        {".?AVCAggregateSceneObject@@", sizeof(".?AVCAggregateSceneObject@@")},
        {".?AVCSceneObject@@", sizeof(".?AVCSceneObject@@")},
        {".?AVCSceneAnimatableObject@@", sizeof(".?AVCSceneAnimatableObject@@")},
        {".?AVCClutterSceneObject@@", sizeof(".?AVCClutterSceneObject@@")},
        {".?AVCInstancedMeshSceneObject@@", sizeof(".?AVCInstancedMeshSceneObject@@")},
        {".?AVCMeshBuilderSceneObject@@", sizeof(".?AVCMeshBuilderSceneObject@@")},
        {".?AVCSceneBarnLightObject@@", sizeof(".?AVCSceneBarnLightObject@@")},
        {".?AVCSceneLightProbeVolumeObject@@", sizeof(".?AVCSceneLightProbeVolumeObject@@")},
        {".?AVCSceneFarfieldProbeVolumeObject@@",
         sizeof(".?AVCSceneFarfieldProbeVolumeObject@@")},
        {".?AVCSceneLightObject@@", sizeof(".?AVCSceneLightObject@@")},
    };
    for (int k = 0; k < 10; ++k)
        out_rvas[k] = 0;
    __try {
        const std::uintptr_t starts[2] = {scene_base + rdata_va, scene_base + data_va};
        const std::size_t sizes[2] = {rdata_size, data_size};
        std::uint32_t desc_rvas[10]{};
        int remaining = 10;

        // Pass 1: locate TypeDescriptor RVAs from mangled class names in .rdata / .data.
        for (int r = 0; r < 2 && remaining > 0; ++r) {
            const auto* buf = reinterpret_cast<const unsigned char*>(starts[r]);
            const std::size_t sz = sizes[r];
            for (std::size_t i = 0; i + 19 <= sz && remaining > 0; ++i) {
                if (buf[i] != '.' || buf[i + 1] != '?' || buf[i + 2] != 'A' || buf[i + 3] != 'V')
                    continue;
                for (int k = 0; k < 10; ++k) {
                    if (desc_rvas[k] != 0)
                        continue;
                    const std::size_t need = kTargets[k].len_with_nul;
                    if (i + need > sz)
                        continue;
                    if (std::memcmp(buf + i, kTargets[k].str, need) == 0) {
                        const std::uintptr_t name_va = starts[r] + i;
                        if (name_va >= scene_base + 0x10) {
                            desc_rvas[k] = static_cast<std::uint32_t>(name_va - 0x10 - scene_base);
                            --remaining;
                        }
                        break;
                    }
                }
            }
        }

        // Pass 2: locate primary CompleteObjectLocators (sig=1, offset=0, cd_offset=0)
        // and the vtable pointer slot immediately following each COL pointer.
        for (int r = 0; r < 2; ++r) {
            const auto* buf = reinterpret_cast<const unsigned char*>(starts[r]);
            const std::size_t sz = sizes[r];
            for (std::size_t i = 0; i + 0x10 <= sz; i += 4) {
                std::uint32_t sig = 0;
                std::memcpy(&sig, buf + i, 4);
                if (sig != 1u)
                    continue;
                std::uint32_t off = 0, cd_off = 0, desc = 0;
                std::memcpy(&off, buf + i + 4, 4);
                std::memcpy(&cd_off, buf + i + 8, 4);
                std::memcpy(&desc, buf + i + 0x0C, 4);
                if (off != 0u || cd_off != 0u || desc == 0u)
                    continue;
                for (int k = 0; k < 10; ++k) {
                    if (out_rvas[k] != 0 || desc_rvas[k] != desc)
                        continue;
                    const std::uint64_t col_va = static_cast<std::uint64_t>(starts[r] + i);
                    for (int sr = 0; sr < 2 && out_rvas[k] == 0; ++sr) {
                        const auto* sbuf = reinterpret_cast<const unsigned char*>(starts[sr]);
                        const std::size_t ssz = sizes[sr];
                        for (std::size_t j = 0; j + 8 <= ssz; j += 8) {
                            std::uint64_t q = 0;
                            std::memcpy(&q, sbuf + j, 8);
                            if (q == col_va) {
                                out_rvas[k] = (starts[sr] + j + 8) - scene_base;
                                break;
                            }
                        }
                    }
                    break;
                }
            }
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        for (int k = 0; k < 10; ++k)
            out_rvas[k] = 0;
        return false;
    }
}

// Classifies a CSceneObject vtable when gSceneBase is known (live game).
// Returns true for real renderable map geometry or live lights; rejects all
// invisible RT proxies, AO proxies, SDF volumes, cubemaps, decals, probes, and skybox.
inline bool classify_vtable(std::uintptr_t vt, bool& out_is_light, std::uint8_t& out_light_kind,
                            std::uint8_t& out_piece_class) noexcept {
    const std::uintptr_t base = gSceneBase.load(std::memory_order_acquire);
    if (!base) {
        out_is_light = false;
        out_light_kind = kLightSynthetic;
        out_piece_class = kPieceStaticProp;
        return true;
    }
    if (matches_vtable(vt, base, gRtVtableBarnLightObject)) {
        out_is_light = true;
        out_light_kind = kLightBarn;
        out_piece_class = kPieceUnknown;
        return true;
    }
    if (matches_vtable(vt, base, gRtVtableLightObject)) {
        out_is_light = true;
        out_light_kind = kLightScene;
        out_piece_class = kPieceUnknown;
        return true;
    }
    if (matches_vtable(vt, base, gRtVtableLightProbeVolumeObject) ||
        matches_vtable(vt, base, gRtVtableFarfieldProbeVolumeObject)) {
        out_is_light = true;
        out_light_kind = kLightProbe;
        out_piece_class = kPieceUnknown;
        return true;
    }
    out_is_light = false;
    out_light_kind = kLightSynthetic;
    if (matches_vtable(vt, base, gRtVtableSceneObject)) {
        out_piece_class = kPieceStaticProp;
        return true;
    }
    if (matches_vtable(vt, base, gRtVtableAnimatableObject)) {
        out_piece_class = kPieceDynamicProp;
        return true;
    }
    // Reject CInstancedMeshSceneObject (particles.dll instanced particle meshes)
    // and CMeshBuilderSceneObject (scenesystem internal procedural FX/ribbons):
    // neither represents editable map geometry.
    if (matches_vtable(vt, base, gRtVtableClutterObject)) {
        out_piece_class = kPieceClutter;
        return true;
    }
    if (matches_vtable(vt, base, gRtVtableAggregateObject)) {
        out_piece_class = kPieceArchitecture;
        return true;
    }
    return false;
}

// ----- SEH-isolated POD helpers (no C++ destructors in __try frames) --------

bool seh_read_object_info(void* obj, RawObjectRead& out) noexcept {
    if (!valid_pointer(obj))
        return false;
    const std::uintptr_t base = gSceneBase.load(std::memory_order_acquire);
    const std::uintptr_t barn_vt_rva = gRtVtableBarnLightObject.load(std::memory_order_acquire);
    const std::uintptr_t light_vt_rva = gRtVtableLightObject.load(std::memory_order_acquire);
    __try {
        const auto* bytes = static_cast<const unsigned char*>(obj);
        out.vtable = *reinterpret_cast<const std::uintptr_t*>(bytes);
        void* world_ptr = *reinterpret_cast<void* const*>(bytes + kObjectWorld);
        if (!valid_pointer(world_ptr))
            return false;
        out.world_ptr = world_ptr;
        out.owner = *reinterpret_cast<const std::uint32_t*>(bytes + kObjectOwner);
        out.object_flags = *reinterpret_cast<const std::uint64_t*>(bytes + kObjectFlags);
        out.type_flags = *reinterpret_cast<const std::uint64_t*>(bytes + kObjectTypeFlags);
        out.render_byte = bytes[kObjectRenderByte];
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
        out.model_name[0] = '\0';
        const void* res_handle = *reinterpret_cast<const void* const*>(bytes + kObjectRenderableHandle);
        if (valid_pointer(res_handle)) {
            const void* model_data = *reinterpret_cast<const void* const*>(res_handle);
            if (valid_pointer(model_data)) {
                const char* name_ptr = *reinterpret_cast<const char* const*>(
                    static_cast<const unsigned char*>(model_data) + 0x08);
                if (valid_pointer(name_ptr)) {
                    std::size_t n = 0;
                    bool ok_ascii = true;
                    while (n + 1 < sizeof(out.model_name)) {
                        const unsigned char ch = static_cast<unsigned char>(name_ptr[n]);
                        if (ch == '\0')
                            break;
                        if (ch < 0x20 || ch > 0x7E) {
                            ok_ascii = false;
                            break;
                        }
                        out.model_name[n++] = static_cast<char>(ch);
                    }
                    out.model_name[n] = '\0';
                    const bool looks_like_asset =
                        ok_ascii && n >= 6 &&
                        (std::strstr(out.model_name, ".vmdl") != nullptr ||
                         std::strncmp(out.model_name, "models/", 7) == 0 ||
                         std::strncmp(out.model_name, "maps/", 5) == 0);
                    if (!looks_like_asset)
                        out.model_name[0] = '\0';
                }
            }
        }
        if (base && barn_vt_rva && out.vtable == base + barn_vt_rva) {
            std::memcpy(out.light_color, bytes + kObjectBarnDesc + kBarnDescColor,
                        sizeof(out.light_color));
            const float dx = out.has_bounds ? (out.maxs[0] - out.mins[0]) * 0.5f : 256.0f;
            const float dy = out.has_bounds ? (out.maxs[1] - out.mins[1]) * 0.5f : 256.0f;
            const float dz = out.has_bounds ? (out.maxs[2] - out.mins[2]) * 0.5f : 256.0f;
            const float r = std::max({dx, dy, dz});
            out.light_range = (std::isfinite(r) && r >= 8.0f && r <= 16384.0f) ? r : 256.0f;
        } else if (base && light_vt_rva && out.vtable == base + light_vt_rva) {
            std::memcpy(out.light_color, bytes + kObjectLightDesc + kLightDescColor,
                        sizeof(out.light_color));
            float r = 256.0f;
            std::memcpy(&r, bytes + kObjectLightDesc + 0x1C, sizeof(r));
            out.light_range = (std::isfinite(r) && r >= 8.0f && r <= 16384.0f) ? r : 256.0f;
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

bool seh_read_world_list(void* world, std::size_t list_off, std::uint32_t& out_count,
                         const unsigned char*& out_entries) noexcept {
    if (!valid_pointer(world))
        return false;
    __try {
        const auto* wbytes = static_cast<const unsigned char*>(world) + list_off;
        const std::uint32_t count = *reinterpret_cast<const std::uint32_t*>(wbytes + kWorldListCountOff);
        const auto* ptr = *reinterpret_cast<const unsigned char* const*>(wbytes + kWorldListPtrOff);
        if (count == 0 || count > kMaxWorldScanEntries || !valid_pointer(ptr))
            return false;
        out_count = count;
        out_entries = ptr;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool seh_read_world_entry(const unsigned char* entries, std::uint32_t idx, void*& out_obj,
                          float out_mins[3], float out_maxs[3]) noexcept {
    __try {
        const unsigned char* entry = entries + std::size_t(idx) * kWorldListEntryStride;
        void* p = *reinterpret_cast<void* const*>(entry + kWorldListObjOff);
        if (!valid_pointer(p))
            return false;
        std::memcpy(out_mins, entry + kWorldListMinsOff, sizeof(float) * 3);
        std::memcpy(out_maxs, entry + kWorldListMaxsOff, sizeof(float) * 3);
        out_obj = p;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

int alloc_bone_pool_locked() noexcept {
    for (std::size_t i = 0; i < kMaxBonePools; ++i) {
        if (!gBonePools[i].in_use) {
            gBonePools[i] = BonePoolSlot{};
            gBonePools[i].in_use = true;
            return int(i);
        }
    }
    return -1;
}

void release_bone_pool_locked(int& idx) noexcept {
    if (idx >= 0 && std::size_t(idx) < kMaxBonePools) {
        gBonePools[std::size_t(idx)] = BonePoolSlot{};
    }
    idx = -1;
}

void release_backup_bone_pools_locked(MapBackup& b) noexcept {
    release_bone_pool_locked(b.part.bone_pool_idx);
}

bool seh_verify_cvar_data(void* cv, const char* expected_name, std::size_t expected_len_with_nul,
                          unsigned char*& out_val_ptr) noexcept {
    out_val_ptr = nullptr;
    if (!valid_pointer(cv))
        return false;
    __try {
        auto* cv_bytes = static_cast<unsigned char*>(cv);
        const char* name = *reinterpret_cast<const char* const*>(cv_bytes + kConVarNameOff);
        if (!valid_pointer(name))
            return false;
        for (std::size_t i = 0; i < expected_len_with_nul; ++i) {
            if (name[i] != expected_name[i])
                return false;
        }
        out_val_ptr = cv_bytes + kConVarValueByteOff;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out_val_ptr = nullptr;
        return false;
    }
}

std::uintptr_t seh_call_cvar_resolver(FindCvarDataFn fn, const char* name) noexcept {
    if (!fn || !name)
        return 0;
    __try {
        return fn(name);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

bool seh_resolve_bool_cvar_value(void** test_slot, std::uintptr_t ptr_rva,
                                 const char* expected_name, std::size_t expected_len_with_nul,
                                 unsigned char*& out_val_ptr) noexcept {
    out_val_ptr = nullptr;
    if (test_slot) {
        if (!valid_pointer(test_slot))
            return false;
        void* cv = nullptr;
        __try {
            cv = *test_slot;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
        return seh_verify_cvar_data(cv, expected_name, expected_len_with_nul, out_val_ptr);
    }
    const FindCvarDataFn resolver = gCvarResolver.load(std::memory_order_acquire);
    if (resolver) {
        const std::uintptr_t resolved = seh_call_cvar_resolver(resolver, expected_name);
        if (resolved != 0) {
            return seh_verify_cvar_data(reinterpret_cast<void*>(resolved), expected_name,
                                        expected_len_with_nul, out_val_ptr);
        }
    }
    const std::uintptr_t base = gSceneBase.load(std::memory_order_acquire);
    if (!base)
        return false;
    void** slot = reinterpret_cast<void**>(base + ptr_rva);
    if (!valid_pointer(slot))
        return false;
    void* cv = nullptr;
    __try {
        cv = *slot;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return seh_verify_cvar_data(cv, expected_name, expected_len_with_nul, out_val_ptr);
}

bool seh_apply_bool_cvar(BoolCvarBackup& bk, void** test_slot, std::uintptr_t ptr_rva,
                         const char* expected_name, std::size_t expected_len_with_nul, bool enable,
                         std::uint8_t override_val) noexcept {
    unsigned char* val_ptr = nullptr;
    if (enable) {
        if (!seh_resolve_bool_cvar_value(test_slot, ptr_rva, expected_name, expected_len_with_nul,
                                         val_ptr))
            return false;
        __try {
            if (!bk.saved) {
                bk.orig_val = *val_ptr;
                bk.saved = true;
            }
            if (*val_ptr != override_val)
                *val_ptr = override_val;
            return true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }
    if (bk.saved) {
        if (seh_resolve_bool_cvar_value(test_slot, ptr_rva, expected_name, expected_len_with_nul,
                                        val_ptr)) {
            __try {
                *val_ptr = bk.orig_val;
            } __except (EXCEPTION_EXECUTE_HANDLER) {
            }
        }
        bk.saved = false;
        bk.orig_val = 0;
    }
    return false;
}

// Toggles baked world lightmaps, map sunlight, and stationary map lights off
// without touching envmaps (CEnvMapSceneObject / lb_enable_envmaps), light
// probes (CSceneLightProbeVolumeObject), or Dolly dynamic Stage lights.
void seh_set_map_lighting_cvars_muted(bool mute) noexcept {
    static constexpr char kBakedName[] = "sc_disable_baked_lighting";
    static constexpr char kStationaryName[] = "lb_enable_stationary_lights";
    static constexpr char kSunName[] = "lb_enable_sunlight";

    const bool baked_ok =
        seh_apply_bool_cvar(gBakedCvar, gTestBakedCvarSlot.load(std::memory_order_acquire),
                            kCvarDisableBakedLightingPtrRva, kBakedName, sizeof(kBakedName), mute,
                            1u);
    seh_apply_bool_cvar(gStationaryCvar, gTestStationaryCvarSlot.load(std::memory_order_acquire),
                        kCvarEnableStationaryLightsPtrRva, kStationaryName,
                        sizeof(kStationaryName), mute, 0u);
    seh_apply_bool_cvar(gSunlightCvar, gTestSunlightCvarSlot.load(std::memory_order_acquire),
                        kCvarEnableSunlightPtrRva, kSunName, sizeof(kSunName), mute, 0u);
    gBakedLightingDisabled.store(mute && baked_ok, std::memory_order_release);
}

bool seh_capture_animatable_bones(void* obj, void* expected_world, BonePoolSlot& slot) noexcept {
    if (!valid_pointer(obj))
        return false;
    __try {
        const auto* bytes = static_cast<const unsigned char*>(obj);
        if (*reinterpret_cast<void* const*>(bytes + kObjectWorld) != expected_world)
            return false;
        const std::int32_t count = *reinterpret_cast<const std::int32_t*>(bytes + kObjectBoneCount);
        const auto* ptr = *reinterpret_cast<const float* const*>(bytes + kObjectBones);
        if (count <= 0 || std::size_t(count) > kMaxBackedBones || !valid_pointer(ptr))
            return false;
        std::memcpy(slot.orig_bones, ptr, std::size_t(count) * sizeof(float) * 12);
        slot.bone_count = std::uint32_t(count);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        slot.bone_count = 0;
        return false;
    }
}

bool seh_write_transformed_bones(void* obj, void* expected_world, const BonePoolSlot& slot,
                                 const float pivot_pos[3], const float target_pos[3],
                                 const float delta_angles[3], float scale) noexcept {
    if (!valid_pointer(obj) || !slot.in_use || slot.bone_count == 0)
        return false;
    const float s = std::clamp(std::isfinite(scale) ? scale : 1.0f, 0.05f, 20.0f);
    const auto axes = dolly::source_axes(
        std::isfinite(delta_angles[0]) ? double(delta_angles[0]) : 0.0,
        std::isfinite(delta_angles[1]) ? double(delta_angles[1]) : 0.0,
        std::isfinite(delta_angles[2]) ? double(delta_angles[2]) : 0.0);
    const double R[3][3] = {
        {axes.forward[0], -axes.right[0], axes.up[0]},
        {axes.forward[1], -axes.right[1], axes.up[1]},
        {axes.forward[2], -axes.right[2], axes.up[2]},
    };
    __try {
        auto* bytes = static_cast<unsigned char*>(obj);
        if (*reinterpret_cast<void* const*>(bytes + kObjectWorld) != expected_world)
            return false;
        const std::int32_t live_count =
            *reinterpret_cast<const std::int32_t*>(bytes + kObjectBoneCount);
        auto* live_ptr = *reinterpret_cast<float* const*>(bytes + kObjectBones);
        if (live_count <= 0 || std::uint32_t(live_count) < slot.bone_count ||
            !valid_pointer(live_ptr))
            return false;
        for (std::uint32_t bi = 0; bi < slot.bone_count && bi < kMaxBackedBones; ++bi) {
            float out_b[3][4]{};
            for (int r = 0; r < 3; ++r) {
                for (int c = 0; c < 3; ++c) {
                    const double sum = R[r][0] * double(slot.orig_bones[bi][0][c]) +
                                       R[r][1] * double(slot.orig_bones[bi][1][c]) +
                                       R[r][2] * double(slot.orig_bones[bi][2][c]);
                    out_b[r][c] = float(double(s) * sum);
                }
                const double dt[3] = {
                    double(slot.orig_bones[bi][0][3]) - double(pivot_pos[0]),
                    double(slot.orig_bones[bi][1][3]) - double(pivot_pos[1]),
                    double(slot.orig_bones[bi][2][3]) - double(pivot_pos[2]),
                };
                const double rot = R[r][0] * dt[0] + R[r][1] * dt[1] + R[r][2] * dt[2];
                out_b[r][3] = float(double(s) * rot + double(target_pos[r]));
            }
            std::memcpy(live_ptr + std::size_t(bi) * 12, out_b, sizeof(out_b));
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool seh_restore_bones(void* obj, void* expected_world, const BonePoolSlot& slot) noexcept {
    if (!valid_pointer(obj) || !slot.in_use || slot.bone_count == 0)
        return false;
    __try {
        auto* bytes = static_cast<unsigned char*>(obj);
        if (*reinterpret_cast<void* const*>(bytes + kObjectWorld) != expected_world)
            return false;
        const std::int32_t live_count =
            *reinterpret_cast<const std::int32_t*>(bytes + kObjectBoneCount);
        auto* live_ptr = *reinterpret_cast<float* const*>(bytes + kObjectBones);
        if (live_count <= 0 || std::uint32_t(live_count) < slot.bone_count ||
            !valid_pointer(live_ptr))
            return false;
        std::memcpy(live_ptr, slot.orig_bones, std::size_t(slot.bone_count) * sizeof(float) * 12);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool seh_is_animatable_obj(void* obj) noexcept {
    const std::uintptr_t base = gSceneBase.load(std::memory_order_acquire);
    const std::uintptr_t anim_rva = gRtVtableAnimatableObject.load(std::memory_order_acquire);
    if (!base || !anim_rva || !valid_pointer(obj))
        return false;
    __try {
        const std::uintptr_t vt = *reinterpret_cast<const std::uintptr_t*>(obj);
        return vt == base + anim_rva;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool seh_capture_backup(void* obj, bool is_light, std::uint8_t light_kind, void* expected_world,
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
            if (light_kind == kLightBarn) {
                std::memcpy(out.light_color, bytes + kObjectBarnDesc + kBarnDescColor,
                            sizeof(out.light_color));
                out.barn_flags = bytes[kObjectBarnDesc + kBarnDescFlags];
            } else if (light_kind == kLightScene) {
                std::memcpy(out.light_color, bytes + kObjectLightDesc + kLightDescColor,
                            sizeof(out.light_color));
                out.light_cast_shadows = bytes[kObjectLightDesc + kLightDescCastShadows];
                out.obj_cast_shadows = bytes[kObjectLightCastShadows];
                out.light_contrib[0] = bytes[kObjectLightDesc + kLightDescContrib0 + 0];
                out.light_contrib[1] = bytes[kObjectLightDesc + kLightDescContrib0 + 1];
                out.light_contrib[2] = bytes[kObjectLightDesc + kLightDescContrib0 + 2];
            }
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

bool seh_apply_piece_visibility(void* obj, void* expected_world, bool hidden,
                                std::uint64_t orig_object_flags, std::uint64_t orig_type_flags,
                                std::uint8_t orig_render_byte, void* scene,
                                SyncFlagsFn sync_flags) noexcept {
    if (!valid_pointer(obj))
        return false;
    __try {
        auto* bytes = static_cast<unsigned char*>(obj);
        if (*reinterpret_cast<void* const*>(bytes + kObjectWorld) != expected_world)
            return false;
        if (hidden) {
            bytes[kObjectRenderByte] = std::uint8_t(orig_render_byte | kObjectRenderHiddenBit);
            *reinterpret_cast<std::uint64_t*>(bytes + kObjectFlags) =
                orig_object_flags & ~kObjectFlagVisible;
            *reinterpret_cast<std::uint64_t*>(bytes + kObjectTypeFlags) =
                orig_type_flags | kObjectTypeDisabledBit;
        } else {
            bytes[kObjectRenderByte] = orig_render_byte;
            *reinterpret_cast<std::uint64_t*>(bytes + kObjectFlags) = orig_object_flags;
            *reinterpret_cast<std::uint64_t*>(bytes + kObjectTypeFlags) = orig_type_flags;
        }
        if (sync_flags)
            sync_flags(scene, obj);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool seh_apply_light_face_mute(const LightFaceBackup& f, std::uint8_t light_kind,
                               void* expected_world, bool hidden, void* scene,
                               SyncFlagsFn sync_flags,
                               BoundsRefreshFn light_bounds_refresh) noexcept {
    if (!valid_pointer(f.obj))
        return false;
    __try {
        auto* bytes = static_cast<unsigned char*>(f.obj);
        if (*reinterpret_cast<void* const*>(bytes + kObjectWorld) != expected_world)
            return false;
        if (hidden) {
            bytes[kObjectRenderByte] = std::uint8_t(f.orig_render_byte | kObjectRenderHiddenBit);
            *reinterpret_cast<std::uint64_t*>(bytes + kObjectFlags) =
                f.orig_object_flags & ~kObjectFlagVisible;
            *reinterpret_cast<std::uint64_t*>(bytes + kObjectTypeFlags) =
                f.orig_type_flags | kObjectTypeDisabledBit;
            if (light_kind == kLightBarn) {
                const float zero[3]{0.0f, 0.0f, 0.0f};
                bytes[kObjectBarnWriting] = 1;
                std::memcpy(bytes + kObjectBarnDesc + kBarnDescColor, zero, sizeof(zero));
                bytes[kObjectBarnDesc + kBarnDescFlags] =
                    std::uint8_t(f.orig_barn_flags & ~kBarnFlagLit);
                bytes[kObjectBarnWriting] = 0;
                if (light_bounds_refresh)
                    light_bounds_refresh(f.obj);
            } else if (light_kind == kLightScene) {
                const float zero[3]{0.0f, 0.0f, 0.0f};
                std::memcpy(bytes + kObjectLightDesc + kLightDescColor, zero, sizeof(zero));
                bytes[kObjectLightDesc + kLightDescCastShadows] = 0;
                bytes[kObjectLightCastShadows] = 0;
                bytes[kObjectLightDesc + kLightDescContrib0 + 0] = 0;
                bytes[kObjectLightDesc + kLightDescContrib0 + 1] = 0;
                bytes[kObjectLightDesc + kLightDescContrib0 + 2] = 0;
            }
        } else {
            bytes[kObjectRenderByte] = f.orig_render_byte;
            *reinterpret_cast<std::uint64_t*>(bytes + kObjectFlags) = f.orig_object_flags;
            *reinterpret_cast<std::uint64_t*>(bytes + kObjectTypeFlags) = f.orig_type_flags;
            if (light_kind == kLightBarn) {
                bytes[kObjectBarnWriting] = 1;
                std::memcpy(bytes + kObjectBarnDesc + kBarnDescColor, f.orig_color,
                            sizeof(f.orig_color));
                bytes[kObjectBarnDesc + kBarnDescFlags] = f.orig_barn_flags;
                bytes[kObjectBarnWriting] = 0;
                if (light_bounds_refresh)
                    light_bounds_refresh(f.obj);
            } else if (light_kind == kLightScene) {
                std::memcpy(bytes + kObjectLightDesc + kLightDescColor, f.orig_color,
                            sizeof(f.orig_color));
                bytes[kObjectLightDesc + kLightDescCastShadows] = f.orig_light_cast_shadows;
                bytes[kObjectLightCastShadows] = f.orig_obj_cast_shadows;
                bytes[kObjectLightDesc + kLightDescContrib0 + 0] = f.orig_light_contrib[0];
                bytes[kObjectLightDesc + kLightDescContrib0 + 1] = f.orig_light_contrib[1];
                bytes[kObjectLightDesc + kLightDescContrib0 + 2] = f.orig_light_contrib[2];
            }
        }
        if (sync_flags)
            sync_flags(scene, f.obj);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool seh_needs_light_face_reenforce(const LightFaceBackup& f, std::uint8_t light_kind,
                                    void* expected_world) noexcept {
    if (!valid_pointer(f.obj))
        return false;
    __try {
        const auto* bytes = static_cast<const unsigned char*>(f.obj);
        if (*reinterpret_cast<void* const*>(bytes + kObjectWorld) != expected_world)
            return false;
        const auto tf = *reinterpret_cast<const std::uint64_t*>(bytes + kObjectTypeFlags);
        if ((tf & kObjectTypeDisabledBit) == 0)
            return true;
        if (light_kind == kLightBarn) {
            float c[3]{};
            std::memcpy(c, bytes + kObjectBarnDesc + kBarnDescColor, sizeof(c));
            if (c[0] != 0.0f || c[1] != 0.0f || c[2] != 0.0f ||
                (bytes[kObjectBarnDesc + kBarnDescFlags] & kBarnFlagLit) != 0)
                return true;
        } else if (light_kind == kLightScene) {
            float c[3]{};
            std::memcpy(c, bytes + kObjectLightDesc + kLightDescColor, sizeof(c));
            if (c[0] != 0.0f || c[1] != 0.0f || c[2] != 0.0f)
                return true;
        }
        return false;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool seh_needs_mute_reenforce(const MapBackup& b, void* expected_world) noexcept {
    if (!b.active || !b.applied_hidden)
        return false;
    if (b.is_light) {
        for (std::uint8_t fi = 0; fi < b.face_count && fi < kMaxLampFrusta; ++fi)
            if (seh_needs_light_face_reenforce(b.faces[fi], b.light_kind, expected_world))
                return true;
        return false;
    }
    void* p = b.part.obj;
    if (!valid_pointer(p))
        return false;
    __try {
        const auto* bytes = static_cast<const unsigned char*>(p);
        if (*reinterpret_cast<void* const*>(bytes + kObjectWorld) != expected_world)
            return false;
        const auto tf = *reinterpret_cast<const std::uint64_t*>(bytes + kObjectTypeFlags);
        if ((tf & kObjectTypeDisabledBit) == 0)
            return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return false;
}

bool seh_needs_transform_reenforce(const MapBackup& b, void* expected_world) noexcept {
    if (!b.active || b.is_light || !b.movable || !b.applied_transformed)
        return false;
    const auto& part = b.part;
    if (!valid_pointer(part.obj))
        return false;
    float expect_mat[3][4]{};
    float dummy_min[3]{}, dummy_max[3]{};
    compose_piece_transform(part.orig_matrix, b.pivot_pos, b.applied_pos, b.applied_angles,
                            b.applied_scale, part.orig_mins, part.orig_maxs, expect_mat, dummy_min,
                            dummy_max);
    __try {
        const auto* bytes = static_cast<const unsigned char*>(part.obj);
        if (*reinterpret_cast<void* const*>(bytes + kObjectWorld) != expected_world)
            return false;
        float live_mat[3][4]{};
        std::memcpy(live_mat, bytes + kObjectPropMatrix, sizeof(live_mat));
        for (int r = 0; r < 3; ++r) {
            if (std::abs(live_mat[r][3] - expect_mat[r][3]) > 0.05f)
                return true;
        }
        if (part.bone_pool_idx >= 0 && std::size_t(part.bone_pool_idx) < kMaxBonePools) {
            const auto& slot = gBonePools[std::size_t(part.bone_pool_idx)];
            const std::int32_t live_n =
                *reinterpret_cast<const std::int32_t*>(bytes + kObjectBoneCount);
            const auto* live_b = *reinterpret_cast<const float* const*>(bytes + kObjectBones);
            if (slot.in_use && slot.bone_count > 0 && live_n > 0 && valid_pointer(live_b)) {
                float expect_b0[3][4]{};
                compose_piece_transform(slot.orig_bones[0], b.pivot_pos, b.applied_pos,
                                        b.applied_angles, b.applied_scale, part.orig_mins,
                                        part.orig_maxs, expect_b0, dummy_min, dummy_max);
                for (int r = 0; r < 3; ++r) {
                    if (std::abs(live_b[r * 4 + 3] - expect_b0[r][3]) > 0.05f)
                        return true;
                }
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return false;
}

bool seh_restore_piece_part(const PiecePartBackup& part, bool movable, void* expected_world,
                            void* scene, SyncFlagsFn sync_flags, SetBoundsFn set_bounds,
                            BoundsRefreshFn bounds_refresh) noexcept {
    if (!valid_pointer(part.obj))
        return false;
    if (movable && part.bone_pool_idx >= 0 && std::size_t(part.bone_pool_idx) < kMaxBonePools)
        seh_restore_bones(part.obj, expected_world, gBonePools[std::size_t(part.bone_pool_idx)]);
    __try {
        auto* bytes = static_cast<unsigned char*>(part.obj);
        if (*reinterpret_cast<void* const*>(bytes + kObjectWorld) != expected_world)
            return false;
        if (movable)
            std::memcpy(bytes + kObjectPropMatrix, part.orig_matrix, sizeof(part.orig_matrix));
        *reinterpret_cast<std::uint64_t*>(bytes + kObjectFlags) = part.orig_object_flags;
        *reinterpret_cast<std::uint64_t*>(bytes + kObjectTypeFlags) = part.orig_type_flags;
        bytes[kObjectRenderByte] = part.orig_render_byte;
        if (movable) {
            if (bounds_refresh)
                bounds_refresh(part.obj);
            if (set_bounds)
                set_bounds(scene, part.obj, part.orig_mins, part.orig_maxs);
        }
        if (sync_flags)
            sync_flags(scene, part.obj);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool seh_restore_backup_raw(const MapBackup& b, void* expected_world, void* scene,
                            SyncFlagsFn sync_flags, SetBoundsFn set_bounds,
                            BoundsRefreshFn bounds_refresh,
                            BoundsRefreshFn light_bounds_refresh) noexcept {
    if (!b.active)
        return false;
    if (b.is_light) {
        bool any_ok = false;
        for (std::uint8_t fi = 0; fi < b.face_count && fi < kMaxLampFrusta; ++fi) {
            any_ok |= seh_apply_light_face_mute(b.faces[fi], b.light_kind, expected_world, false,
                                                scene, sync_flags, light_bounds_refresh);
        }
        return any_ok;
    }
    return seh_restore_piece_part(b.part, b.movable, expected_world, scene, sync_flags, set_bounds,
                                  bounds_refresh);
}

void recount_hidden_slots() noexcept {
    std::uint32_t count = 0;
    for (std::size_t i = 0; i < kMaxHiddenObjs; ++i)
        if (gHiddenSlots[i].load(std::memory_order_relaxed) != 0)
            ++count;
    gHiddenCount.store(count, std::memory_order_release);
}

void set_hidden_slot_objs(std::size_t index, void* const* objs, std::size_t obj_count) noexcept {
    if (index >= map_edit_wire::kMaxEdits)
        return;
    const std::size_t base = index * kMaxTrackedPerSlot;
    const std::size_t n = objs ? std::min<std::size_t>(obj_count, kMaxTrackedPerSlot) : 0u;
    for (std::size_t i = 0; i < n; ++i)
        gHiddenSlots[base + i].store(reinterpret_cast<std::uintptr_t>(objs[i]),
                                     std::memory_order_release);
    for (std::size_t i = n; i < kMaxTrackedPerSlot; ++i)
        gHiddenSlots[base + i].store(0, std::memory_order_release);
    recount_hidden_slots();
}

void set_hidden_slot(std::size_t index, void* obj) noexcept {
    if (obj)
        set_hidden_slot_objs(index, &obj, 1);
    else
        set_hidden_slot_objs(index, nullptr, 0);
}

void clear_all_hidden_slots() noexcept {
    for (std::size_t i = 0; i < kMaxHiddenObjs; ++i)
        gHiddenSlots[i].store(0, std::memory_order_release);
    gHiddenCount.store(0, std::memory_order_release);
}

void set_backup_slot_objs(std::size_t index, void* const* objs, std::size_t obj_count) noexcept {
    if (index >= map_edit_wire::kMaxEdits)
        return;
    const std::size_t base = index * kMaxTrackedPerSlot;
    const std::size_t n = objs ? std::min<std::size_t>(obj_count, kMaxTrackedPerSlot) : 0u;
    for (std::size_t i = 0; i < n; ++i)
        gBackupObjs[base + i].store(reinterpret_cast<std::uintptr_t>(objs[i]),
                                    std::memory_order_release);
    for (std::size_t i = n; i < kMaxTrackedPerSlot; ++i)
        gBackupObjs[base + i].store(0, std::memory_order_release);
    std::uint32_t count = 0;
    for (std::size_t i = 0; i < kMaxBackupObjs; ++i)
        if (gBackupObjs[i].load(std::memory_order_relaxed) != 0)
            ++count;
    gBackupCount.store(count, std::memory_order_release);
}

void set_backup_slot_obj(std::size_t index, void* obj) noexcept {
    if (obj)
        set_backup_slot_objs(index, &obj, 1);
    else
        set_backup_slot_objs(index, nullptr, 0);
}

void clear_all_backup_slots() noexcept {
    for (std::size_t i = 0; i < kMaxBackupObjs; ++i)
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
    for (auto& p : gProbes)
        if (p.occupied && (!keep_world || p.world_ptr != keep_world))
            p = ObservedProbe{};
    for (auto& e : gEmissives)
        if (e.occupied && (!keep_world || e.world_ptr != keep_world))
            e = ObservedProbe{};
}

void clear_bulk_lights_no_write() noexcept {
    for (std::size_t i = 0; i < gBulkCount && i < kMaxBulkLightBackups; ++i) {
        gBulkLights[i] = BulkLightBackup{};
        gBulkBackupObjs[i].store(0, std::memory_order_release);
    }
    gBulkCount = 0;
    gBulkBackupCount.store(0, std::memory_order_release);
    gBulkActive.store(false, std::memory_order_release);
}

void drop_all_backups_no_write() noexcept {
    for (auto& b : gBackups) {
        release_backup_bone_pools_locked(b);
        b = MapBackup{};
    }
    for (auto& slot : gBonePools)
        slot = BonePoolSlot{};
    clear_all_backup_slots();
    clear_all_hidden_slots();
    clear_bulk_lights_no_write();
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
                  const float maxs[3], float& out_t_enter, float& out_t_exit) noexcept {
    float tmin = -1.0e12f;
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
    out_t_enter = tmin;
    out_t_exit = tmax;
    return std::isfinite(out_t_enter) && std::isfinite(out_t_exit);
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

// Inserts or merges a live scene light object into gLamps (caller holds gCacheLock).
void register_lamp_locked(std::uintptr_t ent, const float pos[3], float radius,
                          void* scene_light_obj, std::uint8_t light_kind, void* world_ptr,
                          std::uint32_t world_gen, std::uint32_t frame) noexcept {
    const float rad = (std::isfinite(radius) && radius > 1.0f) ? std::min(radius, 16384.0f) : 256.0f;
    const float group_tol2 = kLampFrustumGroupTolHU * kLampFrustumGroupTolHU;

    std::size_t empty_idx = kMaxObservedLamps;
    std::size_t oldest_idx = 0;
    std::uint32_t oldest_frame = 0xFFFFFFFFu;

    for (std::size_t i = 0; i < kMaxObservedLamps; ++i) {
        auto& slot = gLamps[i];
        if (slot.occupied && slot.world_ptr == world_ptr) {
            bool same_lamp = (ent != 0 && slot.ent == ent);
            if (!same_lamp && scene_light_obj != nullptr) {
                for (std::uint8_t fi = 0; fi < slot.obj_count && fi < kMaxLampFrusta; ++fi) {
                    if (slot.objs[fi] == scene_light_obj) {
                        same_lamp = true;
                        break;
                    }
                }
            }
            if (!same_lamp && slot.light_kind == light_kind) {
                const float dx = slot.orig_pos[0] - pos[0];
                const float dy = slot.orig_pos[1] - pos[1];
                const float dz = slot.orig_pos[2] - pos[2];
                if (dx * dx + dy * dy + dz * dz <= group_tol2)
                    same_lamp = true;
            }
            if (same_lamp) {
                slot.last_seen_frame = frame;
                slot.world_generation = world_gen;
                if (rad > slot.radius)
                    slot.radius = rad;
                if (scene_light_obj) {
                    bool have_ptr = false;
                    for (std::uint8_t fi = 0; fi < slot.obj_count && fi < kMaxLampFrusta; ++fi) {
                        if (slot.objs[fi] == scene_light_obj) {
                            have_ptr = true;
                            break;
                        }
                    }
                    if (!have_ptr && slot.obj_count < kMaxLampFrusta)
                        slot.objs[slot.obj_count++] = scene_light_obj;
                }
                return;
            }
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
    lamp.light_kind = light_kind;
    lamp.ent = ent;
    lamp.obj_count = 0;
    if (scene_light_obj)
        lamp.objs[lamp.obj_count++] = scene_light_obj;
    lamp.world_ptr = world_ptr;
    lamp.world_generation = world_gen;
    lamp.last_seen_frame = frame;
    for (int a = 0; a < 3; ++a)
        lamp.orig_pos[a] = pos[a];
    lamp.radius = rad;
    const float sz[3] = {rad, rad, rad};
    lamp.piece_key = map_edit_wire::make_piece_key(map_edit_wire::kKindLamp, pos, sz);
    gLamps[target] = lamp;
}

void register_probe_locked(void* obj, void* world_ptr, std::uint32_t world_gen,
                           std::uint32_t frame) noexcept {
    std::size_t empty_idx = kMaxObservedProbes;
    std::size_t oldest_idx = 0;
    std::uint32_t oldest_frame = 0xFFFFFFFFu;
    for (std::size_t i = 0; i < kMaxObservedProbes; ++i) {
        auto& slot = gProbes[i];
        if (slot.occupied && slot.obj == obj && slot.world_ptr == world_ptr) {
            slot.world_generation = world_gen;
            slot.last_seen_frame = frame;
            return;
        }
        if (!slot.occupied) {
            if (empty_idx == kMaxObservedProbes)
                empty_idx = i;
        } else if (slot.last_seen_frame < oldest_frame) {
            oldest_frame = slot.last_seen_frame;
            oldest_idx = i;
        }
    }
    const std::size_t target = (empty_idx != kMaxObservedProbes) ? empty_idx : oldest_idx;
    gProbes[target] = ObservedProbe{true, obj, world_ptr, world_gen, frame};
}

void register_emissive_locked(void* obj, void* world_ptr, std::uint32_t world_gen,
                              std::uint32_t frame) noexcept {
    std::size_t empty_idx = kMaxObservedEmissives;
    std::size_t oldest_idx = 0;
    std::uint32_t oldest_frame = 0xFFFFFFFFu;
    for (std::size_t i = 0; i < kMaxObservedEmissives; ++i) {
        auto& slot = gEmissives[i];
        if (slot.occupied && slot.obj == obj && slot.world_ptr == world_ptr) {
            slot.world_generation = world_gen;
            slot.last_seen_frame = frame;
            return;
        }
        if (!slot.occupied) {
            if (empty_idx == kMaxObservedEmissives)
                empty_idx = i;
        } else if (slot.last_seen_frame < oldest_frame) {
            oldest_frame = slot.last_seen_frame;
            oldest_idx = i;
        }
    }
    const std::size_t target = (empty_idx != kMaxObservedEmissives) ? empty_idx : oldest_idx;
    gEmissives[target] = ObservedProbe{true, obj, world_ptr, world_gen, frame};
}

// Inserts or refreshes a verified renderable map piece into gObjects (caller holds gCacheLock).
void register_piece_locked(void* obj, const RawObjectRead& raw, std::uint8_t piece_class,
                           std::uint32_t owner, std::uint32_t frame, bool from_world_scan,
                           std::uint32_t scan_epoch) noexcept {
    if (!raw.has_bounds || !finite3(raw.mins) || !finite3(raw.maxs))
        return;
    for (int a = 0; a < 3; ++a)
        if (raw.mins[a] > raw.maxs[a])
            return;
    const float diag = aabb_diag(raw.mins, raw.maxs);
    const float min_diag = gSceneBase.load(std::memory_order_acquire) ? 4.0f : 1.0f;
    if (!std::isfinite(diag) || diag < min_diag)
        return;

    // Skip already-disabled objects on live maps unless Dolly owns their backup.
    // Static CSceneObject and CAggregateSceneObject entries frequently initialize
    // object_flags (obj + 0x90) to 0 without kObjectFlagVisible, and live
    // CSceneAnimatableObject props legitimately use bit 0x10 on obj + 0xB2 while
    // visible, so only reject the explicit kObjectTypeDisabledBit flag here.
    if (gSceneBase.load(std::memory_order_acquire) && !is_backed_up_obj(obj)) {
        if ((raw.type_flags & kObjectTypeDisabledBit) != 0)
            return;
        if ((raw.type_flags & kObjectTypeOverlay) != 0)
            return;
        if (raw.model_name[0] && is_excluded_fx_model_name(raw.model_name))
            return;
    }

    const std::size_t base = ptr_hash(obj) & kCacheMask;
    std::size_t empty_slot = kMaxObservedObjects;
    std::size_t evict_slot = kMaxObservedObjects;
    std::uint32_t oldest_frame = 0xFFFFFFFFu;

    for (std::size_t step = 0; step < kProbeWindow; ++step) {
        const std::size_t idx = (base + step) & kCacheMask;
        auto& slot = gObjects[idx];
        if (slot.occupied && slot.obj == obj && slot.world_ptr == raw.world_ptr) {
            slot.owner = owner;
            slot.piece_class = piece_class;
            slot.last_seen_frame = frame;
            if (from_world_scan) {
                slot.from_world_scan = true;
                slot.scan_epoch = scan_epoch;
            }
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
    entry.from_world_scan = from_world_scan;
    entry.piece_class = piece_class;
    entry.obj = obj;
    entry.world_ptr = raw.world_ptr;
    entry.owner = owner;
    entry.last_seen_frame = frame;
    entry.scan_epoch = scan_epoch;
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

struct MatchResult {
    void* obj = nullptr;
    void* light_objs[kMaxLampFrusta]{};
    std::uint8_t light_count = 0;
    std::uint8_t light_kind = kLightSynthetic;
    bool is_light = false;
    bool movable = true;
    float pivot_pos[3]{};
};

// Finds a live individual observed piece or multi-frustum lamp in `world` by
// exact piece_key or <= 4 HU position + size tolerance fallback.
bool find_observed_for_row(const map_edit_wire::Row& row, void* world,
                           std::uint32_t world_generation, MatchResult& out) noexcept {
    const bool want_light = (row.kind == map_edit_wire::kKindLamp);
    while (gCacheLock.test_and_set(std::memory_order_acquire)) {
    }
    struct Unlock {
        ~Unlock() { gCacheLock.clear(std::memory_order_release); }
    } unlock;

    if (want_light) {
        const ObservedLamp* best_lamp = nullptr;
        float best_d2 = kRematchPosToleranceHU * kRematchPosToleranceHU + 1e-3f;
        for (const auto& l : gLamps) {
            if (!l.occupied || l.obj_count == 0 || !l.objs[0])
                continue;
            if (!l.world_ptr || l.world_ptr != world)
                continue;
            if (l.world_generation != 0u && l.world_generation != world_generation)
                continue;
            if (is_dolly_owned_fast(l.objs[0]))
                continue;
            if (l.piece_key == row.piece_key) {
                best_lamp = &l;
                break;
            }
            const float dx = l.orig_pos[0] - row.orig_pos[0];
            const float dy = l.orig_pos[1] - row.orig_pos[1];
            const float dz = l.orig_pos[2] - row.orig_pos[2];
            const float d2 = dx * dx + dy * dy + dz * dz;
            if (d2 <= best_d2) {
                best_d2 = d2;
                best_lamp = &l;
            }
        }
        if (best_lamp) {
            out.obj = best_lamp->objs[0];
            out.light_count = best_lamp->obj_count;
            out.light_kind = best_lamp->light_kind;
            for (std::uint8_t fi = 0; fi < best_lamp->obj_count && fi < kMaxLampFrusta; ++fi)
                out.light_objs[fi] = best_lamp->objs[fi];
            out.is_light = true;
            for (int a = 0; a < 3; ++a)
                out.pivot_pos[a] = best_lamp->orig_pos[a];
            return true;
        }
    }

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
    out.movable = is_piece_class_movable(best_obj->piece_class);
    for (int a = 0; a < 3; ++a)
        out.pivot_pos[a] = best_obj->orig_pos[a];
    return true;
}

} // namespace

void set_scene_module_base(std::uintptr_t scene_base) noexcept {
    if (!scene_base) {
        reset_runtime_vtables_to_defaults();
        gSceneBase.store(0, std::memory_order_release);
        return;
    }
    std::uintptr_t rdata_va = 0, data_va = 0;
    std::size_t rdata_size = 0, data_size = 0;
    if (seh_probe_pe_sections(scene_base, rdata_va, rdata_size, data_va, data_size)) {
        std::uintptr_t resolved[10]{};
        seh_resolve_scene_vtables_rtti(scene_base, rdata_va, rdata_size, data_va, data_size,
                                       resolved);
        gRtVtableAggregateObject.store(resolved[0], std::memory_order_release);
        gRtVtableSceneObject.store(resolved[1], std::memory_order_release);
        gRtVtableAnimatableObject.store(resolved[2], std::memory_order_release);
        gRtVtableClutterObject.store(resolved[3], std::memory_order_release);
        gRtVtableInstancedMeshObject.store(resolved[4], std::memory_order_release);
        gRtVtableMeshBuilderObject.store(resolved[5], std::memory_order_release);
        gRtVtableBarnLightObject.store(resolved[6], std::memory_order_release);
        gRtVtableLightProbeVolumeObject.store(resolved[7], std::memory_order_release);
        gRtVtableFarfieldProbeVolumeObject.store(resolved[8], std::memory_order_release);
        gRtVtableLightObject.store(resolved[9], std::memory_order_release);
    } else {
        reset_runtime_vtables_to_defaults();
    }
    gSceneBase.store(scene_base, std::memory_order_release);
}

void set_cvar_resolver(FindCvarDataFn fn) noexcept {
    gCvarResolver.store(fn, std::memory_order_release);
}

bool is_excluded_fx_model_name(const char* name) noexcept {
    if (!name || !name[0])
        return false;
    char low[128]{};
    std::size_t n = 0;
    while (n + 1 < sizeof(low) && name[n]) {
        unsigned char c = static_cast<unsigned char>(name[n]);
        if (c == '\\')
            c = '/';
        else if (c >= 'A' && c <= 'Z')
            c = static_cast<unsigned char>(c - 'A' + 'a');
        low[n++] = static_cast<char>(c);
    }
    low[n] = '\0';
    static constexpr const char* kPatterns[] = {
        "smoke",
        "steam_blob",
        "steam_card",
        "steam_column",
        "fog_plane",
        "fog_cube",
        "fog_card",
        "funnelcloud",
        "pollution_cloud",
        "cloudtest",
        "models/effects/",
        "models/particle/",
        "blockout_glow",
        "mesh_overlay",
        "factory_dust",
        "fx_model",
    };
    for (const char* pat : kPatterns) {
        if (std::strstr(low, pat) != nullptr)
            return true;
    }
    return false;
}

bool is_emissive_window_model_name(const char* name) noexcept {
    if (!name || !name[0])
        return false;
    char low[192]{};
    std::size_t n = 0;
    while (n + 1 < sizeof(low) && name[n]) {
        unsigned char c = static_cast<unsigned char>(name[n]);
        if (c == '\\')
            c = '/';
        else if (c >= 'A' && c <= 'Z')
            c = static_cast<unsigned char>(c - 'A' + 'a');
        low[n++] = static_cast<char>(c);
    }
    low[n] = '\0';

    // Never hide structural frames, unlit glass, cars, poles, metal props, or magic liquids.
    static constexpr const char* kDeny[] = {
        "unlit",        "satellite",   "_off",      "frame",     "window_board",
        "board_sign",   "cardboard",   "drape",     "snowdrift", "awning",
        "car_",         "_car",        "taxi",      "vehicle",   "truck",
        "van_",         "_pole",       "pole_",     "_post",     "scaffold",
        "metal",        "artifact",    "liquid",
    };
    for (const char* bad : kDeny) {
        if (std::strstr(low, bad) != nullptr)
            return false;
    }

    static constexpr const char* kAllow[] = {
        "_illum",
        "_emissive",
        "_neon",
        "neonsign",
        "neon_sign",
        "_lit_",
        "_lit.",
        "lit_window",
        "window_lit",
        "windows_01_on",
        "window_on",
        "window_glow",
        "sign_glow",
        "_glow_",
        "_glow.",
        "_bulb_",
        "blockout_glow",
        "lamp_02_light",
        "lightbox_tintable",
    };
    for (const char* pat : kAllow) {
        if (std::strstr(low, pat) != nullptr)
            return true;
    }
    // Also match trailing emissive suffixes without trailing index/extension.
    static constexpr const char* kSuffixes[] = {"_lit", "_glow", "_illum", "_neon", "_emissive"};
    for (const char* suf : kSuffixes) {
        const std::size_t slen = std::strlen(suf);
        if (n >= slen && std::memcmp(low + (n - slen), suf, slen) == 0)
            return true;
    }
    return false;
}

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
    const double R[3][3] = {
        {axes.forward[0], -axes.right[0], axes.up[0]},
        {axes.forward[1], -axes.right[1], axes.up[1]},
        {axes.forward[2], -axes.right[2], axes.up[2]},
    };

    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            const double sum = R[r][0] * double(orig_matrix[0][c]) +
                               R[r][1] * double(orig_matrix[1][c]) +
                               R[r][2] * double(orig_matrix[2][c]);
            out_matrix[r][c] = float(double(s) * sum);
        }
    }

    const double dt[3] = {
        double(orig_matrix[0][3]) - double(pivot_pos[0]),
        double(orig_matrix[1][3]) - double(pivot_pos[1]),
        double(orig_matrix[2][3]) - double(pivot_pos[2]),
    };
    for (int r = 0; r < 3; ++r) {
        const double rot = R[r][0] * dt[0] + R[r][1] * dt[1] + R[r][2] * dt[2];
        out_matrix[r][3] = float(double(s) * rot + double(target_pos[r]));
    }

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

void scan_scene_world(void* world, std::uint32_t frame) noexcept {
    if (!valid_pointer(world) || !gSceneBase.load(std::memory_order_acquire))
        return;
    const std::uint32_t latest = gLatestFrame.load(std::memory_order_relaxed);
    const std::uint32_t f = std::max<std::uint32_t>(std::max(frame, latest), 1u);
    if (f > latest)
        gLatestFrame.store(f, std::memory_order_relaxed);
    const std::uint32_t world_gen = gActiveWorldGen.load(std::memory_order_acquire);
    const std::uint32_t epoch = gScanEpoch.fetch_add(1, std::memory_order_acq_rel) + 1u;

    while (gCacheLock.test_and_set(std::memory_order_acquire)) {
    }
    struct Unlock {
        ~Unlock() { gCacheLock.clear(std::memory_order_release); }
    } unlock;

    bool scanned_any = false;
    static constexpr std::size_t kLists[2]{kWorldStaticList, kWorldDynamicList};
    for (std::size_t list_off : kLists) {
        std::uint32_t count = 0;
        const unsigned char* entries = nullptr;
        if (!seh_read_world_list(world, list_off, count, entries))
            continue;
        scanned_any = true;
        for (std::uint32_t i = 0; i < count; ++i) {
            void* obj = nullptr;
            float entry_mins[3]{};
            float entry_maxs[3]{};
            if (!seh_read_world_entry(entries, i, obj, entry_mins, entry_maxs))
                continue;
            if (is_dolly_owned_fast(obj))
                continue;
            RawObjectRead raw{};
            if (!seh_read_object_info(obj, raw) || raw.world_ptr != world)
                continue;
            if (!raw.has_bounds && finite3(entry_mins) && finite3(entry_maxs) &&
                entry_mins[0] <= entry_maxs[0] && entry_mins[1] <= entry_maxs[1] &&
                entry_mins[2] <= entry_maxs[2]) {
                for (int a = 0; a < 3; ++a) {
                    raw.mins[a] = entry_mins[a];
                    raw.maxs[a] = entry_maxs[a];
                }
                raw.has_bounds = true;
            }
            if (is_hero_owner_fast(raw.owner))
                continue;
            bool is_light = false;
            std::uint8_t light_kind = kLightSynthetic;
            std::uint8_t piece_class = kPieceUnknown;
            if (!classify_vtable(raw.vtable, is_light, light_kind, piece_class))
                continue;
            if (is_light) {
                const bool backed = is_backed_up_obj(obj);
                const bool disabled = (raw.type_flags & kObjectTypeDisabledBit) != 0;
                if (light_kind == kLightProbe) {
                    if (!backed && disabled)
                        continue;
                    register_probe_locked(obj, world, world_gen, f);
                    continue;
                }
                const bool zero_col = (raw.light_color[0] <= 1e-5f && raw.light_color[1] <= 1e-5f &&
                                       raw.light_color[2] <= 1e-5f);
                if (!backed && (disabled || zero_col))
                    continue;
                float lpos[3]{raw.matrix[0][3], raw.matrix[1][3], raw.matrix[2][3]};
                if (!finite3(lpos) ||
                    (std::abs(lpos[0]) < 1e-3f && std::abs(lpos[1]) < 1e-3f &&
                     std::abs(lpos[2]) < 1e-3f && raw.has_bounds)) {
                    lpos[0] = 0.5f * (raw.mins[0] + raw.maxs[0]);
                    lpos[1] = 0.5f * (raw.mins[1] + raw.maxs[1]);
                    lpos[2] = 0.5f * (raw.mins[2] + raw.maxs[2]);
                }
                if (!finite3(lpos))
                    continue;
                register_lamp_locked(0, lpos, raw.light_range, obj, light_kind, world, world_gen,
                                     f);
            } else {
                // In CSceneWorld's dynamic list (+0xC0), real map entities (prop_dynamic,
                // prop_physics, func_brush, breakables) always carry a valid CHandle owner,
                // whereas particles.dll C_OP_RenderModels smoke/steam/debris swarms spawn
                // ownerless dynamic CSceneAnimatableObject/CSceneObject instances. Static
                // worldnode props live in kWorldStaticList (+0xA0) and stay unaffected.
                if (list_off == kWorldDynamicList && !is_backed_up_obj(obj) &&
                    (raw.owner == 0u || raw.owner == kNoOwner))
                    continue;
                if (raw.model_name[0] && is_emissive_window_model_name(raw.model_name) &&
                    (is_backed_up_obj(obj) || (raw.type_flags & kObjectTypeDisabledBit) == 0)) {
                    register_emissive_locked(obj, world, world_gen, f);
                }
                register_piece_locked(obj, raw, piece_class, raw.owner, f, true, epoch);
            }
        }
    }
    if (scanned_any) {
        for (auto& o : gObjects) {
            if (o.occupied && o.from_world_scan && o.world_ptr == world && o.scan_epoch != epoch &&
                !is_backed_up_obj(o.obj)) {
                o = ObservedObject{};
            }
        }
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
    if (!seh_read_object_info(obj, raw))
        return;
    bool is_light = false;
    std::uint8_t light_kind = kLightSynthetic;
    std::uint8_t piece_class = kPieceUnknown;
    if (!classify_vtable(raw.vtable, is_light, light_kind, piece_class) || is_light)
        return;
    if (raw.model_name[0] && is_emissive_window_model_name(raw.model_name) &&
        (is_backed_up_obj(obj) || (raw.type_flags & kObjectTypeDisabledBit) == 0)) {
        const std::uint32_t wg = gActiveWorldGen.load(std::memory_order_acquire);
        register_emissive_locked(obj, raw.world_ptr, wg, frame);
    }
    register_piece_locked(obj, raw, piece_class, owner, frame, false, 0u);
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

    std::uint8_t light_kind = kLightSynthetic;
    if (valid_pointer(scene_light_obj) && gSceneBase.load(std::memory_order_acquire)) {
        RawObjectRead raw{};
        if (!seh_read_object_info(scene_light_obj, raw))
            return;
        bool is_light = false;
        std::uint8_t pc = kPieceUnknown;
        if (!classify_vtable(raw.vtable, is_light, light_kind, pc) || !is_light ||
            light_kind == kLightProbe)
            return;
        if (!is_backed_up_obj(scene_light_obj)) {
            if ((raw.type_flags & kObjectTypeDisabledBit) != 0 ||
                (raw.light_color[0] <= 1e-5f && raw.light_color[1] <= 1e-5f &&
                 raw.light_color[2] <= 1e-5f))
                return;
        }
    }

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
    register_lamp_locked(ent, pos, radius, scene_light_obj, light_kind, resolved_world, world_gen,
                         f);
}

bool is_object_hidden(void* obj) noexcept {
    if (!obj)
        return false;
    if (gHiddenCount.load(std::memory_order_acquire) == 0)
        return false;
    const auto addr = reinterpret_cast<std::uintptr_t>(obj);
    for (std::size_t i = 0; i < kMaxHiddenObjs; ++i)
        if (gHiddenSlots[i].load(std::memory_order_relaxed) == addr)
            return true;
    return false;
}

bool is_piece_movable(std::uint64_t piece_key) noexcept {
    if (!piece_key)
        return true;
    if (!gSyncLock.test_and_set(std::memory_order_acquire)) {
        for (const auto& b : gBackups) {
            if (b.active && !b.is_light && b.piece_key == piece_key) {
                const bool mv = b.movable;
                gSyncLock.clear(std::memory_order_release);
                return mv;
            }
        }
        gSyncLock.clear(std::memory_order_release);
    }
    void* active_world = gActiveWorld.load(std::memory_order_acquire);
    if (!gCacheLock.test_and_set(std::memory_order_acquire)) {
        for (const auto& o : gObjects) {
            if (!o.occupied || o.is_light)
                continue;
            if (active_world && o.world_ptr != active_world)
                continue;
            if (o.piece_key == piece_key) {
                const bool mv = is_piece_class_movable(o.piece_class);
                gCacheLock.clear(std::memory_order_release);
                return mv;
            }
        }
        gCacheLock.clear(std::memory_order_release);
    }
    return true;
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

    // Validate the GPU depth surface hit against the current cursor ray so a
    // 1-frame-stale readback during fast mouse sweeps never steals a pick.
    bool use_depth = false;
    float depth_dist = 0.0f;
    if (depth_hit_valid && depth_hit_world && finite3(depth_hit_world)) {
        const float dx = depth_hit_world[0] - ray_origin[0];
        const float dy = depth_hit_world[1] - ray_origin[1];
        const float dz = depth_hit_world[2] - ray_origin[2];
        const float proj = dx * ndir[0] + dy * ndir[1] + dz * ndir[2];
        const float dlen = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (proj > 1.0f && dlen <= 32768.0f) {
            const float px = dx - proj * ndir[0];
            const float py = dy - proj * ndir[1];
            const float pz = dz - proj * ndir[2];
            const float perp = std::sqrt(px * px + py * py + pz * pz);
            if (perp <= std::max(32.0f, dlen * 0.06f)) {
                use_depth = true;
                depth_dist = dlen;
            }
        }
    }

    void* active_world = gActiveWorld.load(std::memory_order_acquire);
    const std::uint32_t latest_frame = gLatestFrame.load(std::memory_order_relaxed);

    while (gCacheLock.test_and_set(std::memory_order_acquire)) {
    }
    struct Unlock {
        ~Unlock() { gCacheLock.clear(std::memory_order_release); }
    } unlock;

    // Separate best movable prop vs baked architecture chunk, strictly occluded
    // by the camera depth hit so rays never punch through walls/props halfway
    // across the map.
    struct Best {
        bool found = false;
        float metric_a = 1.0e30f; // volume for depth hit, t_enter for ray hit
        float metric_b = 1.0e30f; // center dist2 for depth hit, volume for ray hit
        float dist = 0.0f;
        ObservedObject obj{};
    };
    Best prop_depth{}, arch_depth{}, prop_ray{}, arch_ray{};

    for (const auto& o : gObjects) {
        if (!o.occupied || o.is_light)
            continue;
        if (active_world && o.world_ptr != active_world)
            continue;
        if (!o.from_world_scan && latest_frame > kStaleFrameWindow &&
            o.last_seen_frame + kStaleFrameWindow < latest_frame)
            continue;
        if (is_dolly_owned_fast(o.obj) || is_hero_owner_fast(o.owner) || is_object_hidden(o.obj))
            continue;
        const bool is_arch = (o.piece_class == kPieceArchitecture);
        const float max_diag = is_arch ? kMaxPickableArchDiag : kMaxPickableHullDiag;
        const float diag = aabb_diag(o.live_mins, o.live_maxs);
        if (!std::isfinite(diag) || diag < 1.0f || diag > max_diag)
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
            Best& dst = is_arch ? arch_depth : prop_depth;
            if (!dst.found || vol < dst.metric_a * 0.999f ||
                (std::abs(vol - dst.metric_a) <= dst.metric_a * 0.001f && ctr_d2 < dst.metric_b)) {
                dst.found = true;
                dst.metric_a = vol;
                dst.metric_b = ctr_d2;
                dst.obj = o;
                dst.dist = depth_dist;
            }
        }

        float t_enter = 0.0f;
        float t_exit = 0.0f;
        if (ray_aabb_hit(ray_origin, ndir, o.live_mins, o.live_maxs, t_enter, t_exit)) {
            // Reject giant enclosing boxes the camera is currently standing inside.
            if (t_enter <= 0.0f && diag > 1200.0f)
                continue;
            const float hit_t = t_enter > 0.0f ? t_enter : t_exit;
            if (use_depth) {
                // Back-occlusion only: never pick objects hidden behind a solid near
                // depth surface, while always keeping visible props in front of a far
                // background wall selectable even if the 1-pixel depth probe slipped past.
                if (t_enter > depth_dist + kDepthOccludeSlackHU)
                    continue;
            } else {
                if (hit_t > kMaxRayPickDistHU)
                    continue;
            }
            Best& dst = is_arch ? arch_ray : prop_ray;
            const bool closer = !dst.found || (hit_t + 2.0f < dst.metric_a) ||
                                (std::abs(hit_t - dst.metric_a) <= 2.0f && vol < dst.metric_b);
            if (closer) {
                dst.found = true;
                dst.metric_a = hit_t;
                dst.metric_b = vol;
                dst.dist = hit_t;
                dst.obj = o;
            }
        }
    }

    const Best* win = nullptr;
    if (prop_depth.found) {
        win = &prop_depth;
    } else if (arch_depth.found) {
        // Only let a movable prop beat an architecture depth hit if the prop is genuinely
        // in front of the background wall that the 1-pixel depth probe slipped onto.
        win = (prop_ray.found && prop_ray.dist + 12.0f < depth_dist) ? &prop_ray : &arch_depth;
    } else if (prop_ray.found && arch_ray.found) {
        // Respect occlusion: a nearer wall/chunk in front beats a prop far behind it.
        win = (arch_ray.dist + 24.0f < prop_ray.dist) ? &arch_ray : &prop_ray;
    } else if (prop_ray.found) {
        win = &prop_ray;
    } else if (arch_ray.found) {
        win = &arch_ray;
    } else {
        return false;
    }

    const ObservedObject& w = win->obj;
    out_candidate.piece_key = w.piece_key;
    out_candidate.kind = map_edit_wire::kKindPiece;
    out_candidate.piece_class = w.piece_class;
    out_candidate.part_count = 1;
    out_candidate.movable = is_piece_class_movable(w.piece_class);
    out_candidate.is_light = false;
    out_candidate.scene_object = w.obj;
    out_candidate.entity_ptr = 0;
    for (int a = 0; a < 3; ++a) {
        out_candidate.orig_pos[a] = w.orig_pos[a];
        out_candidate.orig_size[a] = w.orig_size[a];
        out_candidate.mins[a] = w.live_mins[a];
        out_candidate.maxs[a] = w.live_maxs[a];
    }
    out_candidate.hit_distance = win->dist;
    return true;
}

std::size_t snapshot_visible_pieces(const float cam_pos[3], const float cam_angles[3],
                                    float horizontal_fov_deg, float viewport_w, float viewport_h,
                                    float max_dist, VisiblePiece* out_pieces,
                                    std::size_t capacity) noexcept {
    if (!cam_pos || !cam_angles || !out_pieces || !capacity || !finite3(cam_pos) ||
        !finite3(cam_angles) || !(viewport_w > 1.0f) || !(viewport_h > 1.0f))
        return 0;
    const float fov = std::clamp(std::isfinite(horizontal_fov_deg) ? horizontal_fov_deg : 90.0f,
                                 5.0f, 175.0f);
    const float tan_x = float(std::tan(double(fov) * kPi / 360.0));
    const float tan_y = tan_x * (viewport_h / viewport_w);
    const auto axes = dolly::source_axes(cam_angles[0], cam_angles[1], cam_angles[2]);
    const float dist_limit = (std::isfinite(max_dist) && max_dist > 1.0f) ? max_dist : 2400.0f;
    void* active_world = gActiveWorld.load(std::memory_order_acquire);
    const std::uint32_t latest_frame = gLatestFrame.load(std::memory_order_relaxed);

    constexpr std::size_t kMaxCap = 256;
    const std::size_t cap = std::min(capacity, kMaxCap);
    VisiblePiece best[kMaxCap]{};
    std::size_t count = 0;

    while (gCacheLock.test_and_set(std::memory_order_acquire)) {
    }
    for (const auto& o : gObjects) {
        if (!o.occupied || o.is_light)
            continue;
        if (active_world && o.world_ptr != active_world)
            continue;
        if (!o.from_world_scan && latest_frame > kStaleFrameWindow &&
            o.last_seen_frame + kStaleFrameWindow < latest_frame)
            continue;
        if (is_dolly_owned_fast(o.obj) || is_hero_owner_fast(o.owner) || is_object_hidden(o.obj))
            continue;
        const bool is_arch = (o.piece_class == kPieceArchitecture);
        const float diag = aabb_diag(o.live_mins, o.live_maxs);
        const float min_d = is_arch ? 16.0f : 6.0f;
        const float max_d = is_arch ? kMaxVisibleOverlayArchDiag : kMaxPickableHullDiag;
        if (!std::isfinite(diag) || diag < min_d || diag > max_d)
            continue;

        const float ctr[3]{
            0.5f * (o.live_mins[0] + o.live_maxs[0]),
            0.5f * (o.live_mins[1] + o.live_maxs[1]),
            0.5f * (o.live_mins[2] + o.live_maxs[2]),
        };
        float sx = 0.0f, sy = 0.0f, dist = 0.0f;
        if (!project_world_point(ctr, cam_pos, axes, tan_x, tan_y, viewport_w, viewport_h, sx, sy,
                                 dist))
            continue;
        if (dist > dist_limit)
            continue;
        if (sx < -64.0f || sx > viewport_w + 64.0f || sy < -64.0f || sy > viewport_h + 64.0f)
            continue;

        if (count == cap && dist >= best[count - 1].distance)
            continue;

        VisiblePiece vp{};
        vp.piece_key = o.piece_key;
        vp.piece_class = o.piece_class;
        vp.movable = is_piece_class_movable(o.piece_class);
        vp.hidden = false;
        vp.scene_object = o.obj;
        for (int a = 0; a < 3; ++a) {
            vp.orig_pos[a] = o.orig_pos[a];
            vp.orig_size[a] = o.orig_size[a];
            vp.mins[a] = o.live_mins[a];
            vp.maxs[a] = o.live_maxs[a];
        }
        vp.screen_x = sx;
        vp.screen_y = sy;
        vp.distance = dist;

        std::size_t pos = count < cap ? count++ : (cap - 1);
        while (pos > 0 && vp.distance < best[pos - 1].distance) {
            best[pos] = best[pos - 1];
            --pos;
        }
        best[pos] = vp;
    }
    gCacheLock.clear(std::memory_order_release);

    for (std::size_t i = 0; i < count; ++i)
        out_pieces[i] = best[i];
    return count;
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
    const float dist_limit = (std::isfinite(max_dist) && max_dist > 1.0f) ? max_dist : 8192.0f;
    void* active_world = gActiveWorld.load(std::memory_order_acquire);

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
        if (gSceneBase.load(std::memory_order_acquire) && (l.obj_count == 0 || !l.objs[0]))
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
        dst.scene_light_obj = l.obj_count ? l.objs[0] : nullptr;
        for (int a = 0; a < 3; ++a)
            dst.pos[a] = l.orig_pos[a];
        dst.radius = l.radius;
        dst.screen_x = sx;
        dst.screen_y = sy;
        dst.distance = dist;
        dst.muted = gBulkActive.load(std::memory_order_acquire) || is_key_muted(l.piece_key) ||
                    is_object_hidden(dst.scene_light_obj);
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
                                  BoundsRefreshFn bounds_refresh,
                                  BoundsRefreshFn light_bounds_refresh) noexcept {
    while (gSyncLock.test_and_set(std::memory_order_acquire)) {
    }
    struct Unlock {
        ~Unlock() { gSyncLock.clear(std::memory_order_release); }
    } unlock;

    void* prev_world = gActiveWorld.load(std::memory_order_acquire);
    const std::uint32_t prev_gen = gActiveWorldGen.load(std::memory_order_acquire);

    if (!world || world != prev_world || world_generation != prev_gen) {
        seh_set_map_lighting_cvars_muted(false);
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
            gStaleSkips.fetch_add(1, std::memory_order_relaxed);
            release_backup_bone_pools_locked(b);
            b = MapBackup{};
            set_backup_slot_obj(i, nullptr);
            set_hidden_slot(i, nullptr);
            continue;
        }
        const auto* row = find_desired_row(b.piece_key);
        if (!row || !row_has_effect(*row)) {
            seh_restore_backup_raw(b, world, scene, sync_flags, set_bounds, bounds_refresh,
                                   light_bounds_refresh);
            if (!b.is_light) {
                update_cached_live_bounds(b.part.obj, b.part.orig_mins, b.part.orig_maxs);
            }
            release_backup_bone_pools_locked(b);
            b = MapBackup{};
            set_backup_slot_obj(i, nullptr);
            set_hidden_slot(i, nullptr);
        }
    }

    // Pass 2: Match, backup-before-mutate, and apply every active desired row.
    for (std::uint32_t r_idx = 0; desired && r_idx < desired_count; ++r_idx) {
        const auto& row = desired->rows[r_idx];
        if (!row.piece_key || !row_has_effect(row))
            continue;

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
            if (is_backed_up_obj(match.obj))
                continue;
            auto& b = gBackups[free_idx];
            b = MapBackup{};
            if (match.is_light) {
                std::uint8_t captured = 0;
                for (std::uint8_t fi = 0; fi < match.light_count && fi < kMaxLampFrusta; ++fi) {
                    BackupSnapshot snap{};
                    if (!seh_capture_backup(match.light_objs[fi], true, match.light_kind, world,
                                            snap))
                        continue;
                    auto& dst = b.faces[captured++];
                    dst.obj = match.light_objs[fi];
                    dst.orig_object_flags = snap.object_flags;
                    dst.orig_type_flags = snap.type_flags;
                    dst.orig_render_byte = snap.render_byte;
                    dst.orig_barn_flags = snap.barn_flags;
                    dst.orig_light_cast_shadows = snap.light_cast_shadows;
                    dst.orig_obj_cast_shadows = snap.obj_cast_shadows;
                    for (int a = 0; a < 3; ++a) {
                        dst.orig_light_contrib[a] = snap.light_contrib[a];
                        dst.orig_color[a] = snap.light_color[a];
                    }
                }
                if (captured == 0) {
                    gStaleSkips.fetch_add(1, std::memory_order_relaxed);
                    continue;
                }
                b.active = true;
                b.is_light = true;
                b.movable = false;
                b.light_kind = match.light_kind;
                b.face_count = captured;
                b.piece_key = row.piece_key;
                b.uid = row.uid;
                b.obj = b.faces[0].obj;
                b.world_ptr = world;
                b.world_generation = world_generation;
                for (int a = 0; a < 3; ++a)
                    b.pivot_pos[a] = match.pivot_pos[a];
                void* face_ptrs[kMaxLampFrusta]{};
                for (std::uint8_t fi = 0; fi < b.face_count && fi < kMaxLampFrusta; ++fi)
                    face_ptrs[fi] = b.faces[fi].obj;
                set_backup_slot_objs(free_idx, face_ptrs, b.face_count);
            } else {
                BackupSnapshot snap{};
                if (!seh_capture_backup(match.obj, false, kLightSynthetic, world, snap)) {
                    gStaleSkips.fetch_add(1, std::memory_order_relaxed);
                    continue;
                }
                auto& dst = b.part;
                dst = PiecePartBackup{};
                dst.obj = match.obj;
                dst.is_animatable = seh_is_animatable_obj(match.obj);
                dst.bone_pool_idx = -1;
                if (match.movable && dst.is_animatable) {
                    const int pool_i = alloc_bone_pool_locked();
                    if (pool_i >= 0) {
                        if (seh_capture_animatable_bones(match.obj, world,
                                                         gBonePools[std::size_t(pool_i)])) {
                            dst.bone_pool_idx = pool_i;
                        } else {
                            int tmp = pool_i;
                            release_bone_pool_locked(tmp);
                        }
                    }
                }
                for (int a = 0; a < 3; ++a) {
                    dst.orig_mins[a] = snap.has_bounds
                                           ? snap.mins[a]
                                           : row.orig_pos[a] - 0.5f * row.orig_size[a];
                    dst.orig_maxs[a] = snap.has_bounds
                                           ? snap.maxs[a]
                                           : row.orig_pos[a] + 0.5f * row.orig_size[a];
                }
                std::memcpy(dst.orig_matrix, snap.matrix, sizeof(dst.orig_matrix));
                dst.orig_object_flags = snap.object_flags;
                dst.orig_type_flags = snap.type_flags;
                dst.orig_render_byte = snap.render_byte;
                b.active = true;
                b.is_light = false;
                b.movable = match.movable;
                b.piece_key = row.piece_key;
                b.uid = row.uid;
                b.obj = match.obj;
                b.world_ptr = world;
                b.world_generation = world_generation;
                for (int a = 0; a < 3; ++a)
                    b.pivot_pos[a] = match.pivot_pos[a];
                set_backup_slot_obj(free_idx, match.obj);
            }
            slot_idx = free_idx;
        }

        auto& b = gBackups[slot_idx];
        if (b.world_ptr != world || b.world_generation != world_generation) {
            gStaleSkips.fetch_add(1, std::memory_order_relaxed);
            continue;
        }
        const bool same = row_matches_applied(b, row);
        const bool need_xform_reenforce = same && seh_needs_transform_reenforce(b, world);
        if (same && !need_xform_reenforce && !seh_needs_mute_reenforce(b, world))
            continue;

        if (!b.is_light && b.movable && (!same || need_xform_reenforce)) {
            const auto& part = b.part;
            if (row.transformed) {
                float new_matrix[3][4]{};
                float new_mins[3]{};
                float new_maxs[3]{};
                compose_piece_transform(part.orig_matrix, b.pivot_pos, row.pos, row.angles,
                                        row.scale, part.orig_mins, part.orig_maxs, new_matrix,
                                        new_mins, new_maxs);
                if (part.bone_pool_idx >= 0 && std::size_t(part.bone_pool_idx) < kMaxBonePools) {
                    seh_write_transformed_bones(part.obj, world,
                                                gBonePools[std::size_t(part.bone_pool_idx)],
                                                b.pivot_pos, row.pos, row.angles, row.scale);
                }
                if (!seh_write_matrix_and_bounds(part.obj, world, new_matrix, new_mins, new_maxs,
                                                 true, scene, set_bounds, bounds_refresh)) {
                    gStaleSkips.fetch_add(1, std::memory_order_relaxed);
                    continue;
                }
                update_cached_live_bounds(part.obj, new_mins, new_maxs);
            } else if (b.applied_transformed) {
                if (part.bone_pool_idx >= 0 && std::size_t(part.bone_pool_idx) < kMaxBonePools) {
                    seh_restore_bones(part.obj, world, gBonePools[std::size_t(part.bone_pool_idx)]);
                }
                if (!seh_write_matrix_and_bounds(part.obj, world, part.orig_matrix, part.orig_mins,
                                                 part.orig_maxs, true, scene, set_bounds,
                                                 bounds_refresh)) {
                    gStaleSkips.fetch_add(1, std::memory_order_relaxed);
                    continue;
                }
                update_cached_live_bounds(part.obj, part.orig_mins, part.orig_maxs);
            }
        }

        if (b.is_light) {
            bool any_ok = false;
            for (std::uint8_t fi = 0; fi < b.face_count && fi < kMaxLampFrusta; ++fi) {
                any_ok |= seh_apply_light_face_mute(b.faces[fi], b.light_kind, world, row.hidden,
                                                    scene, sync_flags, light_bounds_refresh);
            }
            if (!any_ok) {
                gStaleSkips.fetch_add(1, std::memory_order_relaxed);
                continue;
            }
            void* face_ptrs[kMaxLampFrusta]{};
            for (std::uint8_t fi = 0; fi < b.face_count && fi < kMaxLampFrusta; ++fi)
                face_ptrs[fi] = b.faces[fi].obj;
            set_hidden_slot_objs(slot_idx, row.hidden ? face_ptrs : nullptr,
                                 row.hidden ? b.face_count : 0u);
        } else {
            const auto& part = b.part;
            if (!seh_apply_piece_visibility(part.obj, world, row.hidden, part.orig_object_flags,
                                            part.orig_type_flags, part.orig_render_byte, scene,
                                            sync_flags)) {
                gStaleSkips.fetch_add(1, std::memory_order_relaxed);
                continue;
            }
            set_hidden_slot(slot_idx, row.hidden ? part.obj : nullptr);
        }

        b.applied_hidden = row.hidden;
        b.applied_transformed = row.transformed;
        for (int a = 0; a < 3; ++a) {
            b.applied_pos[a] = row.pos[a];
            b.applied_angles[a] = row.angles[a];
        }
        b.applied_scale = row.scale;
    }

    // Pass 3: Bulk "All lights off" toggle over every live non-Dolly direct map light
    // (CSceneBarnLightObject + CSceneLightObject) PLUS baked lightmaps, map sunlight,
    // and stationary map lights. Leaves envmaps (CEnvMapSceneObject / lb_enable_envmaps),
    // light probes (CSceneLightProbeVolumeObject), and Dolly dynamic Stage lights
    // completely untouched so metallic props, cars, and lightposts keep normal PBR shading.
    const bool want_all_off = desired && desired->all_lights_off;
    if (want_all_off) {
        seh_set_map_lighting_cvars_muted(true);
        // Re-enforce drift on any already bulk-muted lamp frusta.
        for (std::size_t i = 0; i < gBulkCount && i < kMaxBulkLightBackups; ++i) {
            auto& bk = gBulkLights[i];
            if (!bk.active || bk.world_ptr != world || bk.world_generation != world_generation)
                continue;
            if (is_individual_backed_up_obj(bk.face.obj))
                continue;
            if (seh_needs_light_face_reenforce(bk.face, bk.light_kind, world)) {
                seh_apply_light_face_mute(bk.face, bk.light_kind, world, true, scene, sync_flags,
                                          light_bounds_refresh);
            }
        }
        struct LampRef {
            void* obj = nullptr;
            std::uint8_t kind = kLightSynthetic;
        };
        LampRef refs[kMaxBulkLightBackups]{};
        std::size_t ref_n = 0;
        while (gCacheLock.test_and_set(std::memory_order_acquire)) {
        }
        for (const auto& l : gLamps) {
            if (!l.occupied || l.world_ptr != world || l.obj_count == 0)
                continue;
            for (std::uint8_t fi = 0; fi < l.obj_count && fi < kMaxLampFrusta; ++fi) {
                void* p = l.objs[fi];
                if (!p || is_dolly_owned_fast(p))
                    continue;
                if (ref_n < kMaxBulkLightBackups)
                    refs[ref_n++] = {p, l.light_kind};
            }
        }
        for (const auto& pr : gProbes) {
            if (!pr.occupied || pr.world_ptr != world || !pr.obj)
                continue;
            if (is_dolly_owned_fast(pr.obj))
                continue;
            if (ref_n < kMaxBulkLightBackups)
                refs[ref_n++] = {pr.obj, kLightProbe};
        }
        for (const auto& em : gEmissives) {
            if (!em.occupied || em.world_ptr != world || !em.obj)
                continue;
            if (is_dolly_owned_fast(em.obj))
                continue;
            if (ref_n < kMaxBulkLightBackups)
                refs[ref_n++] = {em.obj, kLightEmissiveMesh};
        }
        gCacheLock.clear(std::memory_order_release);

        for (std::size_t ri = 0; ri < ref_n && gBulkCount < kMaxBulkLightBackups; ++ri) {
            void* p = refs[ri].obj;
            if (is_individual_backed_up_obj(p))
                continue;
            bool already = false;
            for (std::size_t i = 0; i < gBulkCount; ++i) {
                if (gBulkLights[i].active && gBulkLights[i].face.obj == p) {
                    already = true;
                    break;
                }
            }
            if (already)
                continue;
            BackupSnapshot snap{};
            if (!seh_capture_backup(p, true, refs[ri].kind, world, snap))
                continue;
            auto& bk = gBulkLights[gBulkCount];
            bk = BulkLightBackup{};
            bk.active = true;
            bk.light_kind = refs[ri].kind;
            bk.world_ptr = world;
            bk.world_generation = world_generation;
            bk.face.obj = p;
            bk.face.orig_object_flags = snap.object_flags;
            bk.face.orig_type_flags = snap.type_flags;
            bk.face.orig_render_byte = snap.render_byte;
            bk.face.orig_barn_flags = snap.barn_flags;
            bk.face.orig_light_cast_shadows = snap.light_cast_shadows;
            bk.face.orig_obj_cast_shadows = snap.obj_cast_shadows;
            for (int a = 0; a < 3; ++a) {
                bk.face.orig_light_contrib[a] = snap.light_contrib[a];
                bk.face.orig_color[a] = snap.light_color[a];
            }
            if (seh_apply_light_face_mute(bk.face, bk.light_kind, world, true, scene, sync_flags,
                                          light_bounds_refresh)) {
                gBulkBackupObjs[gBulkCount].store(reinterpret_cast<std::uintptr_t>(p),
                                                  std::memory_order_release);
                ++gBulkCount;
                gBulkBackupCount.store(std::uint32_t(gBulkCount), std::memory_order_release);
            } else {
                bk = BulkLightBackup{};
            }
        }
        gBulkActive.store(true, std::memory_order_release);
    } else if (gBulkCount > 0 || gBulkActive.load(std::memory_order_acquire) ||
               gBakedLightingDisabled.load(std::memory_order_acquire) || gBakedCvar.saved ||
               gStationaryCvar.saved || gSunlightCvar.saved) {
        seh_set_map_lighting_cvars_muted(false);
        for (std::size_t i = 0; i < gBulkCount && i < kMaxBulkLightBackups; ++i) {
            const auto& bk = gBulkLights[i];
            if (bk.active && bk.world_ptr == world && bk.world_generation == world_generation &&
                !is_individual_backed_up_obj(bk.face.obj)) {
                seh_apply_light_face_mute(bk.face, bk.light_kind, world, false, scene, sync_flags,
                                          light_bounds_refresh);
            }
        }
        clear_bulk_lights_no_write();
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
                                 bounds_refresh, nullptr);
}

void on_world_destroyed(void* dying_world) noexcept {
    while (gSyncLock.test_and_set(std::memory_order_acquire)) {
    }
    if (!dying_world || dying_world == gActiveWorld.load(std::memory_order_acquire)) {
        seh_set_map_lighting_cvars_muted(false);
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
    for (auto& p : gProbes)
        if (p.occupied && (!dying_world || p.world_ptr == dying_world))
            p = ObservedProbe{};
    for (auto& e : gEmissives)
        if (e.occupied && (!dying_world || e.world_ptr == dying_world))
            e = ObservedProbe{};
    gCacheLock.clear(std::memory_order_release);
    gSyncLock.clear(std::memory_order_release);
}

void reset_on_disconnect(bool world_still_alive, void* scene, SyncFlagsFn sync_flags,
                         SetBoundsFn set_bounds, BoundsRefreshFn bounds_refresh,
                         BoundsRefreshFn light_bounds_refresh) noexcept {
    while (gSyncLock.test_and_set(std::memory_order_acquire)) {
    }
    seh_set_map_lighting_cvars_muted(false);
    void* world = gActiveWorld.load(std::memory_order_acquire);
    const std::uint32_t gen = gActiveWorldGen.load(std::memory_order_acquire);
    if (world_still_alive && world) {
        for (std::size_t i = 0; i < map_edit_wire::kMaxEdits; ++i) {
            auto& b = gBackups[i];
            if (b.active && b.world_ptr == world && b.world_generation == gen) {
                seh_restore_backup_raw(b, world, scene, sync_flags, set_bounds, bounds_refresh,
                                       light_bounds_refresh);
                if (!b.is_light) {
                    update_cached_live_bounds(b.part.obj, b.part.orig_mins, b.part.orig_maxs);
                }
            }
            release_backup_bone_pools_locked(b);
            b = MapBackup{};
        }
        for (std::size_t i = 0; i < gBulkCount && i < kMaxBulkLightBackups; ++i) {
            const auto& bk = gBulkLights[i];
            if (bk.active && bk.world_ptr == world && bk.world_generation == gen &&
                !is_individual_backed_up_obj(bk.face.obj)) {
                seh_apply_light_face_mute(bk.face, bk.light_kind, world, false, scene, sync_flags,
                                          light_bounds_refresh);
            }
        }
    } else {
        for (auto& b : gBackups) {
            release_backup_bone_pools_locked(b);
            b = MapBackup{};
        }
    }
    clear_all_backup_slots();
    clear_all_hidden_slots();
    clear_bulk_lights_no_write();
    gSyncLock.clear(std::memory_order_release);
}

RuntimeStatus status() noexcept {
    RuntimeStatus out{};
    out.hidden_count = gHiddenCount.load(std::memory_order_acquire);
    out.world_generation = gActiveWorldGen.load(std::memory_order_acquire);
    out.world_ptr = static_cast<std::uint64_t>(
        reinterpret_cast<std::uintptr_t>(gActiveWorld.load(std::memory_order_acquire)));
    out.stale_skips = gStaleSkips.load(std::memory_order_relaxed);
    out.baked_lighting_disabled = gBakedLightingDisabled.load(std::memory_order_acquire);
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

void set_light_cvar_slots_for_test(void** baked_slot, void** stationary_slot,
                                   void** sunlight_slot) noexcept {
    gTestBakedCvarSlot.store(baked_slot, std::memory_order_release);
    gTestStationaryCvarSlot.store(stationary_slot, std::memory_order_release);
    gTestSunlightCvarSlot.store(sunlight_slot, std::memory_order_release);
}

void reset_for_test() noexcept {
    while (gSyncLock.test_and_set(std::memory_order_acquire)) {
    }
    while (gCacheLock.test_and_set(std::memory_order_acquire)) {
    }
    seh_set_map_lighting_cvars_muted(false);
    gCvarResolver.store(nullptr, std::memory_order_release);
    gTestBakedCvarSlot.store(nullptr, std::memory_order_release);
    gTestStationaryCvarSlot.store(nullptr, std::memory_order_release);
    gTestSunlightCvarSlot.store(nullptr, std::memory_order_release);
    reset_runtime_vtables_to_defaults();
    gSceneBase.store(0, std::memory_order_release);
    drop_all_backups_no_write();
    clear_world_caches_locked(nullptr);
    gLatestFrame.store(0, std::memory_order_release);
    gScanEpoch.store(0, std::memory_order_release);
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
