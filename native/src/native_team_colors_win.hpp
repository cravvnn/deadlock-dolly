// Replay Ally-green / Enemy-red HUD team-color hooks for bridge_win.cpp.
// Included inside bridge_win.cpp's anonymous namespace after native_follow_anchor_win.hpp.

using TeamColorTypeFn = int(__fastcall*)(int);
using EntityTeamColorTypeFn = int(__fastcall*)(void*);

TeamColorTypeFn gOrigTeamColorType = nullptr;
EntityTeamColorTypeFn gOrigEntityTeamColorType = nullptr;
std::atomic<bool> gTeamColorsInstalled{false};
std::atomic<std::uint8_t> gAllyEnemyObservedTeam{0};
std::atomic<std::uint32_t> gTeamColorsFieldOffset{0};
char gAllyEnemyLastDemo[128]{};
std::uint8_t gAllyEnemyStickyTeam = 0;

static int __fastcall hooked_team_color_type(int team) noexcept {
    const std::uint8_t obs = gAllyEnemyObservedTeam.load(std::memory_order_acquire);
    if (obs != 0) {
        const int mapped = dolly::team_colors::classify_pov_team_color(team, obs);
        if (mapped != 0)
            return mapped;
    }
    return gOrigTeamColorType(team);
}

static int __fastcall hooked_entity_team_color_type(void* entity) noexcept {
    const std::uint8_t obs = gAllyEnemyObservedTeam.load(std::memory_order_acquire);
    if (obs != 0 && entity != nullptr) {
        const std::uint32_t off = gTeamColorsFieldOffset.load(std::memory_order_acquire);
        if (off != 0) {
            const auto team = *reinterpret_cast<const std::uint8_t*>(
                reinterpret_cast<std::uintptr_t>(entity) + off);
            const int mapped = dolly::team_colors::classify_pov_team_color(int(team), obs);
            if (mapped != 0)
                return mapped;
        }
    }
    return gOrigEntityTeamColorType(entity);
}

static bool find_pe_text_section(HMODULE mod, const std::uint8_t*& out_ptr, std::size_t& out_size,
                                 std::uint32_t& out_rva) noexcept {
    out_ptr = nullptr;
    out_size = 0;
    out_rva = 0;
    if (!mod)
        return false;
    const auto* base = reinterpret_cast<const std::uint8_t*>(mod);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0)
        return false;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE)
        return false;
    const auto* sec = IMAGE_FIRST_SECTION(nt);
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
        if (std::memcmp(sec[i].Name, ".text", 5) == 0 &&
            (sec[i].Name[5] == '\0' || sec[i].Name[5] == ' ')) {
            out_ptr = base + sec[i].VirtualAddress;
            out_size = sec[i].Misc.VirtualSize ? sec[i].Misc.VirtualSize : sec[i].SizeOfRawData;
            out_rva = sec[i].VirtualAddress;
            return out_size > 0;
        }
    }
    return false;
}

static bool verify_spectator_team_colors_cvar_slot(std::uintptr_t client_base,
                                                   std::uint32_t cvar_data_ptr_rva) noexcept {
    std::uintptr_t cvar_data = 0;
    std::uintptr_t name_ptr = 0;
    constexpr char kExpected[] = "citadel_use_spectator_team_colors";
    char actual[sizeof(kExpected)]{};
    return read_value(client_base + cvar_data_ptr_rva, cvar_data) && cvar_data != 0 &&
           read_value(cvar_data, name_ptr) && name_ptr != 0 &&
           read_memory(name_ptr, actual, sizeof(actual)) &&
           std::memcmp(actual, kExpected, sizeof(actual)) == 0;
}

static bool install_replay_team_colors(HMODULE client) noexcept {
    if (gTeamColorsInstalled.load(std::memory_order_acquire))
        return true;
    if (!client)
        return false;
    const std::uint8_t* text = nullptr;
    std::size_t text_size = 0;
    std::uint32_t text_rva = 0;
    if (!find_pe_text_section(client, text, text_size, text_rva))
        return false;
    const auto found = dolly::team_colors::discover_in_text(text, text_size, text_rva);
    if (!found.ok)
        return false;
    const auto client_base = reinterpret_cast<std::uintptr_t>(client);
    if (!verify_spectator_team_colors_cvar_slot(client_base, found.team_cvar_ref_rva))
        return false;

    void* team_target = const_cast<std::uint8_t*>(text + found.team_fn_offset);
    void* entity_target = const_cast<std::uint8_t*>(text + found.entity_fn_offset);
    if (MH_CreateHook(team_target, reinterpret_cast<void*>(&hooked_team_color_type),
                      reinterpret_cast<void**>(&gOrigTeamColorType)) != MH_OK)
        return false;
    if (MH_CreateHook(entity_target, reinterpret_cast<void*>(&hooked_entity_team_color_type),
                      reinterpret_cast<void**>(&gOrigEntityTeamColorType)) != MH_OK) {
        MH_RemoveHook(team_target);
        gOrigTeamColorType = nullptr;
        return false;
    }
    gTeamColorsFieldOffset.store(found.team_field_offset, std::memory_order_release);
    if (MH_EnableHook(team_target) != MH_OK || MH_EnableHook(entity_target) != MH_OK) {
        MH_DisableHook(team_target);
        MH_DisableHook(entity_target);
        MH_RemoveHook(team_target);
        MH_RemoveHook(entity_target);
        gOrigTeamColorType = nullptr;
        gOrigEntityTeamColorType = nullptr;
        gTeamColorsFieldOffset.store(0u, std::memory_order_release);
        return false;
    }
    gTeamColorsInstalled.store(true, std::memory_order_release);
    return true;
}

static std::uint8_t read_live_observed_hero_team() noexcept {
    const FollowAnchorProfile* profile = gFollowAnchorProfile;
    const std::uint32_t team_off = gTeamColorsFieldOffset.load(std::memory_order_acquire);
    if (!profile || !gClient || !team_off)
        return 0;
    std::uintptr_t controller = 0, table = 0, system = 0, observer = 0, services = 0, pawn = 0;
    std::uint32_t observer_handle = 0, target_handle = 0;
    if (!read_value(gClient + profile->controller, controller) || !controller ||
        !read_value(controller, table) || table != gClient + profile->controller_table ||
        !read_value(controller + 0x6bc, observer_handle) ||
        !read_value(gClient + profile->entity_list, system) || !system)
        return 0;
    const auto resolve = [&](std::uint32_t handle, std::uintptr_t& instance) noexcept -> bool {
        const auto index = handle & 0x7fffu;
        std::uintptr_t chunk = 0, identity = 0, back = 0;
        std::uint32_t actual = 0;
        if (handle == 0xffffffffu || handle == 0xfffffffeu || index >= 0x7fffu ||
            !read_value(system + 8 * std::uintptr_t(index >> 9), chunk) || !chunk)
            return false;
        identity = chunk + 0x70 * std::uintptr_t(index & 0x1ffu);
        return read_value(identity, instance) && instance &&
               read_value(identity + 0x10, actual) && actual == handle &&
               read_value(instance + 0x10, back) && back == identity;
    };
    if (!resolve(observer_handle, observer) || !read_value(observer, table))
        return 0;
    if ((table != gClient + profile->observer_table &&
         (!profile->local_player_table || table != gClient + profile->local_player_table)) ||
        !read_value(observer + profile->observer_services_offset, services) || !services ||
        !read_value(services, table) ||
        (table != gClient + profile->services_table && table != gClient + profile->observer_base) ||
        !read_value(services + 0x4c, target_handle))
        return 0;
    if (!resolve(target_handle, pawn) || !read_value(pawn, table) ||
        table != gClient + profile->pawn_table)
        return 0;
    std::uint8_t team = 0;
    if (!read_value(pawn + team_off, team))
        return 0;
    return (team == dolly::team_colors::kTeamAmber || team == dolly::team_colors::kTeamSapphire)
               ? team
               : 0u;
}

static void update_replay_ally_enemy_colors(bool stage_session, bool demo_ok,
                                            const DemoState& demo) noexcept {
    if (!gTeamColorsInstalled.load(std::memory_order_acquire)) {
        gAllyEnemyObservedTeam.store(0u, std::memory_order_release);
        return;
    }
    const auto kf = editor_killfeed_config();
    if (stage_session || !demo_ok || !demo.playing || !kf.ally_enemy_minimap()) {
        gAllyEnemyObservedTeam.store(0u, std::memory_order_release);
        if (stage_session || !demo_ok || !demo.playing) {
            gAllyEnemyLastDemo[0] = '\0';
            gAllyEnemyStickyTeam = 0;
        }
        return;
    }
    if (std::strcmp(gAllyEnemyLastDemo, demo.name) != 0) {
        std::snprintf(gAllyEnemyLastDemo, sizeof(gAllyEnemyLastDemo), "%s", demo.name);
        gAllyEnemyStickyTeam = 0;
    }
    std::uint8_t team = !demo.seeking ? read_live_observed_hero_team() : 0u;
    if (team == 0 && (kf.followed_team == dolly::team_colors::kTeamAmber ||
                      kf.followed_team == dolly::team_colors::kTeamSapphire))
        team = kf.followed_team;
    if (team != 0)
        gAllyEnemyStickyTeam = team;
    else
        team = gAllyEnemyStickyTeam;
    gAllyEnemyObservedTeam.store(team, std::memory_order_release);
}

static void reset_replay_team_colors() noexcept {
    gAllyEnemyObservedTeam.store(0u, std::memory_order_release);
    gAllyEnemyStickyTeam = 0;
    gAllyEnemyLastDemo[0] = '\0';
}
