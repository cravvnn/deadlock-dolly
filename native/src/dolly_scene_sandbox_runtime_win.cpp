#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <bcrypt.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "MinHook.h"
#include "dolly_player_capture.hpp"
#include "dolly_scene_sandbox_runtime.hpp"

namespace dolly::scene_sandbox_runtime {
namespace {
using scene_sandbox::Config;
using scene_sandbox::Item;
using scene_sandbox::LiveItem;
using scene_sandbox::LiveState;
using scene_sandbox::Plan;

// Reviewed build-6883 identities (analysis/scene-sandbox-6883/RE_REPORT.md).
// scenesystem, resourcesystem and meshsystem are byte-identical in build 6889.
constexpr std::uint32_t kSceneImageSize = 0x009C3000;
constexpr std::uint32_t kResourceImageSize = 0x000A4000;
constexpr std::uint32_t kMeshImageSize = 0x0021E000;
constexpr std::uintptr_t kSceneSingleton = 0x952E80;
constexpr std::uintptr_t kSceneVtable = 0x61E808;
constexpr std::uintptr_t kResourceSingleton = 0x971C0;
constexpr std::uintptr_t kResourceVtable = 0x6BC58;
constexpr std::uintptr_t kMeshVtable = 0x157968;
constexpr std::uintptr_t kSceneWorldVtable = 0x622440;
constexpr std::uintptr_t kSceneWorldDestroy = 0x14CC00;
// Global CUtlVector<CSceneWorld*> maintained by CSceneWorld ctor (0x14C380 -> 0xEE620)
// and dtor (0x14C4CD); every live CSceneWorld is listed here while allocated.
constexpr std::uintptr_t kSceneAllWorldsCount = 0x9552F8;
constexpr std::uintptr_t kSceneAllWorldsArray = 0x955300;
constexpr std::uintptr_t kResourceNameInit = 0x382A0;
constexpr std::uintptr_t kSceneLightBounds = 0xCEB40;
constexpr std::uintptr_t kMeshBounds = 0xA3B0;
constexpr std::uintptr_t kSceneCreateObjectSlot = 0x0D8E30;
constexpr std::uintptr_t kSceneDeleteObjectSlot = 0x0DA690;
constexpr std::uintptr_t kSceneSetBoundsSlot = 0x0D87A0;
constexpr std::uintptr_t kSceneCreateLightSlot = 0x0D31A0;
constexpr std::uintptr_t kSceneSyncFlagsSlot = 0x0DBD20;
constexpr std::uintptr_t kResourceRequestGroupSlot = 0x1F070;
constexpr std::uintptr_t kResourceDestroyManifestSlot = 0x1F200;
constexpr std::uintptr_t kResourceBlockingLoadSlot = 0x1AF90;
constexpr std::uintptr_t kResourceStatusNameSlot = 0x1B920;
constexpr std::uintptr_t kResourceHandleSlot = 0x1AB50;
constexpr std::uintptr_t kMeshCreateSceneObjectSlot = 0x285B0;
constexpr std::size_t kSlotCreateObject = 11;
constexpr std::size_t kSlotDeleteObject = 16;
constexpr std::size_t kSlotSetBounds = 28;
constexpr std::size_t kSlotCreateLight = 38;
constexpr std::size_t kSlotSyncFlags = 141;
constexpr std::size_t kResourceSlotRequestGroup = 22;
constexpr std::size_t kResourceSlotDestroyManifest = 25;
constexpr std::size_t kResourceSlotBlockingLoad = 40;
constexpr std::size_t kResourceSlotStatusName = 51;
constexpr std::size_t kResourceSlotHandle = 79;
constexpr std::size_t kMeshSlotCreateSceneObject = 19;
// Optional client CLightObjectDesc normalizer, one exact reviewed client per
// row. Any other client keeps the module gate and uses the pure fallback.
struct ClientNormalizer {
    const char* hash;
    std::uint32_t image_size;
    std::uintptr_t rva;
};
constexpr ClientNormalizer kClientNormalizers[] = {
    // Build 6889: the 6883 body relocated by exact masked whole-function match.
    {"f37eb95acf098c1ffde42cae8700000e7ed5f51c0d6235104fcbd4e6e4553050", 0x0443B000, 0x22D7A20},
    {"7e9e58a80b53e38d1f81dbe7fb075a052fe5d0e3c8c06fb18abbfae88e6095d7", 0x04438000, 0x22D58F0},
};

// CSceneObject / CLightObjectDesc field offsets (RE_REPORT.md §2.1, §4.2-4.4).
constexpr std::size_t kObjectTypeFlags = 0x98;
constexpr std::size_t kObjectRenderByte = 0xB2;
constexpr std::size_t kObjectWorld = 0xD0;
constexpr std::size_t kObjectOwner = 0xD8;
constexpr std::size_t kObjectLightDesc = 0x100;
constexpr std::size_t kObjectLightPositionA = 0x1D4;
constexpr std::size_t kObjectLightPositionB = 0x1E0;
// CreateLightObject (scene 0xD3248..0xD3260) mirrors desc +0x3D into obj+0x221.
constexpr std::size_t kObjectLightCastShadows = 0x221;
constexpr std::size_t kLightDescCastShadows = 0x3D;
constexpr std::size_t kObjectPropMatrix = 0x30;
constexpr std::size_t kObjectRenderHiddenBit = 0x10;
constexpr std::uint32_t kNoOwner = 0xFFFFFFFFu;
constexpr std::int32_t kResourceStatusResident = 3;
constexpr std::size_t kResourceRefcount = 0x20;
constexpr std::size_t kResourceNameBytes = 0xE0;
constexpr std::size_t kModelSlots = 96;
constexpr std::size_t kQueueCapacity = 128;
constexpr std::uint32_t kMaxRegistryWorlds = 4096;

// Engine entry points, resolved only after every gate passes.
using CreateLightFn = void*(__fastcall*)(void*, const void*, void*);
using DeleteObjectFn = void(__fastcall*)(void*, void*);
using SyncFlagsFn = void(__fastcall*)(void*, void*);
using BoundsRefreshFn = void(__fastcall*)(void*);
using LightBoundsFn = void(__fastcall*)(void*, void*, void*);
using NormalizeFn = void(__fastcall*)(void*, float);
using NameInitFn = bool(__fastcall*)(void*, const char*);
using RequestGroupFn = void*(__fastcall*)(void*, const void*);
using DestroyManifestFn = void(__fastcall*)(void*, void*);
using BlockingLoadFn = void*(__fastcall*)(void*, void*, const void*);
using StatusNameFn = std::int32_t(__fastcall*)(void*, const void*);
using GetHandleFn = void*(__fastcall*)(void*, const void*, bool);
using CreateMeshFn = void*(__fastcall*)(void*, void*, const void*, const char*, std::uint64_t,
                                         std::uint64_t, void*);
using DestroyFn = void(__fastcall*)(void*);
using CreateInterfaceFn = void*(*)(const char*, int*);

struct ResourceManifestLoadDesc {
    std::uint32_t count = 1;
    std::uint32_t pad0 = 0;
    const char** names = nullptr;
    std::uint8_t blocking = 0;
    std::uint8_t immediate = 0;
    std::uint8_t pad1[6]{};
    const char* context = nullptr;
    std::uint8_t priority = 0xFFu;
    std::uint8_t pad2[7]{};
    void* callback = nullptr;
    void* callback_ctx = nullptr;
};
static_assert(sizeof(ResourceManifestLoadDesc) == 0x38, "ResourceManifestLoadDesc size mismatch");

struct LoadSlot {
    std::atomic<std::uint64_t> hash{0};
    std::atomic<std::uint32_t> length{0};
    std::atomic<std::uint32_t> state{0};  // 0 empty, 1 pending, 2 ready, 3 failed
    std::atomic<void*> handle{nullptr};
    void* manifest = nullptr;
    std::uint32_t start_tick = 0;
    char path[scene_sandbox::kModelBytes]{};
};
struct Owned {
    LiveItem state{};
    void* object = nullptr;
};

enum class LoadState : std::uint32_t { Empty = 0, Pending = 1, Ready = 2, Failed = 3 };

// Configuration and state.
std::shared_ptr<const Config> gDesired;
std::atomic<bool> gReady{false};
std::atomic<bool> gFatal{false};
std::atomic<std::uint32_t> gLastError{0};
std::atomic<std::uint32_t> gTicks{0};
std::atomic<std::uint32_t> gRejectedRows{0};
std::atomic<std::uint32_t> gWorldReady{0};
std::atomic<std::uint32_t> gPendingItems{0};
std::atomic<std::uint32_t> gSpawnedProps{0};
std::atomic<std::uint32_t> gSpawnedLights{0};
std::atomic<std::uint32_t> gLoadRevision{0};
std::atomic<std::uint32_t> gShutdownRequested{0};
std::atomic<std::uint32_t> gShutdownDone{0};
std::atomic<void*> gObservedWorld{nullptr};
std::atomic<void*> gWorld{nullptr};
std::atomic<std::uint32_t> gWorldGeneration{0};
std::atomic<std::uint32_t> gPlayerHandle{kNoOwner};
std::atomic<std::uint32_t> gLastOwnerHandle{kNoOwner};
std::atomic<void*> gKilledWorld{nullptr};
std::atomic_flag gLock = ATOMIC_FLAG_INIT;
std::atomic_flag gErrorLock = ATOMIC_FLAG_INIT;
char gLastErrorText[192]{};

// Verified modules and entry points.
std::uintptr_t gSceneBase = 0, gResourceBase = 0, gMeshBase = 0, gClientBase = 0;
void* gScene = nullptr;
void* gResource = nullptr;
void* gMesh = nullptr;
void** gSceneVtable = nullptr;
void** gResourceVtable = nullptr;
void** gMeshVtable = nullptr;
CreateLightFn gCreateLight = nullptr;
DeleteObjectFn gDeleteObject = nullptr;
SyncFlagsFn gSyncFlags = nullptr;
BoundsRefreshFn gMeshBounds = nullptr;
LightBoundsFn gLightBounds = nullptr;
NormalizeFn gNormalize = nullptr;
NameInitFn gNameInit = nullptr;
RequestGroupFn gRequestGroup = nullptr;
DestroyManifestFn gDestroyManifest = nullptr;
BlockingLoadFn gBlockingLoad = nullptr;
StatusNameFn gStatusName = nullptr;
GetHandleFn gGetHandle = nullptr;
CreateMeshFn gCreateMesh = nullptr;
DestroyFn gOriginalDestroy = nullptr;
bool gDestroyHooked = false;

// Game-thread reconcile state. `Owned` adds the engine handle to the pure
// LiveItem; the reconciler receives a compact copy of the pure part only.
std::array<Owned, scene_sandbox::kMaxItems> gLive{};
std::array<LiveItem, scene_sandbox::kMaxItems> gReconcileInput{};
std::size_t gLiveCount = 0;
std::uint32_t gAppliedSequence = 0;
std::uint32_t gAppliedLoadRevision = 0;
std::uint32_t gHandlesGeneration = 0;

// Live gizmo preview supplied by the overlay. It is merged into a private copy
// of the desired list on the game thread, so the published block (and its
// sequence) is never mutated and a dropped overlay frame costs nothing.
struct DragOverride {
    bool active = false;
    std::uint32_t uid = 0;
    float position[3]{};
    float angles[3]{};
    float scale = 1;
};
std::mutex gDragMutex;
DragOverride gDrag;
std::uint64_t gDragRevision = 0;
std::uint64_t gAppliedDragRevision = 0;

// Model cache slots (async manifests via ResourceSystem013 slot 22/25).
std::array<LoadSlot, kModelSlots> gSlots;

void set_error(Error error, const char* text) noexcept {
    gLastError.store(std::uint32_t(error), std::memory_order_relaxed);
    if (gErrorLock.test_and_set(std::memory_order_acquire))
        return;
    std::snprintf(gLastErrorText, sizeof(gLastErrorText), "%s", text ? text : "");
    gErrorLock.clear(std::memory_order_release);
}

std::uint32_t module_image_size(HMODULE module) noexcept {
    if (!module)
        return 0;
    const auto base = reinterpret_cast<std::uintptr_t>(module);
    IMAGE_DOS_HEADER dos{};
    IMAGE_NT_HEADERS64 nt{};
    std::memcpy(&dos, reinterpret_cast<const void*>(base), sizeof(dos));
    if (dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew <= 0 || dos.e_lfanew >= 4096)
        return 0;
    std::memcpy(&nt, reinterpret_cast<const void*>(base + dos.e_lfanew), sizeof(nt));
    if (nt.Signature != IMAGE_NT_SIGNATURE || nt.FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64)
        return 0;
    return nt.OptionalHeader.SizeOfImage;
}

bool hash_matches(HMODULE module, const char* expected) noexcept {
    if (!module || !expected)
        return false;
    wchar_t path[MAX_PATH * 2]{};
    if (!GetModuleFileNameW(module, path, DWORD(sizeof(path) / sizeof(path[0]))))
        return false;
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return false;
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    unsigned char digest[32]{};
    char text[65]{};
    std::vector<unsigned char> block(1024 * 1024);
    bool okay = false;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) >= 0 &&
        BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0) >= 0) {
        DWORD read = 0;
        bool hashed = true;
        for (;;) {
            if (!ReadFile(file, block.data(), DWORD(block.size()), &read, nullptr)) {
                hashed = false;
                break;
            }
            if (!read)
                break;
            if (BCryptHashData(hash, block.data(), read, 0) < 0) {
                hashed = false;
                break;
            }
        }
        if (hashed && BCryptFinishHash(hash, digest, sizeof(digest), 0) >= 0) {
            static const char digits[] = "0123456789abcdef";
            std::size_t offset = 0;
            for (unsigned char byte : digest) {
                text[offset++] = digits[byte >> 4];
                text[offset++] = digits[byte & 15];
            }
            text[offset] = 0;
            okay = true;
        }
    }
    if (hash)
        BCryptDestroyHash(hash);
    if (algorithm)
        BCryptCloseAlgorithmProvider(algorithm, 0);
    CloseHandle(file);
    return okay && _stricmp(text, expected) == 0;
}

bool exact_slot(void** vtable, std::size_t slot, std::uintptr_t base,
                std::uintptr_t rva) noexcept {
    return vtable && vtable[slot] == reinterpret_cast<void*>(base + rva);
}

bool plausible_code(std::uintptr_t address) noexcept {
    if (!address)
        return false;
    unsigned char bytes[8]{};
    __try {
        std::memcpy(bytes, reinterpret_cast<const void*>(address), sizeof(bytes));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    if (bytes[0] == 0xCC || bytes[0] == 0xC3)
        return false;
    bool varied = false;
    for (unsigned char byte : bytes)
        varied |= byte != 0 && byte != 0xCC;
    return varied;
}

void* scene_interface(const char* name, HMODULE module) noexcept {
    const auto create = reinterpret_cast<CreateInterfaceFn>(
        GetProcAddress(module, "CreateInterface"));
    if (!create)
        return nullptr;
    __try {
        return create(name, nullptr);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

// CSceneWorld vtable slot 1 (0x14CC00) detour: drop every Dolly handle that
// belongs to the dying world before the engine frees it.
void __fastcall destroy_hook(void* world) {
    if (gReady.load(std::memory_order_acquire) && world &&
        world == gWorld.load(std::memory_order_acquire)) {
        bool locked = !gLock.test_and_set(std::memory_order_acquire);
        if (locked) {
            const auto generation = gWorldGeneration.load(std::memory_order_relaxed);
            for (std::size_t index = 0; index < gLiveCount; ++index) {
                if (gLive[index].object && gDeleteObject)
                    gDeleteObject(gScene, gLive[index].object);
                gLive[index] = Owned{};
            }
            gLiveCount = 0;
            gSpawnedProps.store(0, std::memory_order_relaxed);
            gSpawnedLights.store(0, std::memory_order_relaxed);
            gPendingItems.store(0, std::memory_order_relaxed);
            gWorld.store(nullptr, std::memory_order_release);
            gWorldReady.store(0, std::memory_order_relaxed);
            gWorldGeneration.store(generation + 1, std::memory_order_release);
            gHandlesGeneration = generation + 1;
            gLock.clear(std::memory_order_release);
        } else {
            gKilledWorld.store(world, std::memory_order_release);
        }
    }
    if (gOriginalDestroy)
        gOriginalDestroy(world);
}

bool world_in_vector(std::uintptr_t count_addr, std::uintptr_t array_addr, void* world) noexcept {
    const auto count = *reinterpret_cast<std::uint32_t*>(count_addr);
    const auto array = *reinterpret_cast<std::uintptr_t*>(array_addr);
    if (count == 0 || count > kMaxRegistryWorlds || !array)
        return false;
    for (std::uint32_t index = 0; index < count; ++index)
        if (*reinterpret_cast<void**>(array + std::uintptr_t(index) * sizeof(void*)) == world)
            return true;
    return false;
}

bool world_alive(void* world) noexcept {
    if (!world || !gSceneBase || !gScene)
        return false;
    // Poll the global live CSceneWorld vector (0x9552F8/0x955300, maintained by
    // CSceneWorld ctor/dtor) or the registered-world vector ([scene+0x1128/0x1130])
    // before dereferencing: a freed world must never be read.
    __try {
        const auto scene = reinterpret_cast<std::uintptr_t>(gScene);
        const bool listed =
            world_in_vector(gSceneBase + kSceneAllWorldsCount, gSceneBase + kSceneAllWorldsArray,
                            world) ||
            world_in_vector(scene + 0x1128, scene + 0x1130, world);
        if (!listed)
            return false;
        return *reinterpret_cast<void**>(world) ==
               reinterpret_cast<void*>(gSceneBase + kSceneWorldVtable);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void probe_world_diag(void* observed, std::uint32_t& reg_count, std::uintptr_t& obs_vt) noexcept {
    reg_count = 0;
    obs_vt = 0;
    __try {
        if (gSceneBase)
            reg_count = *reinterpret_cast<std::uint32_t*>(gSceneBase + kSceneAllWorldsCount);
        if (observed)
            obs_vt = *reinterpret_cast<std::uintptr_t*>(observed);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

void write_owner(void* object, const Item& item) noexcept {
    const auto handle = scene_sandbox::owner_handle(
        item, gPlayerHandle.load(std::memory_order_relaxed));
    auto* slot = reinterpret_cast<std::uint32_t*>(static_cast<unsigned char*>(object) +
                                                  kObjectOwner);
    *slot = handle;
    gLastOwnerHandle.store(*slot, std::memory_order_relaxed);
}

void apply_visibility(void* object, const Item& item) noexcept {
    auto* bytes = static_cast<unsigned char*>(object);
    const bool visible = item.visible();
    if (visible)
        bytes[kObjectRenderByte] &= std::uint8_t(0xFFu ^ kObjectRenderHiddenBit);
    else
        bytes[kObjectRenderByte] |= std::uint8_t(kObjectRenderHiddenBit);
    if (item.is_light) {
        // +0x74 stays the dynamic shadow channel (0xFF): any other value is a
        // baked channel that still allocates a shadow map. Hidden lights stop
        // contributing through +0x78..+0x7A and release their shadow (+0x3D).
        const bool shadows = visible && item.cast_shadows();
        bytes[kObjectLightDesc + scene_sandbox::kLightDescShadowChannel] =
            scene_sandbox::kLightShadowChannelDynamic;
        bytes[kObjectLightDesc + kLightDescCastShadows] = shadows ? 1 : 0;
        bytes[kObjectLightCastShadows] = shadows ? 1 : 0;
        bytes[kObjectLightDesc + 0x78] = visible ? 1 : 0;
        bytes[kObjectLightDesc + 0x79] = visible ? 1 : 0;
        bytes[kObjectLightDesc + 0x7A] = visible ? 1 : 0;
        return;
    }
    // Props: bit 38 of the type flags is the shadow-caster bit the client's
    // EF_NOSHADOW sync toggles; SyncSceneObjectFlags (slot 141) publishes it.
    auto* type_flags = reinterpret_cast<std::uint64_t*>(bytes + kObjectTypeFlags);
    *type_flags = scene_sandbox::apply_prop_shadow_flag(*type_flags, item.cast_shadows());
}

void sync_flags(void* object, const Item& item) noexcept {
    write_owner(object, item);
    apply_visibility(object, item);
    if (gSyncFlags)
        gSyncFlags(gScene, object);
}

void normalize_desc(unsigned char* desc) noexcept {
    if (gNormalize)
        gNormalize(desc, 0.001f);
    else
        scene_sandbox::normalize_light_desc(desc);
}

Owned* find_owned(std::uint32_t uid, std::size_t* index = nullptr) noexcept {
    for (std::size_t position = 0; position < gLiveCount; ++position)
        if (gLive[position].state.uid == uid) {
            if (index)
                *index = position;
            return &gLive[position];
        }
    return nullptr;
}

void remove_owned(std::size_t index) noexcept {
    if (index >= gLiveCount)
        return;
    for (std::size_t position = index; position + 1 < gLiveCount; ++position)
        gLive[position] = gLive[position + 1];
    gLive[--gLiveCount] = Owned{};
}

void add_owned(void* object, const Item& item, LiveState state) noexcept {
    if (find_owned(item.uid) || gLiveCount >= gLive.size())
        return;
    Owned owned{};
    owned.object = object;
    owned.state.uid = item.uid;
    owned.state.flags = item.flags;
    owned.state.light_type = item.light_type;
    for (int index = 0; index < 3; ++index) {
        owned.state.position[index] = item.position[index];
        owned.state.angles[index] = item.angles[index];
        owned.state.color[index] = item.color[index];
    }
    owned.state.scale = item.scale;
    owned.state.intensity = item.intensity;
    owned.state.radius = item.radius;
    owned.state.inner_cone = item.inner_cone;
    owned.state.outer_cone = item.outer_cone;
    std::memcpy(owned.state.model, item.model, sizeof(owned.state.model));
    owned.state.is_light = item.is_light;
    owned.state.state = state;
    gLive[gLiveCount++] = owned;
}

void drop_all(bool objects_invalid) noexcept {
    for (std::size_t index = 0; index < gLiveCount; ++index) {
        if (!objects_invalid && gLive[index].object && gDeleteObject)
            gDeleteObject(gScene, gLive[index].object);
        gLive[index] = Owned{};
    }
    gLiveCount = 0;
    gSpawnedProps.store(0, std::memory_order_relaxed);
    gSpawnedLights.store(0, std::memory_order_relaxed);
    gPendingItems.store(0, std::memory_order_relaxed);
}

std::uint64_t hash_path(const char* path) noexcept {
    std::uint64_t hash = 14695981039346656037ull;
    for (const unsigned char* text = reinterpret_cast<const unsigned char*>(path); *text;
         ++text) {
        hash ^= *text;
        hash *= 1099511628211ull;
    }
    return hash ? hash : 1ull;
}

LoadSlot* find_slot(const char* path) noexcept {
    const auto hash = hash_path(path);
    const std::size_t length = std::strlen(path);
    for (auto& slot : gSlots) {
        if (slot.hash.load(std::memory_order_acquire) != hash ||
            slot.length.load(std::memory_order_acquire) != length)
            continue;
        if (std::memcmp(slot.path, path, length) == 0)
            return &slot;
    }
    return nullptr;
}

bool init_resource_name(unsigned char* name, const char* path) noexcept {
    std::memset(name, 0, kResourceNameBytes);
    // Inline 200-byte CBufferString header (RE_REPORT.md §5.2, client+0xA8B7F5)
    // avoids a heap allocation inside CResourceName::Init.
    const std::uint32_t inline_capacity = 0xC00000C8u;
    std::memcpy(name + 4, &inline_capacity, sizeof(inline_capacity));
    bool ok = false;
    __try {
        ok = gNameInit && gNameInit(name, path);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = false;
    }
    return ok;
}

bool is_error_model_data(void* data) noexcept {
    if (!data || !gStatusName || !gGetHandle)
        return false;
    static constexpr const char* kErrorModels[] = {
        "models/dev/error.vmdl",
        "models/error.vmdl",
    };
    for (const char* path : kErrorModels) {
        alignas(16) unsigned char err_name[kResourceNameBytes]{};
        if (!init_resource_name(err_name, path))
            continue;
        __try {
            if (gStatusName(gResource, err_name) != kResourceStatusResident)
                continue;
            void* err_handle = gGetHandle(gResource, err_name, true);
            if (err_handle && *reinterpret_cast<void**>(err_handle) == data)
                return true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }
    return false;
}

void* try_acquire_resident_handle(const unsigned char* name, bool& fallback) noexcept {
    fallback = false;
    void* handle = nullptr;
    __try {
        if (gStatusName && gGetHandle &&
            gStatusName(gResource, name) == kResourceStatusResident) {
            handle = gGetHandle(gResource, name, true);
            void* data = handle ? *reinterpret_cast<void**>(handle) : nullptr;
            if (handle && data != nullptr &&
                *reinterpret_cast<std::int32_t*>(static_cast<unsigned char*>(handle) +
                                                 kResourceRefcount) > 0) {
                if (is_error_model_data(data)) {
                    fallback = true;
                    handle = nullptr;
                } else {
                    InterlockedIncrement(reinterpret_cast<volatile LONG*>(
                        static_cast<unsigned char*>(handle) + kResourceRefcount));
                }
            } else {
                handle = nullptr;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        handle = nullptr;
    }
    return handle;
}

void release_manifest(void*& manifest) noexcept {
    if (!manifest)
        return;
    void* target = manifest;
    manifest = nullptr;
    if (!gDestroyManifest || !gResource)
        return;
    __try {
        gDestroyManifest(gResource, target);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

bool manifest_done(void* manifest) noexcept {
    if (!manifest)
        return false;
    __try {
        return *(static_cast<const std::uint8_t*>(manifest) + 0x44) != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return true;
    }
}

void request_model(const char* path) noexcept {
    if (!path || !path[0] || find_slot(path))
        return;
    for (auto& slot : gSlots) {
        if (slot.hash.load(std::memory_order_relaxed))
            continue;
        std::memset(slot.path, 0, sizeof(slot.path));
        std::snprintf(slot.path, sizeof(slot.path), "%s", path);
        slot.length.store(std::uint32_t(std::strlen(slot.path)), std::memory_order_relaxed);
        slot.handle.store(nullptr, std::memory_order_relaxed);
        slot.manifest = nullptr;
        slot.start_tick = gTicks.load(std::memory_order_relaxed);
        alignas(16) unsigned char name[kResourceNameBytes]{};
        if (!init_resource_name(name, slot.path)) {
            slot.state.store(std::uint32_t(LoadState::Failed), std::memory_order_release);
            slot.hash.store(hash_path(slot.path), std::memory_order_release);
            ++gLoadRevision;
            set_error(Error::ModelFailed, "The engine refused the model resource name.");
            return;
        }
        bool fallback = false;
        if (void* resident = try_acquire_resident_handle(name, fallback)) {
            slot.handle.store(resident, std::memory_order_release);
            slot.state.store(std::uint32_t(LoadState::Ready), std::memory_order_release);
            slot.hash.store(hash_path(slot.path), std::memory_order_release);
            ++gLoadRevision;
            return;
        }
        if (fallback) {
            slot.state.store(std::uint32_t(LoadState::Failed), std::memory_order_release);
            slot.hash.store(hash_path(slot.path), std::memory_order_release);
            ++gLoadRevision;
            set_error(Error::ModelFailed, "A stock model resolved to the engine error fallback; the row is skipped.");
            return;
        }
        // Enqueue a non-blocking async manifest into CResourceSystem's own
        // streaming queue (slot 22, blocking = 0) so engine worker + render
        // threads stream the VMDL without blocking the frame.
        void* manifest = nullptr;
        if (gRequestGroup && gResource) {
            const char* name_ptr = slot.path;
            ResourceManifestLoadDesc desc{};
            desc.count = 1;
            desc.names = &name_ptr;
            desc.blocking = 0;
            desc.immediate = 0;
            desc.context = "dolly_sandbox";
            desc.priority = 0xFFu;
            __try {
                manifest = gRequestGroup(gResource, &desc);
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                manifest = nullptr;
            }
        }
        if (!manifest) {
            slot.state.store(std::uint32_t(LoadState::Failed), std::memory_order_release);
            slot.hash.store(hash_path(slot.path), std::memory_order_release);
            ++gLoadRevision;
            set_error(Error::ModelFailed, "ResourceSystem013 refused the async model manifest.");
            return;
        }
        slot.manifest = manifest;
        slot.state.store(std::uint32_t(LoadState::Pending), std::memory_order_release);
        slot.hash.store(hash_path(slot.path), std::memory_order_release);
        return;
    }
    set_error(Error::ModelFailed, "The Scene sandbox model cache is full.");
}

void poll_pending_models() noexcept {
    const std::uint32_t now_tick = gTicks.load(std::memory_order_relaxed);
    for (auto& slot : gSlots) {
        if (slot.state.load(std::memory_order_acquire) != std::uint32_t(LoadState::Pending))
            continue;
        alignas(16) unsigned char name[kResourceNameBytes]{};
        if (!init_resource_name(name, slot.path)) {
            release_manifest(slot.manifest);
            slot.state.store(std::uint32_t(LoadState::Failed), std::memory_order_release);
            ++gLoadRevision;
            continue;
        }
        bool fallback = false;
        if (void* resident = try_acquire_resident_handle(name, fallback)) {
            release_manifest(slot.manifest);
            slot.handle.store(resident, std::memory_order_release);
            slot.state.store(std::uint32_t(LoadState::Ready), std::memory_order_release);
            ++gLoadRevision;
            continue;
        }
        if (fallback) {
            release_manifest(slot.manifest);
            slot.state.store(std::uint32_t(LoadState::Failed), std::memory_order_release);
            ++gLoadRevision;
            set_error(Error::ModelFailed, "A stock model resolved to the engine error fallback; the row is skipped.");
            continue;
        }
        const std::uint32_t elapsed = now_tick - slot.start_tick;
        if ((elapsed >= 3 && manifest_done(slot.manifest)) || elapsed >= 900) {
            release_manifest(slot.manifest);
            slot.state.store(std::uint32_t(LoadState::Failed), std::memory_order_release);
            ++gLoadRevision;
            set_error(Error::ModelFailed, "A stock model could not be loaded; the row is skipped.");
        }
    }
}

void release_models() noexcept {
    for (auto& slot : gSlots) {
        release_manifest(slot.manifest);
        void* handle = slot.handle.exchange(nullptr, std::memory_order_acq_rel);
        if (handle)
            InterlockedDecrement(reinterpret_cast<volatile LONG*>(
                static_cast<unsigned char*>(handle) + kResourceRefcount));
        slot.state.store(std::uint32_t(LoadState::Empty), std::memory_order_release);
        slot.hash.store(0, std::memory_order_release);
        slot.length.store(0, std::memory_order_relaxed);
        slot.start_tick = 0;
        std::memset(slot.path, 0, sizeof(slot.path));
    }
}

bool verify_modules(std::uintptr_t client_base) noexcept {
    HMODULE scene = GetModuleHandleW(L"scenesystem.dll");
    HMODULE resource = GetModuleHandleW(L"resourcesystem.dll");
    HMODULE mesh = GetModuleHandleW(L"meshsystem.dll");
    HMODULE client = GetModuleHandleW(L"client.dll");
    if (!scene || !resource || !mesh || !client) {
        set_error(Error::MissingModule, "Waiting for scenesystem, resourcesystem and meshsystem.");
        return false;
    }
    gSceneBase = reinterpret_cast<std::uintptr_t>(scene);
    gResourceBase = reinterpret_cast<std::uintptr_t>(resource);
    gMeshBase = reinterpret_cast<std::uintptr_t>(mesh);
    gClientBase = reinterpret_cast<std::uintptr_t>(client);
    if (client_base && client_base != gClientBase) {
        gFatal.store(true, std::memory_order_release);
        set_error(Error::ModuleMismatch, "client.dll moved after the bridge resolved it.");
        return false;
    }
    if (module_image_size(scene) != kSceneImageSize ||
        module_image_size(resource) != kResourceImageSize ||
        module_image_size(mesh) != kMeshImageSize) {
        gFatal.store(true, std::memory_order_release);
        set_error(Error::ModuleMismatch,
                  "The installed scene/resource/mesh modules are not reviewed build 6883/6889.");
        return false;
    }
    if (*reinterpret_cast<void**>(gSceneBase + kSceneSingleton) !=
        reinterpret_cast<void*>(gSceneBase + kSceneVtable)) {
        gFatal.store(true, std::memory_order_release);
        set_error(Error::ModuleMismatch, "The SceneSystem_002 singleton does not match 6883/6889.");
        return false;
    }
    gScene = reinterpret_cast<void*>(gSceneBase + kSceneSingleton);
    gSceneVtable = *reinterpret_cast<void***>(gScene);
    if (!exact_slot(gSceneVtable, kSlotDeleteObject, gSceneBase, kSceneDeleteObjectSlot) ||
        !exact_slot(gSceneVtable, kSlotSetBounds, gSceneBase, kSceneSetBoundsSlot) ||
        !exact_slot(gSceneVtable, kSlotCreateLight, gSceneBase, kSceneCreateLightSlot) ||
        !exact_slot(gSceneVtable, kSlotSyncFlags, gSceneBase, kSceneSyncFlagsSlot) ||
        !exact_slot(gSceneVtable, kSlotCreateObject, gSceneBase, kSceneCreateObjectSlot)) {
        gFatal.store(true, std::memory_order_release);
        set_error(Error::ModuleMismatch, "The SceneSystem_002 vtable slots moved.");
        return false;
    }
    if (*reinterpret_cast<void**>(gResourceBase + kResourceSingleton) !=
        reinterpret_cast<void*>(gResourceBase + kResourceVtable)) {
        gFatal.store(true, std::memory_order_release);
        set_error(Error::ModuleMismatch, "The ResourceSystem013 singleton does not match 6883/6889.");
        return false;
    }
    void* resource_interface = scene_interface("ResourceSystem013", resource);
    if (resource_interface && resource_interface !=
                                  reinterpret_cast<void*>(gResourceBase + kResourceSingleton)) {
        gFatal.store(true, std::memory_order_release);
        set_error(Error::InterfaceUnavailable,
                  "CreateInterface(ResourceSystem013) returned an unreviewed object.");
        return false;
    }
    gResource = reinterpret_cast<void*>(gResourceBase + kResourceSingleton);
    gResourceVtable = *reinterpret_cast<void***>(gResource);
    if (!exact_slot(gResourceVtable, kResourceSlotRequestGroup, gResourceBase,
                    kResourceRequestGroupSlot) ||
        !exact_slot(gResourceVtable, kResourceSlotDestroyManifest, gResourceBase,
                    kResourceDestroyManifestSlot) ||
        !exact_slot(gResourceVtable, kResourceSlotBlockingLoad, gResourceBase,
                    kResourceBlockingLoadSlot) ||
        !exact_slot(gResourceVtable, kResourceSlotStatusName, gResourceBase,
                    kResourceStatusNameSlot) ||
        !exact_slot(gResourceVtable, kResourceSlotHandle, gResourceBase,
                    kResourceHandleSlot)) {
        gFatal.store(true, std::memory_order_release);
        set_error(Error::ModuleMismatch, "The ResourceSystem013 vtable slots moved.");
        return false;
    }
    // MeshSystem001 has no documented static singleton; the export is the only
    // supported acquisition path.
    void* mesh_interface = scene_interface("MeshSystem001", mesh);
    if (!mesh_interface) {
        gFatal.store(true, std::memory_order_release);
        set_error(Error::InterfaceUnavailable, "CreateInterface(MeshSystem001) is unavailable.");
        return false;
    }
    gMesh = mesh_interface;
    gMeshVtable = *reinterpret_cast<void***>(gMesh);
    if (*reinterpret_cast<void**>(gMesh) != reinterpret_cast<void*>(gMeshBase + kMeshVtable) ||
        !exact_slot(gMeshVtable, kMeshSlotCreateSceneObject, gMeshBase,
                    kMeshCreateSceneObjectSlot)) {
        gFatal.store(true, std::memory_order_release);
        set_error(Error::ModuleMismatch, "The MeshSystem001 vtable does not match 6883/6889.");
        return false;
    }
    if (!plausible_code(gSceneBase + kSceneLightBounds) ||
        !plausible_code(gMeshBase + kMeshBounds) ||
        !plausible_code(gSceneBase + kSceneWorldDestroy)) {
        gFatal.store(true, std::memory_order_release);
        set_error(Error::ModuleMismatch, "A reviewed scenesystem/meshsystem helper is missing.");
        return false;
    }
    gCreateLight = reinterpret_cast<CreateLightFn>(gSceneVtable[kSlotCreateLight]);
    gDeleteObject = reinterpret_cast<DeleteObjectFn>(gSceneVtable[kSlotDeleteObject]);
    gSyncFlags = reinterpret_cast<SyncFlagsFn>(gSceneVtable[kSlotSyncFlags]);
    gMeshBounds = reinterpret_cast<BoundsRefreshFn>(gMeshBase + kMeshBounds);
    gLightBounds = reinterpret_cast<LightBoundsFn>(gSceneBase + kSceneLightBounds);
    gNameInit = reinterpret_cast<NameInitFn>(gResourceBase + kResourceNameInit);
    gRequestGroup = reinterpret_cast<RequestGroupFn>(gResourceVtable[kResourceSlotRequestGroup]);
    gDestroyManifest =
        reinterpret_cast<DestroyManifestFn>(gResourceVtable[kResourceSlotDestroyManifest]);
    gBlockingLoad = reinterpret_cast<BlockingLoadFn>(gResourceVtable[kResourceSlotBlockingLoad]);
    gStatusName = reinterpret_cast<StatusNameFn>(gResourceVtable[kResourceSlotStatusName]);
    gGetHandle = reinterpret_cast<GetHandleFn>(gResourceVtable[kResourceSlotHandle]);
    gCreateMesh = reinterpret_cast<CreateMeshFn>(gMeshVtable[kMeshSlotCreateSceneObject]);
    // The client normalizer is optional: hashing client.dll is only worth it
    // when the image size already matches a reviewed row, and the pure fallback
    // covers any other build without weakening the module gate above.
    gNormalize = nullptr;
    const std::uint32_t client_size = module_image_size(client);
    for (const auto& row : kClientNormalizers) {
        if (client_size != row.image_size)
            continue;
        if (hash_matches(client, row.hash) && plausible_code(gClientBase + row.rva))
            gNormalize = reinterpret_cast<NormalizeFn>(gClientBase + row.rva);
        break;
    }
    return true;
}

bool install_destroy_hook() noexcept {
    auto target = reinterpret_cast<void*>(gSceneBase + kSceneWorldDestroy);
    const MH_STATUS initialized = MH_Initialize();
    if (initialized != MH_OK && initialized != MH_ERROR_ALREADY_INITIALIZED)
        return false;
    if (MH_CreateHook(target, reinterpret_cast<void*>(&destroy_hook),
                      reinterpret_cast<void**>(&gOriginalDestroy)) != MH_OK)
        return false;
    if (MH_EnableHook(target) != MH_OK) {
        MH_RemoveHook(target);
        gOriginalDestroy = nullptr;
        return false;
    }
    gDestroyHooked = true;
    return true;
}

void uninstall_destroy_hook() noexcept {
    if (!gDestroyHooked)
        return;
    MH_DisableHook(reinterpret_cast<void*>(gSceneBase + kSceneWorldDestroy));
    MH_RemoveHook(reinterpret_cast<void*>(gSceneBase + kSceneWorldDestroy));
    gDestroyHooked = false;
    gOriginalDestroy = nullptr;
}

// Create one light or prop. A prop whose model is still loading leaves no live
// entry so the next load revision retries it; a failed model records Failed so
// the reconciler never spins on a bad path.
void create_item(const Item& item, void* world) noexcept {
    // Before any engine call, prove the world is still registered and carries
    // the reviewed CSceneWorld vtable.
    if (!world_alive(world))
        return;
    if (!item.is_light) {
        if (!item.has_model())
            return;
        const LoadSlot* slot = find_slot(item.model);
        const auto state = slot ? LoadState(slot->state.load(std::memory_order_acquire))
                                : LoadState::Empty;
        if (state == LoadState::Empty) {
            request_model(item.model);
            return;
        }
        if (state == LoadState::Pending)
            return;
        if (state == LoadState::Failed) {
            add_owned(nullptr, item, LiveState::Failed);
            return;
        }
        void* model = slot->handle.load(std::memory_order_acquire);
        scene_sandbox::Transform transform{};
        if (!model || !scene_sandbox::build_transform(item, transform)) {
            add_owned(nullptr, item, LiveState::Failed);
            return;
        }
        void* object = nullptr;
        __try {
            object = gCreateMesh(gMesh, model, &transform, nullptr, scene_sandbox::kPropObjectFlags,
                                 scene_sandbox::prop_type_flags(item.cast_shadows()), world);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            object = nullptr;
        }
        if (!object) {
            add_owned(nullptr, item, LiveState::Failed);
            set_error(Error::CreateFailed, "MeshSystem001 refused a static prop.");
            return;
        }
        sync_flags(object, item);
        add_owned(object, item, LiveState::Spawned);
        return;
    }
    alignas(16) unsigned char desc[scene_sandbox::kLightDescBytes]{};
    if (!scene_sandbox::build_light_desc(item, desc)) {
        add_owned(nullptr, item, LiveState::Failed);
        return;
    }
    normalize_desc(desc);
    void* object = nullptr;
    __try {
        object = gCreateLight(gScene, desc, world);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        object = nullptr;
    }
    if (!object) {
        add_owned(nullptr, item, LiveState::Failed);
        set_error(Error::CreateFailed, "SceneSystem_002 refused a light object.");
        return;
    }
    sync_flags(object, item);
    add_owned(object, item, LiveState::Spawned);
}

void update_transform(void* object, const Item& item) noexcept {
    if (!object || item.is_light)
        return;
    scene_sandbox::Transform transform{};
    if (!scene_sandbox::build_transform(item, transform))
        return;
    unsigned char* bytes = static_cast<unsigned char*>(object);
    if (!scene_sandbox::write_matrix3x4(transform, bytes + kObjectPropMatrix))
        return;
    __try {
        if (gMeshBounds)
            gMeshBounds(object);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

void update_light(void* object, const Item& item) noexcept {
    alignas(16) unsigned char desc[scene_sandbox::kLightDescBytes]{};
    if (!object || !scene_sandbox::build_light_desc(item, desc))
        return;
    normalize_desc(desc);
    auto* bytes = static_cast<unsigned char*>(object);
    std::memcpy(bytes + kObjectLightDesc, desc, sizeof(desc));
    write_owner(object, item);
    apply_visibility(object, item);
    __try {
        if (gLightBounds)
            gLightBounds(object, bytes + kObjectLightPositionA,
                         bytes + kObjectLightPositionB);
        if (gSyncFlags)
            gSyncFlags(gScene, object);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

void apply_plan(const Plan& plan, const Config& desired, void* world) noexcept {
    if (!world_alive(world)) {
        // The world died between the tick's validation and this call. Drop the
        // handles without touching a scene system that no longer owns them.
        drop_all(true);
        return;
    }
    if (plan.world_reset)
        drop_all(true);
    for (std::size_t index = 0; index < plan.delete_count; ++index) {
        std::size_t position = 0;
        if (!find_owned(plan.deletes[index], &position))
            continue;
        if (gLive[position].object && gDeleteObject) {
            __try {
                gDeleteObject(gScene, gLive[position].object);
            } __except (EXCEPTION_EXECUTE_HANDLER) {
            }
        }
        remove_owned(position);
    }
    for (std::size_t index = 0; index < plan.create_count; ++index) {
        const Item* item = desired.find(plan.creates[index]);
        if (item)
            create_item(*item, world);
    }
    for (std::size_t index = 0; index < plan.transform_count; ++index) {
        Owned* owned = find_owned(plan.transforms[index]);
        const Item* item = desired.find(plan.transforms[index]);
        if (owned && item) {
            update_transform(owned->object, *item);
            for (int axis = 0; axis < 3; ++axis) {
                owned->state.position[axis] = item->position[axis];
                owned->state.angles[axis] = item->angles[axis];
            }
            owned->state.scale = item->scale;
        }
    }
    for (std::size_t index = 0; index < plan.light_count; ++index) {
        Owned* owned = find_owned(plan.lights[index]);
        const Item* item = desired.find(plan.lights[index]);
        if (owned && item) {
            update_light(owned->object, *item);
            owned->state.light_type = item->light_type;
            owned->state.flags = item->flags;
            owned->state.scale = item->scale;
            for (int axis = 0; axis < 3; ++axis) {
                owned->state.position[axis] = item->position[axis];
                owned->state.angles[axis] = item->angles[axis];
                owned->state.color[axis] = item->color[axis];
            }
            owned->state.intensity = item->intensity;
            owned->state.radius = item->radius;
            owned->state.inner_cone = item->inner_cone;
            owned->state.outer_cone = item->outer_cone;
        }
    }
    for (std::size_t index = 0; index < plan.flags_count; ++index) {
        Owned* owned = find_owned(plan.flags[index]);
        const Item* item = desired.find(plan.flags[index]);
        if (owned && item && owned->object) {
            // A light's visibility and shadow flags live in its desc (color,
            // +0x3D): rewrite the whole desc so a hide really silences it.
            if (item->is_light)
                update_light(owned->object, *item);
            else
                sync_flags(owned->object, *item);
            owned->state.flags = item->flags;
        }
    }
    std::uint32_t props = 0, lights = 0, failed = 0;
    for (std::size_t index = 0; index < gLiveCount; ++index) {
        if (gLive[index].state.state == LiveState::Failed) {
            ++failed;
        } else if (gLive[index].object) {
            if (gLive[index].state.is_light)
                ++lights;
            else
                ++props;
        }
    }
    std::uint32_t spawnable = 0;
    for (std::uint32_t index = 0; index < desired.count; ++index)
        if (scene_sandbox::spawnable(desired.items[index]))
            ++spawnable;
    gSpawnedProps.store(props, std::memory_order_relaxed);
    gSpawnedLights.store(lights, std::memory_order_relaxed);
    gPendingItems.store(spawnable > props + lights + failed
                            ? spawnable - props - lights - failed
                            : 0,
                        std::memory_order_relaxed);
    gRejectedRows.store(desired.rejected, std::memory_order_relaxed);
}

bool initialize_locked(std::uintptr_t client_base) noexcept {
    if (gReady.load(std::memory_order_acquire))
        return true;
    if (gFatal.load(std::memory_order_acquire))
        return false;
    if (!verify_modules(client_base))
        return false;
    install_destroy_hook();
    player_capture::set_scene_world_observer(&observe_scene_world);
    gReady.store(true, std::memory_order_release);
    return true;
}
} // namespace

void submit_desired(const Config& config) noexcept {
    try {
        std::atomic_store(&gDesired, std::make_shared<const Config>(config));
    } catch (...) {
    }
    gRejectedRows.store(config.rejected, std::memory_order_relaxed);
}

void clear_desired() noexcept {
    submit_desired(Config{});
}

bool initialize(std::uintptr_t client_base) noexcept {
    // The bridge worker owns this call; the spin lock also keeps a late retry
    // from racing a shutdown that is tearing the loader down.
    if (gLock.test_and_set(std::memory_order_acquire))
        return gReady.load(std::memory_order_acquire);
    const bool result = initialize_locked(client_base);
    gLock.clear(std::memory_order_release);
    return result;
}

bool available() noexcept {
    return gReady.load(std::memory_order_acquire);
}

void observe_scene_world(void* world) noexcept {
    if (!world)
        return;
    if (gObservedWorld.load(std::memory_order_relaxed) != world)
        gObservedWorld.store(world, std::memory_order_release);
}

void set_player_handle(std::uint32_t handle) noexcept {
    gPlayerHandle.store(handle, std::memory_order_release);
}

void set_drag_override(std::uint32_t uid, const float position[3], const float angles[3],
                       float scale) noexcept {
    if (!uid || !position || !angles)
        return;
    std::lock_guard<std::mutex> lock(gDragMutex);
    gDrag.active = true;
    gDrag.uid = uid;
    for (int axis = 0; axis < 3; ++axis) {
        gDrag.position[axis] = position[axis];
        gDrag.angles[axis] = angles[axis];
    }
    gDrag.scale = scale;
    ++gDragRevision;
}

void clear_drag_override() noexcept {
    std::lock_guard<std::mutex> lock(gDragMutex);
    if (gDrag.active)
        gDrag.active = false;
    ++gDragRevision;
}

void tick_on_game_thread() noexcept {
    gTicks.fetch_add(1, std::memory_order_relaxed);
    const bool stopping = gShutdownRequested.load(std::memory_order_acquire) != 0;
    if (!gReady.load(std::memory_order_acquire) && !stopping)
        return;
    if (gLock.test_and_set(std::memory_order_acquire))
        return;
    struct Unlock {
        std::atomic_flag& lock;
        ~Unlock() { lock.clear(std::memory_order_release); }
    } unlock{gLock};
    if (stopping) {
        // Session release: delete every Dolly object while the scene system and
        // world are still valid, then let shutdown() finish the teardown.
        clear_drag_override();
        void* dying = gWorld.load(std::memory_order_acquire);
        if (dying && world_alive(dying))
            drop_all(false);
        else
            drop_all(true);
        release_models();
        gWorld.store(nullptr, std::memory_order_release);
        gWorldReady.store(0, std::memory_order_relaxed);
        gWorldGeneration.fetch_add(1, std::memory_order_acq_rel);
        gHandlesGeneration = gWorldGeneration.load(std::memory_order_relaxed);
        gShutdownDone.store(1, std::memory_order_release);
        return;
    }
    if (void* killed = gKilledWorld.exchange(nullptr, std::memory_order_acq_rel)) {
        if (killed == gWorld.load(std::memory_order_acquire)) {
            // The override pointed at objects in the destroyed world.
            clear_drag_override();
            drop_all(true);
            gWorld.store(nullptr, std::memory_order_release);
            gWorldReady.store(0, std::memory_order_relaxed);
            gWorldGeneration.fetch_add(1, std::memory_order_acq_rel);
            gHandlesGeneration = gWorldGeneration.load(std::memory_order_relaxed);
        }
    }
    void* world = gWorld.load(std::memory_order_acquire);
    if (world && !world_alive(world)) {
        // The world died without the hook (or before it was installed). Its
        // objects are gone with it; never dereference them again.
        clear_drag_override();
        drop_all(true);
        gWorld.store(nullptr, std::memory_order_release);
        gWorldReady.store(0, std::memory_order_relaxed);
        gWorldGeneration.fetch_add(1, std::memory_order_acq_rel);
        gHandlesGeneration = gWorldGeneration.load(std::memory_order_relaxed);
        world = nullptr;
        set_error(Error::WorldStale, "The replay scene world was destroyed; handles dropped.");
    }
    if (!world) {
        void* observed = gObservedWorld.load(std::memory_order_acquire);
        if (observed && world_alive(observed)) {
            world = observed;
            gWorld.store(observed, std::memory_order_release);
            gWorldGeneration.fetch_add(1, std::memory_order_acq_rel);
            gWorldReady.store(1, std::memory_order_relaxed);
            set_error(Error::None, "");
        } else if (observed && gLastError.load(std::memory_order_relaxed) == 0) {
            std::uint32_t reg_count = 0;
            std::uintptr_t obs_vt = 0;
            probe_world_diag(observed, reg_count, obs_vt);
            char diag[192]{};
            std::snprintf(diag, sizeof(diag),
                          "Observed world 0x%llx rejected (vt_rva=0x%llx, reg_count=%u).",
                          static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(observed)),
                          static_cast<unsigned long long>(obs_vt > gSceneBase ? obs_vt - gSceneBase : obs_vt),
                          reg_count);
            set_error(Error::None, diag);
        }
    }
    if (!world)
        return;
    poll_pending_models();
    std::shared_ptr<const Config> desired = std::atomic_load(&gDesired);
    if (!desired)
        return;
    // A live gizmo drag overrides one row's pose for this reconcile only. The
    // private copy is reused so a 120 fps drag allocates nothing per frame.
    DragOverride drag{};
    std::uint64_t drag_revision = 0;
    {
        std::lock_guard<std::mutex> lock(gDragMutex);
        drag = gDrag;
        drag_revision = gDragRevision;
    }
    const auto revision = gLoadRevision.load(std::memory_order_acquire);
    const auto generation = gWorldGeneration.load(std::memory_order_acquire);
    // Nothing changed: leave before the 42 KiB private copy. A stationary frame
    // of a 120 fps drag must stay cheap.
    if (desired->sequence == gAppliedSequence && revision == gAppliedLoadRevision &&
        gHandlesGeneration == generation && drag_revision == gAppliedDragRevision)
        return;
    static Config override_config;
    const Config* effective = desired.get();
    if (drag.active) {
        override_config = *desired;
        if (scene_sandbox::apply_drag_override(override_config, drag.uid, drag.position,
                                               drag.angles, drag.scale))
            effective = &override_config;
    }
    for (std::size_t index = 0; index < gLiveCount; ++index)
        gReconcileInput[index] = gLive[index].state;
    const Plan plan = scene_sandbox::reconcile(*effective, gReconcileInput.data(), gLiveCount,
                                               gHandlesGeneration, generation);
    apply_plan(plan, *effective, world);
    gAppliedSequence = effective->sequence;
    gAppliedLoadRevision = revision;
    gHandlesGeneration = generation;
    gAppliedDragRevision = drag_revision;
}

void shutdown() noexcept {
    if (!gReady.exchange(false, std::memory_order_acq_rel)) {
        gShutdownRequested.store(0, std::memory_order_release);
        gShutdownDone.store(0, std::memory_order_release);
        release_models();
        return;
    }
    // The scene system must be touched on the game/render thread. Ask the next
    // tick to delete, and give it a bounded moment before invalidating instead.
    gShutdownRequested.store(1, std::memory_order_release);
    gShutdownDone.store(0, std::memory_order_release);
    for (int attempt = 0; attempt < 200; ++attempt) {
        if (!gWorld.load(std::memory_order_acquire) ||
            gShutdownDone.load(std::memory_order_acquire))
            break;
        Sleep(5);
    }
    bool acquired = false;
    for (int attempt = 0; attempt < 200; ++attempt) {
        if (!gLock.test_and_set(std::memory_order_acquire)) {
            acquired = true;
            break;
        }
        Sleep(1);
    }
    if (acquired) {
        drop_all(true);
        release_models();
        gWorld.store(nullptr, std::memory_order_release);
        gWorldGeneration.fetch_add(1, std::memory_order_acq_rel);
        gHandlesGeneration = gWorldGeneration.load(std::memory_order_relaxed);
        gLock.clear(std::memory_order_release);
    } else {
        // The game thread still owns gLock: never clear a lock we do not hold.
        gWorld.store(nullptr, std::memory_order_release);
        gWorldGeneration.fetch_add(1, std::memory_order_acq_rel);
    }
    gShutdownRequested.store(0, std::memory_order_release);
    gShutdownDone.store(0, std::memory_order_release);
    gWorldReady.store(0, std::memory_order_relaxed);
    player_capture::set_scene_world_observer(nullptr);
    uninstall_destroy_hook();
    clear_drag_override();
    std::atomic_store(&gDesired, std::shared_ptr<const Config>{});
}

SceneSandboxRuntimeStatus status() noexcept {
    SceneSandboxRuntimeStatus result{};
    result.available = gReady.load(std::memory_order_acquire) ? 1u : 0u;
    result.world_ready = gWorldReady.load(std::memory_order_relaxed);
    result.spawned_props = gSpawnedProps.load(std::memory_order_relaxed);
    result.spawned_lights = gSpawnedLights.load(std::memory_order_relaxed);
    result.pending_items = gPendingItems.load(std::memory_order_relaxed);
    result.rejected_rows = gRejectedRows.load(std::memory_order_relaxed);
    result.world_generation = gWorldGeneration.load(std::memory_order_relaxed);
    result.last_error = gLastError.load(std::memory_order_relaxed);
    result.ticks = gTicks.load(std::memory_order_relaxed);
    result.last_owner_handle = gLastOwnerHandle.load(std::memory_order_relaxed);
    result.world_ptr = reinterpret_cast<std::uint64_t>(gWorld.load(std::memory_order_acquire));
    std::uint32_t loading = 0, failed = 0, cached = 0;
    for (const auto& slot : gSlots) {
        switch (LoadState(slot.state.load(std::memory_order_acquire))) {
        case LoadState::Pending:
            ++loading;
            break;
        case LoadState::Failed:
            ++failed;
            break;
        case LoadState::Ready:
            ++cached;
            break;
        case LoadState::Empty:
            break;
        }
    }
    result.loading_models = loading;
    result.failed_models = failed;
    result.model_cache_entries = cached;
    return result;
}

const char* last_error() noexcept {
    return gLastErrorText;
}

} // namespace dolly::scene_sandbox_runtime
