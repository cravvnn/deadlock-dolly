#pragma once
using MinimapUpdate = void(__fastcall*)(void*, void*);
MinimapUpdate gOriginalMinimapUpdate = nullptr;
std::atomic<std::uint64_t> gMinimapSkipped{0};
bool gMinimapGuardInstalled = false;

struct ActiveMinimapProfile {
    std::uintptr_t update = reviewed::ReplayCamera::MINIMAP_UPDATE;
    std::uintptr_t callers[3] = {reviewed::ReplayCamera::MINIMAP_CALLERS[0],
                                 reviewed::ReplayCamera::MINIMAP_CALLERS[1],
                                 reviewed::ReplayCamera::MINIMAP_CALLERS[2]};
    std::uintptr_t vtable = reviewed::ReplayCamera::MINIMAP_VTABLE;
    std::uintptr_t range_read = reviewed::ReplayCamera::MINIMAP_RANGE_READ;
    unsigned char update_prefix[32]{};
    unsigned char range_read_bytes[15]{};
};
ActiveMinimapProfile gActiveMinimap{};

__declspec(noinline) static void __fastcall minimap_update_hook(void* self, void* icon) {
    namespace profile = reviewed::ReplayCamera;
    const auto caller = reinterpret_cast<std::uintptr_t>(_ReturnAddress());
    bool known_caller = false;
    for (auto site : gActiveMinimap.callers)
        known_caller |= caller == gClient + site;
    const MinimapIconLayout layout{gClient + gActiveMinimap.vtable, profile::MINIMAP_ICON_TYPE,
                                   profile::MINIMAP_ICON_CAST_RANGE};
    const auto read = [](std::uintptr_t address, auto& value) noexcept {
        return read_value(address, value);
    };
    const auto replay = []() noexcept {
        std::uintptr_t demo = 0, table = 0;
        if (!read_value(gEngine + gEngineLayout.demo_global, demo) || !read_value(demo, table) ||
            table != gEngine + gEngineLayout.demo_table)
            return false;
        const auto playing =
            reinterpret_cast<bool(__fastcall*)(void*)>(gEngine + gEngineLayout.playing);
        return playing(reinterpret_cast<void*>(demo));
    };
    if (incomplete_minimap_icon(known_caller, layout, reinterpret_cast<std::uintptr_t>(self),
                                reinterpret_cast<std::uintptr_t>(icon), read, replay)) {
        gMinimapSkipped.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    gOriginalMinimapUpdate(self, icon);
}

static bool install_minimap_guard(HMODULE client) {
    namespace profile = reviewed::ReplayCamera;
    bool matched = false;
    if (module_matches(client, profile::CLIENT_SHA256, profile::MINIMAP_CLIENT_IMAGE_SIZE)) {
        gActiveMinimap.update = profile::MINIMAP_UPDATE;
        for (std::size_t i = 0; i < 3; ++i)
            gActiveMinimap.callers[i] = profile::MINIMAP_CALLERS[i];
        gActiveMinimap.vtable = profile::MINIMAP_VTABLE;
        gActiveMinimap.range_read = profile::MINIMAP_RANGE_READ;
        std::memcpy(gActiveMinimap.update_prefix, profile::MINIMAP_UPDATE_PREFIX,
                    sizeof(gActiveMinimap.update_prefix));
        std::memcpy(gActiveMinimap.range_read_bytes, profile::MINIMAP_RANGE_READ_BYTES,
                    sizeof(gActiveMinimap.range_read_bytes));
        matched = true;
    } else if (gRemoteDefinitions.loaded) {
        for (std::size_t i = 0; i < gRemoteDefinitions.minimap_count; ++i) {
            const auto& remote = gRemoteDefinitions.minimaps[i];
            if (!module_matches(client, remote.sha256, remote.image_size))
                continue;
            gActiveMinimap.update = remote.update;
            for (std::size_t j = 0; j < 3; ++j)
                gActiveMinimap.callers[j] = remote.callers[j];
            gActiveMinimap.vtable = remote.vtable;
            gActiveMinimap.range_read = remote.range_read;
            std::memcpy(gActiveMinimap.update_prefix, remote.update_prefix,
                        sizeof(gActiveMinimap.update_prefix));
            std::memcpy(gActiveMinimap.range_read_bytes, remote.range_read_bytes,
                        sizeof(gActiveMinimap.range_read_bytes));
            matched = true;
            break;
        }
    }
    if (!matched)
        return true;
    const auto expected = gClient + gActiveMinimap.vtable;
    if (compat_detail::locate_vtable(client, "CHudMinimap") != expected)
        return false;
    unsigned char prefix[sizeof(gActiveMinimap.update_prefix)]{};
    unsigned char range[sizeof(gActiveMinimap.range_read_bytes)]{};
    if (!read_memory(gClient + gActiveMinimap.update, prefix, sizeof(prefix)) ||
        std::memcmp(prefix, gActiveMinimap.update_prefix, sizeof(prefix)) ||
        !read_memory(gClient + gActiveMinimap.range_read, range, sizeof(range)) ||
        std::memcmp(range, gActiveMinimap.range_read_bytes, sizeof(range)))
        return false;
    auto target = reinterpret_cast<void*>(gClient + gActiveMinimap.update);
    if (MH_CreateHook(target, reinterpret_cast<void*>(minimap_update_hook),
                      reinterpret_cast<void**>(&gOriginalMinimapUpdate)) != MH_OK ||
        !gOriginalMinimapUpdate || MH_EnableHook(target) != MH_OK)
        return false;
    gMinimapGuardInstalled = true;
    return true;
}

static void minimap_guard_diagnostics() noexcept {
    if (!gMinimapGuardInstalled)
        return;
    static ULONGLONG next = 0;
    static std::uint64_t written = UINT64_MAX;
    const auto now = GetTickCount64();
    const auto skipped = gMinimapSkipped.load(std::memory_order_relaxed);
    if (now < next || skipped == written)
        return;
    next = now + 1000;
    FILE* file = nullptr;
    const auto path = beside_module(L"dolly_minimap_guard.txt");
    if (!_wfopen_s(&file, path.c_str(), L"wb") && file) {
        std::fprintf(file, "DOLLY_MINIMAP_GUARD_1\ninstalled 1\nskipped %llu\n",
                     static_cast<unsigned long long>(skipped));
        std::fclose(file);
        written = skipped;
    }
}
