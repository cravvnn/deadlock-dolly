#include "dolly_follow_anchor_generated.hpp"

const FollowAnchorProfile* gFollowAnchorProfile = &kFollowAnchorProfiles[0];

using FollowCompositionFn = void(__fastcall*)(void*, void*, float, dolly::FollowDescriptor*);
using FollowBlendFn = void(__fastcall*)(float, const dolly::FollowDescriptor*,
                                        const dolly::FollowDescriptor*, dolly::FollowDescriptor*);
FollowCompositionFn gOriginalFollowComposition = nullptr;
FollowBlendFn gOriginalFollowBlend = nullptr;
std::atomic<bool> gFollowAnchorInstalled{false};
std::atomic<std::uint64_t> gFollowAnchorScopes{0}, gFollowAnchorBlends{0},
    gFollowAnchorCorrections{0}, gFollowAnchorRejected{0};
std::atomic<std::uint32_t> gFollowAnchorTarget{0};

struct FollowAnchorContext {
    std::uintptr_t camera = 0, pawn = 0;
    std::uint32_t sequence = 0, handle = 0;
    std::array<float, 3> anchor{};
    std::shared_ptr<const Command> command;
};
thread_local const FollowAnchorContext* gFollowAnchorContext = nullptr;

static bool follow_anchor_enabled() noexcept {
    CvarRef ref{}, after{};
    std::uintptr_t name = 0;
    std::uint16_t type = 0;
    std::uint64_t flags = 0;
    unsigned char enabled = 0;
    constexpr char expected[] = "citadel_camera_overrides_enabled";
    char actual[sizeof(expected)]{};
    constexpr auto blocked = (1ull << 2) | (1ull << 9) | (1ull << 10) | (1ull << 13) |
                             (1ull << 15) | (1ull << 18) | (1ull << 22);
    return read_value(gClient + gFollowAnchorProfile->rig, ref) && (ref.id & 0xffff) != 0xffff &&
           ref.data && read_value(ref.data, name) && read_memory(name, actual, sizeof(actual)) &&
           !std::memcmp(actual, expected, sizeof(actual)) && read_value(ref.data + 0x28, type) &&
           type == 0 && read_value(ref.data + 0x30, flags) && !(flags & blocked) &&
           (flags & 0x80080) == 0x80080 && read_value(ref.data + 0x58, enabled) && enabled == 1 &&
           read_value(gClient + gFollowAnchorProfile->rig, after) && after.id == ref.id &&
           after.data == ref.data;
}

static bool follow_anchor_target(std::uintptr_t camera, std::uintptr_t pawn,
                                 std::uint32_t& target) noexcept {
    std::uintptr_t current = 0, table = 0, controller = 0, system = 0, observer = 0, services = 0;
    unsigned char blending = 0, mode = 0;
    std::uint32_t observer_handle = 0, camera_handle = 0;
    if (!read_value(gClient + gFollowAnchorProfile->manager, table) ||
        table != gClient + gFollowAnchorProfile->manager_table ||
        !read_value(gClient + gFollowAnchorProfile->manager + 0x28, current) || current != camera ||
        !read_value(gClient + gFollowAnchorProfile->manager + 0x38, blending) || blending ||
        !read_value(camera, table) || table != gClient + gFollowAnchorProfile->camera_table ||
        !read_value(gClient + gFollowAnchorProfile->controller, controller) || !controller ||
        !read_value(controller, table) ||
        table != gClient + gFollowAnchorProfile->controller_table ||
        !read_value(controller + 0x6bc, observer_handle) ||
        !read_value(gClient + gFollowAnchorProfile->entity_list, system) || !system)
        return false;
    const auto resolve = [&](std::uint32_t handle, std::uintptr_t& instance) {
        auto index = handle & 0x7fff;
        std::uintptr_t chunk = 0, identity = 0, back = 0;
        std::uint32_t actual = 0;
        if (handle == 0xffffffff || handle == 0xfffffffe || index >= 0x7fff ||
            !read_value(system + 8 * (index >> 9), chunk) || !chunk)
            return false;
        identity = chunk + 0x70 * (index & 0x1ff);
        return read_value(identity, instance) && instance && read_value(identity + 0x10, actual) &&
               actual == handle && read_value(instance + 0x10, back) && back == identity;
    };
    if (!resolve(observer_handle, observer) || !read_value(observer, table))
        return false;
    const auto observer_type = table;
    if ((table != gClient + gFollowAnchorProfile->observer_table &&
         (!gFollowAnchorProfile->local_player_table ||
          table != gClient + gFollowAnchorProfile->local_player_table)) ||
        !read_value(observer + gFollowAnchorProfile->observer_services_offset, services) ||
        !services || !read_value(services, table) ||
        (table != gClient + gFollowAnchorProfile->services_table &&
         table != gClient + gFollowAnchorProfile->observer_base) ||
        !read_value(services + 0x48, mode) || (mode != 2 && mode != 3) ||
        !read_value(services + 0x4c, target) || !read_value(camera + 0xb0, camera_handle) ||
        camera_handle != target)
        return false;
    const auto service_type = table;
    std::uintptr_t selected = 0;
    if (!resolve(target, selected) || selected != pawn || !read_value(pawn, table) ||
        table != gClient + gFollowAnchorProfile->pawn_table)
        return false;
    std::uintptr_t again = 0;
    std::uint32_t handle_again = 0;
    unsigned char mode_again = 0;
    return read_value(gClient + gFollowAnchorProfile->manager, again) &&
           again == gClient + gFollowAnchorProfile->manager_table && read_value(camera, again) &&
           again == gClient + gFollowAnchorProfile->camera_table &&
           read_value(gClient + gFollowAnchorProfile->manager + 0x38, mode_again) &&
           mode_again == 0 && read_value(gClient + gFollowAnchorProfile->manager + 0x28, again) &&
           again == camera && read_value(gClient + gFollowAnchorProfile->entity_list, again) &&
           again == system && read_value(gClient + gFollowAnchorProfile->controller, again) &&
           again == controller && read_value(controller + 0x6bc, handle_again) &&
           handle_again == observer_handle && read_value(controller, again) &&
           again == gClient + gFollowAnchorProfile->controller_table &&
           resolve(observer_handle, again) && again == observer && read_value(observer, again) &&
           again == observer_type &&
           read_value(observer + gFollowAnchorProfile->observer_services_offset, again) &&
           again == services && read_value(services, again) && again == service_type &&
           read_value(services + 0x48, mode_again) && mode_again == mode &&
           read_value(services + 0x4c, handle_again) && handle_again == target &&
           read_value(camera + 0xb0, handle_again) && handle_again == target &&
           resolve(target, again) && again == pawn && read_value(pawn, again) &&
           again == gClient + gFollowAnchorProfile->pawn_table;
}

static bool follow_anchor_session(dolly::EditorFollowConfig& config,
                                  std::shared_ptr<const Command>& command) noexcept {
    if (!gFollowAnchorInstalled.load() || !gEditor ||
        WaitForSingleObject(gEditor, 0) != WAIT_TIMEOUT || gWorkerError.load() ||
        now_seconds() - gHeartbeatTime.load() >= 2 || !dolly::editor_follow_config(config) ||
        !dolly::follow_anchor_flags(config.flags) || !follow_anchor_enabled())
        return false;
    command = std::atomic_load(&gCommand);
    DemoState demo{};
    const bool game_owned = command &&
        (command->wire.mode == std::uint32_t(Mode::Release) ||
         ((command->wire.flags & kGamePov) && !(command->wire.flags & (kFrozen | kAspect)) &&
          !command->manual && command->path &&
          (command->wire.mode == std::uint32_t(Mode::Hold) ||
           command->wire.mode == std::uint32_t(Mode::Play) ||
           command->wire.mode == std::uint32_t(Mode::HoldCurrent))));
    if (!game_owned)
        return false;
    const bool demo_ok = read_demo(demo);
    return session_matches(command->wire.demo_name, demo_ok, demo);
}

static std::uint32_t stage_local_pawn_handle() noexcept {
    const FollowAnchorProfile* profile = gFollowAnchorProfile;
    if (!profile || !gClient)
        return 0;
    std::uintptr_t controller = 0, table = 0, system = 0, chunk = 0, pawn = 0, back = 0;
    std::uint32_t handle = 0, actual = 0;
    if (!read_value(gClient + profile->controller, controller) || !controller ||
        !read_value(controller, table) || table != gClient + profile->controller_table ||
        !read_value(controller + 0x6bc, handle) ||
        !read_value(gClient + profile->entity_list, system) || !system)
        return 0;
    const auto index = handle & 0x7fff;
    if (handle == 0xffffffff || handle == 0xfffffffe || index >= 0x7fff ||
        !read_value(system + 8 * (index >> 9), chunk) || !chunk)
        return 0;
    const auto identity = chunk + 0x70 * (index & 0x1ff);
    if (!read_value(identity, pawn) || !pawn || !read_value(identity + 0x10, actual) ||
        actual != handle || !read_value(pawn + 0x10, back) || back != identity ||
        !read_value(pawn, table))
        return 0;
    const bool player = table == gClient + profile->pawn_table ||
                        (profile->local_player_table &&
                         table == gClient + profile->local_player_table);
    return player ? handle : 0;
}

__declspec(noinline) static void __fastcall follow_composition_hook(
    void* camera, void* pawn, float delta, dolly::FollowDescriptor* descriptor) {
    FollowAnchorContext context{};
    dolly::EditorFollowConfig config{};
    dolly::FollowDescriptor input{};
    context.camera = reinterpret_cast<std::uintptr_t>(camera);
    context.pawn = reinterpret_cast<std::uintptr_t>(pawn);
    const auto previous = gFollowAnchorContext;
    gFollowAnchorContext = nullptr;
    if (follow_anchor_session(config, context.command) &&
        follow_anchor_target(context.camera, context.pawn, context.handle) &&
        read_value(reinterpret_cast<std::uintptr_t>(descriptor), input)) {
        context.sequence = config.sequence;
        std::copy_n(input.begin() + 3, 3, context.anchor.begin());
        if (std::all_of(context.anchor.begin(), context.anchor.end(),
                        [](float v) { return std::isfinite(v); })) {
            gFollowAnchorContext = &context;
            ++gFollowAnchorScopes;
        }
    }
    struct RestoreContext {
        const FollowAnchorContext* previous;
        ~RestoreContext() { gFollowAnchorContext = previous; }
    } restore{previous};
    gOriginalFollowComposition(camera, pawn, delta, descriptor);
}

__declspec(noinline) static void __fastcall follow_blend_hook(float weight,
                                                              const dolly::FollowDescriptor* a,
                                                              const dolly::FollowDescriptor* b,
                                                              dolly::FollowDescriptor* output) {
    const auto caller = reinterpret_cast<std::uintptr_t>(_ReturnAddress());
    const auto context = gFollowAnchorContext;
    if (caller == gClient + gFollowAnchorProfile->blend_caller && context) {
        ++gFollowAnchorBlends;
        dolly::EditorFollowConfig config{};
        std::shared_ptr<const Command> command;
        std::uint32_t target = 0;
        dolly::FollowDescriptor av{}, bv{};
        alignas(16) dolly::FollowDescriptor corrected{};
        float crouch = 0;
        const bool owned =
            a != b && a != output && b != output && follow_anchor_session(config, command) &&
            config.sequence == context->sequence && command == context->command &&
            follow_anchor_target(context->camera, context->pawn, target) &&
            target == context->handle && read_value(context->camera + 0x158, crouch) &&
            crouch == weight && read_value(reinterpret_cast<std::uintptr_t>(a), av) &&
            read_value(reinterpret_cast<std::uintptr_t>(b), bv);
        if (dolly::follow_anchor_copy(weight, owned, av, bv, context->anchor, corrected)) {
            gFollowAnchorTarget = target;
            ++gFollowAnchorCorrections;
            gOriginalFollowBlend(weight, &corrected, b, output);
            return;
        }
        ++gFollowAnchorRejected;
    }
    gOriginalFollowBlend(weight, a, b, output);
}

static bool follow_code_spans_match(const FollowAnchorProfile& profile) {
    if (!profile.spans || !profile.count || !profile.code_sha256)
        return false;
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    bool ok = false;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) >= 0 &&
        BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) >= 0) {
        std::vector<unsigned char> actual;
        bool hashed = true;
        for (std::size_t index = 0; index < profile.count; ++index) {
            const auto& span = profile.spans[index];
            if (!span.size || span.size > 0x100000) {
                hashed = false;
                break;
            }
            actual.resize(span.size);
            const std::uint64_t hdr[2] = {std::uint64_t(span.rva), std::uint64_t(span.size)};
            if (!read_memory(gClient + span.rva, actual.data(), actual.size()) ||
                BCryptHashData(hash, reinterpret_cast<PUCHAR>(const_cast<std::uint64_t*>(hdr)),
                               ULONG(sizeof(hdr)), 0) < 0 ||
                BCryptHashData(hash, actual.data(), ULONG(actual.size()), 0) < 0) {
                hashed = false;
                break;
            }
        }
        unsigned char digest[32]{};
        if (hashed && BCryptFinishHash(hash, digest, sizeof(digest), 0) >= 0) {
            static constexpr char digits[] = "0123456789abcdef";
            char hex[65]{};
            for (std::size_t i = 0; i < 32; ++i) {
                hex[i * 2] = digits[digest[i] >> 4];
                hex[i * 2 + 1] = digits[digest[i] & 15];
            }
            ok = std::strcmp(hex, profile.code_sha256) == 0;
        }
    }
    if (hash)
        BCryptDestroyHash(hash);
    if (alg)
        BCryptCloseAlgorithmProvider(alg, 0);
    return ok;
}

static FollowAnchorProfile gRemoteFollowAnchorProfile{};

static CapabilityResult install_follow_anchor(HMODULE client) {
    gFollowAnchorProfile = nullptr;
    bool from_remote = false;
    for (const auto& profile : kFollowAnchorProfiles)
        if (module_matches(client, profile.hash, profile.image_size)) {
            gFollowAnchorProfile = &profile;
            break;
        }
    if (!gFollowAnchorProfile && gRemoteDefinitions.loaded) {
        for (std::size_t i = 0; i < gRemoteDefinitions.follow_anchor_count; ++i) {
            const auto& r = gRemoteDefinitions.follow_anchors[i];
            if (!module_matches(client, r.sha256, r.image_size))
                continue;
            gRemoteFollowAnchorProfile = {};
            gRemoteFollowAnchorProfile.hash = r.sha256;
            gRemoteFollowAnchorProfile.image_size = r.image_size;
            gRemoteFollowAnchorProfile.controller = r.controller;
            gRemoteFollowAnchorProfile.observer_base = r.observer_base;
            gRemoteFollowAnchorProfile.composition = r.composition;
            gRemoteFollowAnchorProfile.blend = r.blend;
            gRemoteFollowAnchorProfile.blend_caller = r.blend_caller;
            gRemoteFollowAnchorProfile.rig = r.rig;
            gRemoteFollowAnchorProfile.manager = r.manager;
            gRemoteFollowAnchorProfile.manager_table = r.manager_table;
            gRemoteFollowAnchorProfile.camera_table = r.camera_table;
            gRemoteFollowAnchorProfile.controller_table = r.controller_table;
            gRemoteFollowAnchorProfile.entity_list = r.entity_list;
            gRemoteFollowAnchorProfile.observer_table = r.observer_table;
            gRemoteFollowAnchorProfile.services_table = r.services_table;
            gRemoteFollowAnchorProfile.pawn_table = r.pawn_table;
            gRemoteFollowAnchorProfile.observer_services_offset = r.observer_services_offset;
            gRemoteFollowAnchorProfile.local_player_table = r.local_player_table;
            gFollowAnchorProfile = &gRemoteFollowAnchorProfile;
            from_remote = true;
            break;
        }
    }
    if (!gFollowAnchorProfile)
        return {CapabilityState::NotRequired,
                CapabilityReason::None};
    if (!from_remote) {
        if (!follow_code_spans_match(*gFollowAnchorProfile))
            return {CapabilityState::Unavailable, CapabilityReason::SignatureMismatch};
    } else {
        // Verify blend_caller actually invokes blend via a 5-byte relative CALL.
        unsigned char call_bytes[5]{};
        if (gFollowAnchorProfile->blend_caller < 5 ||
            !read_memory(gClient + gFollowAnchorProfile->blend_caller - 5, call_bytes, 5) ||
            call_bytes[0] != 0xE8)
            return {CapabilityState::Unavailable, CapabilityReason::SignatureMismatch};
        std::int32_t disp = 0;
        std::memcpy(&disp, call_bytes + 1, 4);
        if (compat_detail::relative_target(gClient + gFollowAnchorProfile->blend_caller - 5, 5,
                                           disp) != gClient + gFollowAnchorProfile->blend)
            return {CapabilityState::Unavailable, CapabilityReason::SignatureMismatch};
    }
    struct Hooks {
        void* targets[2];
        void* callbacks[2];
        void** originals[2];
        bool create(unsigned i) {
            return MH_CreateHook(targets[i], callbacks[i], originals[i]) == MH_OK;
        }
        bool queue_enable(unsigned i) { return MH_QueueEnableHook(targets[i]) == MH_OK; }
        void queue_disable(unsigned i) { MH_QueueDisableHook(targets[i]); }
        void remove(unsigned i) { MH_RemoveHook(targets[i]); }
        void disable(unsigned i) { MH_DisableHook(targets[i]); }
        bool apply() { return MH_ApplyQueued() == MH_OK; }
    } hooks{{reinterpret_cast<void*>(gClient + gFollowAnchorProfile->composition),
             reinterpret_cast<void*>(gClient + gFollowAnchorProfile->blend)},
            {reinterpret_cast<void*>(follow_composition_hook),
             reinterpret_cast<void*>(follow_blend_hook)},
            {reinterpret_cast<void**>(&gOriginalFollowComposition),
             reinterpret_cast<void**>(&gOriginalFollowBlend)}};
    if (!install_optional_pair(hooks))
        return {CapabilityState::Unavailable, CapabilityReason::HookInstallation};
    gFollowAnchorInstalled = true;
    return {CapabilityState::Ready, CapabilityReason::None};
}

static void publish_follow_anchor(unsigned char* memory) noexcept {
    struct Diagnostics {
        char magic[8];
        std::uint32_t sequence, abi, flags, target;
        std::uint64_t scopes, blends, corrections, rejected;
    } value{};
    static_assert(sizeof(value) == 56, "Optional Follow diagnostics layout");
    std::memcpy(value.magic, "DLYFANC1", 8);
    value.abi = 1;
    value.flags = gFollowAnchorInstalled.load() ? 1 : 0;
    value.target = gFollowAnchorTarget.load();
    value.scopes = gFollowAnchorScopes.load();
    value.blends = gFollowAnchorBlends.load();
    value.corrections = gFollowAnchorCorrections.load();
    value.rejected = gFollowAnchorRejected.load();
    constexpr std::size_t kFollowAnchorDiagnosticsOffset = kControlBytes + 23088;
    static_assert(kFollowAnchorDiagnosticsOffset + sizeof(value) == kCapabilitiesOffset,
                  "Optional Follow diagnostics overlap the capability snapshot");
    publish_seqlocked(memory + kFollowAnchorDiagnosticsOffset, value);
}
