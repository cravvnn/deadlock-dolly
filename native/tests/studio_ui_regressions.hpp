#pragma once
#include "dolly_post_fx_runtime.hpp"
#include "dolly_post_fx_wire.hpp"
#include "dolly_fx_filter_wire.hpp"
#include "dolly_demo_workspace_wire.hpp"
// The Unified Studio overlay at one resolution (WARP proof captures when
// `output` is set): every card is a Kara surface that hugs its content.
//  - + Library: Kara's asset browser at its real 378 px column, no second
//    "Asset browser" title and no Stop / restore footer inside the shelf;
//  - Scene Outliner: hugs its rows under the shelf, never under the dock;
//  - inspector: one header, hugging Kara's inspector with no dead space and
//    no footer; a hero adds Object | Rig;
//  - tool strip: docked flush on the dock's top edge, following a dragged
//    dock; Kara's drawers open upward from it and hug their bodies;
//  - Whisper Bar and Quick Search stay on screen.
// Publish a Post-FX block the way the editor does (a fresh even sequence each
// time) and let the runtime accept it, so the Look drawer draws those settings.
static void publish_test_post_fx(const ::post_fx::Settings& settings) {
    static std::uint32_t sequence = 0;
    static std::vector<unsigned char> memory(dolly::kMappingBytes);
    sequence += 2;
    const auto wire = ::post_fx::encode(settings, sequence);
    std::memcpy(memory.data() + ::post_fx::kWireOffset, &wire, sizeof(wire));
    dolly::post_fx_runtime::poll_editor_block(memory.data());
}

// The B-14 preview look: Print Film Warm LUT, halation, Panini warp and grain.
static ::post_fx::Settings test_post_fx_active() {
    ::post_fx::Settings p;
    p.flags = ::post_fx::kFlagLut | ::post_fx::kFlagHalation | ::post_fx::kFlagGrain |
              ::post_fx::kFlagWarpAutoZoom;
    p.warp = ::post_fx::kWarpPanini;
    p.values[::post_fx::kWarpStrength] = 0.55f;
    return p;
}

// A Live FX filter list as the publisher writes it (DLYFXF01): replay systems
// around a teamfight, or the Stage's placed cues. Headshot is muted.
static std::shared_ptr<const ::fx_filter::Snapshot> test_fx_filter(bool stage,
                                                                    bool hide_all = false) {
    struct Row {
        std::uint64_t hash;
        std::uint8_t category, flags;
        std::uint16_t instances;
        const char *path, *name, *owner;
    };
    namespace fx = ::fx_filter;
    static const Row replay[]{
        {0x8db03fa97c3b43ddull, fx::kAbilities, fx::kItemEmitting, 3,
         "particles/abilities/kelvin/ice_beam_dmg.vpcf", "Ice Beam Dmg", "Kelvin"},
        {0x2b6ecfac619c1c2eull, fx::kCombat, fx::kItemEmitting, 6,
         "particles/weapon_fx/trooper/trooper_muzzle_flash.vpcf", "Muzzle Flash", "Trooper"},
        {0x7645af4f3cbadb29ull, fx::kAbilities, fx::kItemEmitting, 1,
         "particles/abilities/seven/seven_storm_cloud.vpcf", "Storm Cloud", "Seven"},
        {0x82c84e544b1ab301ull, fx::kWorld, fx::kItemEmitting, 2,
         "particles/generic/sprint.vpcf", "Sprint", "World"},
        {0x5636d1a1b37609e7ull, fx::kCombat, fx::kItemEmitting, 4,
         "particles/impact_glass.vpcf", "Impact Glass", "Combat"},
        {0x6fb00b4ffb416d04ull, fx::kCombat, fx::kItemHidden, 1,
         "particles/generic/headshot.vpcf", "Headshot", "Combat"},
        {0xf6558e8d15c9278aull, fx::kAbilities, 0, 1,
         "particles/upgrades/mystical_piano_hit.vpcf", "Mystical Piano Hit", "Abilities"},
        {0x6fc231bc160f6595ull, fx::kWorld, 0, 1,
         "particles/trooper/trooper_death_sn.vpcf", "Death Sn", "Trooper"},
        {0x7dc56c7b53b8d9d9ull, fx::kWorld, 0, 1,
         "particles/npc/neutrals/generic_neutral/neutral_ambient.vpcf", "Neutral Ambient", "NPC"},
    };
    static const Row cues[]{
        {0x5755985a185c1aceull, fx::kWorld, fx::kItemEmitting, 2,
         "particles/environment/creep_campfire.vpcf", "Creep Campfire", "Stage"},
        {0x8db03fa97c3b43ddull, fx::kAbilities, fx::kItemEmitting, 1,
         "particles/abilities/kelvin/ice_beam_dmg.vpcf", "Ice Beam Dmg", "Kelvin"},
        {0x6fb00b4ffb416d04ull, fx::kCombat, fx::kItemHidden, 1,
         "particles/generic/headshot.vpcf", "Headshot", "Stage"},
        {0x7645af4f3cbadb29ull, fx::kAbilities, 0, 1,
         "particles/abilities/seven/seven_storm_cloud.vpcf", "Storm Cloud", "Stage"},
    };
    auto snap = std::make_shared<fx::Snapshot>();
    const Row* rows = stage ? cues : replay;
    const std::uint32_t count = stage ? std::uint32_t(std::size(cues))
                                      : std::uint32_t(std::size(replay));
    for (std::uint32_t i = 0; i < count; ++i) {
        auto& it = snap->items[i];
        it.hash = rows[i].hash;
        it.category = rows[i].category;
        it.flags = rows[i].flags;
        it.instances = rows[i].instances;
        fx::copy_text(it.path, rows[i].path);
        fx::copy_text(it.name, rows[i].name);
        fx::copy_text(it.owner, rows[i].owner);
        snap->live += it.emitting() ? 1u : 0u;
        snap->hidden += it.hidden() ? 1u : 0u;
    }
    snap->count = count;
    snap->sequence = 2;
    snap->revision = 1;
    snap->tick = stage ? 4200 : 41260;
    snap->key = 'V';
    snap->flags = fx::kFlagAvailable | (stage ? fx::kFlagStage : 0u) |
                  (hide_all ? fx::kFlagHideAll : 0u);
    return snap;
}

// Clicks a list row's Solo pill or mute eye (screen px from the published well rect).
static ImVec2 fx_filter_row_control(const ImVec4& well, float s, unsigned row, bool eye,
                                    bool scrolls) {
    const float p1_x = well.z - s - (scrolls ? 6.0f * s : 0.0f);
    const float cy = well.y + s + (float(row) + 0.5f) * 48.0f * s;
    const float eye_x = p1_x - 32.0f * s;
    if (eye)
        return ImVec2(eye_x + 12.0f * s, cy);
    return ImVec2(eye_x - 8.0f * s - 14.0f * s, cy);
}

// A replay loop workspace as the publisher writes it (DLYDWS01): In / Out
// around two kills (ticks 4000 and 5000), loop on and seamless, four
// bookmarks in three colours (one inside the region, one on the kill at 6000)
// and, optionally, the Resume offer.
static std::shared_ptr<const ::demo_workspace_wire::Snapshot> test_demo_workspace(
    bool resume, std::uint32_t flags = ~0u) {
    namespace dw = ::demo_workspace_wire;
    auto ws = std::make_shared<dw::Snapshot>();
    ws->sequence = 2;
    ws->revision = 3;
    ws->flags = flags != ~0u ? flags
                             : dw::kFlagAvailable | dw::kFlagHasIn | dw::kFlagHasOut |
                                   dw::kFlagLoopOn | dw::kFlagSeamless | dw::kFlagRangeOk |
                                   (resume ? dw::kFlagResume : 0u);
    ws->in_tick = 3600;
    ws->out_tick = 5200;
    ws->resume_tick = resume ? 7424 : 0;
    ws->range_ticks = 1600;
    for (unsigned i = 0; i < dw::kKeyActions; ++i)
        ws->keys[i] = dw::kDefaultKeys[i];
    struct Row {
        std::uint32_t tick;
        std::uint8_t color;
        const char* label;
    };
    static const Row rows[]{{3800, 3, "Push mid"},
                            {6000, 2, "Ult combo"},
                            {7100, 0, "Teamfight"},
                            {8600, 3, "Reset"}};
    for (const Row& row : rows) {
        auto& m = ws->markers[ws->marker_count++];
        m.tick = row.tick;
        m.color = row.color;
        dw::fit_label(row.label, m.label);
    }
    return ws;
}

// Kara shared modals & Whisper Bar checks across 720p..2160p:
// Quick Search (##studio-palette), Settings (##studio-settings), and Whisper Bar.
static void kara_modal_regressions(ImVec2 size = ImVec2(1920, 1080),
                                   float dpi = 1.0f, const char* tag = "1080p") {
    auto* previous = ImGui::GetCurrentContext();
    const auto saved_snapshot = snapshot;
    const auto saved_actions = observed_actions;
    auto* ctx = ImGui::CreateContext();
    ImGui::SetCurrentContext(ctx);
    auto& io = ImGui::GetIO();
    io.DisplaySize = size;
    io.DeltaTime = 1.f / 60;
    io.IniFilename = nullptr;
    dolly::OverlayPanel panel;
    panel.set_rail_mode(1, false);
    panel.style_panel();
    panel.load_panel_fonts(dpi);
    if (dpi != 1.0f)
        ImGui::GetStyle().ScaleAllSizes(dpi);
    io.Fonts->Build();
    const float s = dolly::rail_layout_scale(io.DisplaySize);

    snapshot = {};
    snapshot.enabled = snapshot.focused = snapshot.ready = snapshot.paused = true;
    snapshot.manual_active = true;
    snapshot.stage = true;
    snapshot.owner = dolly::EditorOwner::Panel;
    snapshot.camera_count = 4;
    snapshot.horizontal_fov = 90;
    snapshot.duration = 8;
    snapshot.speed = 400;
    snapshot.pose = {-180, 0, 110, 10, 0, 0, 1.0};
    std::snprintf(snapshot.message, sizeof(snapshot.message), "%s", "Stage ready.");

    auto frame = [&] {
        ImGui::NewFrame();
        panel.draw_sandbox_scene(snapshot);
        panel.draw_rail(snapshot);
        ImGui::Render();
    };
    auto settle = [&](int n) {
        for (int i = 0; i < n; ++i)
            frame();
    };
    auto find = [&](const char* part) -> ImGuiWindow* {
        for (auto* w : ctx->Windows)
            if (w->Active && std::strstr(w->Name, part))
                return w;
        return nullptr;
    };
    auto on_screen = [&](ImVec4 r) {
        return r.z > r.x && r.w > r.y && r.x >= 0 && r.y >= 0 &&
               r.z <= size.x + 1.0f && r.w <= size.y + 1.0f;
    };

    settle(10);
    // 1. Quick Search palette opens on screen, registers as open drawer, and closes on Escape.
    panel.set_studio_palette_open(true);
    settle(3);
    require(find("##studio-palette") != nullptr && on_screen(panel.modal_rect()),
            "Kara modals: Quick Search missing or leaves screen");
    require(panel.rail_drawers_open(), "Kara modals: rail_drawers_open ignores Quick Search");
    panel.escape_rail_drawers();
    settle(2);
    require(!panel.studio_palette_open() && find("##studio-palette") == nullptr,
            "Kara modals: Escape did not close Quick Search");

    // 2. Settings modal opens on screen and closes on Escape.
    panel.set_studio_settings_open(true);
    settle(3);
    require(find("##studio-settings") != nullptr && on_screen(panel.modal_rect()),
            "Kara modals: Settings modal missing or leaves screen");
    require(panel.rail_drawers_open(), "Kara modals: rail_drawers_open ignores Settings");
    panel.escape_rail_drawers();
    settle(2);
    require(!panel.studio_settings_open() && find("##studio-settings") == nullptr,
            "Kara modals: Escape did not close Settings");

    // 3. Whisper Bar collapses bottom timeline to 40 px compact height.
    panel.set_studio_whisper(true);
    settle(3);
    auto* wb = find("##lite-timeline");
    require(wb != nullptr && wb->Size.y <= 52.0f * s &&
                wb->Pos.y + wb->Size.y <= size.y + 1.0f,
            "Kara modals: Whisper Bar height or placement invalid");
    panel.set_studio_whisper(false);
    settle(2);

    ImGui::DestroyContext(ctx);
    ImGui::SetCurrentContext(previous);
    snapshot = saved_snapshot;
    observed_actions = saved_actions;
    std::printf("Kara modals %s: Quick Search, Settings, and Whisper Bar passed.\n", tag);
}

// Replay's classic rail: the FX pill (tab 8) sits between Look and Export and
// owns Ambient particles, Stage FX and Clear stuck effects; Look no longer
// repeats them, and Look with Post-processing open (LUT + Halation + Panini +
// Grain) stops above the bottom dock, the default transport and the Anim dock.
static void replay_fx_rail_regressions() {
    auto* previous = ImGui::GetCurrentContext();
    const auto saved_snapshot = snapshot;
    const auto saved_actions = observed_actions;
    const auto empty = [](ImVec4 r) { return r.z <= r.x || r.w <= r.y; };
    for (const auto size :
         {ImVec2(1280, 720), ImVec2(1920, 1080), ImVec2(2560, 1440), ImVec2(3840, 2160)}) {
        auto* ctx = ImGui::CreateContext();
        ImGui::SetCurrentContext(ctx);
        auto& io = ImGui::GetIO();
        io.DisplaySize = size;
        io.DeltaTime = 1.f / 60;
        io.IniFilename = nullptr;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        {
            dolly::OverlayPanel panel;
            panel.style_panel();
            panel.kara_section_expand_all();
            panel.load_panel_fonts(1.5f);
            io.Fonts->Build();
            const float s = dolly::rail_layout_scale(io.DisplaySize);
            snapshot = {};
            snapshot.enabled = snapshot.focused = snapshot.ready = snapshot.paused =
                snapshot.manual_active = true;
            snapshot.owner = dolly::EditorOwner::Panel;
            snapshot.camera_count = 2;
            snapshot.selected_camera = 0;
            snapshot.horizontal_fov = 90;
            snapshot.duration = 3;
            snapshot.dof_available = snapshot.citadel_dof_available = true;
            snapshot.debug_view_available = true;
            snapshot.confetti_preset = 0;
            snapshot.confetti_spawn_height = 600;
            snapshot.confetti_intensity = 1;
            auto frame = [&] {
                ImGui::NewFrame();
                panel.draw_rail(snapshot);
                ImGui::Render();
            };
            auto settle = [&] {
                for (int n = 0; n < 55; ++n)
                    frame();
            };
            auto find = [&](const char* name) -> ImGuiWindow* {
                for (auto* w : ctx->Windows)
                    if (w->Active && std::strcmp(w->Name, name) == 0)
                        return w;
                return nullptr;
            };
            auto activate_tab = [&](unsigned tab) {
                panel.close_rail_drawers();
                settle();
                char name[32];
                std::snprintf(name, sizeof(name), "##rail-tab%u", tab);
                auto* button = find(name);
                require(button != nullptr, "Replay FX: a rail tab is missing");
                ctx->NavNextActivateId = button->GetID("##rail-button");
                frame();
                settle();
            };
            frame();
            settle();
            // 1. In Kara's dual-layout rail, FX (tab 8) lives on the Stage left
            //    edge (65x65 pill), not on the Replay top rail (6 pills).
            panel.set_rail_mode(1, false);
            settle();
            const ImVec4 fx = panel.rail_tab_rect(8);
            require(!empty(fx), "Stage FX: the FX pill did not draw on the Stage rail");
            require(std::abs((fx.z - fx.x) - 65 * s) <= 1.5f,
                    "Stage FX: the closed FX pill is not 65 px wide");
            require(empty(panel.ambient_particles_rect()),
                    "Stage FX: Ambient particles drew with every drawer closed");
            // 2. FX opens the 810 + 64 px two-column Kara Stage card: Stage FX on
            //    the left (360 px) and Live FX filter on the right (360 px).
            dolly::editor_set_fx_filter_snapshot_for_test(test_fx_filter(false));
            observed_actions.clear();
            activate_tab(8);
            require(panel.rail_drawers_open(), "Stage FX: the FX drawer did not open");
            require(observed_actions.empty(), "Stage FX: opening FX emitted an editor action");
            auto* fx_card = find("##rail-tab8");
            require(fx_card && std::abs(fx_card->Size.x - (810 + 64) * s) <= 2.0f * s,
                    "Stage FX: the FX drawer is not the Kara 810 px Stage card");
            const ImVec4 well = panel.fx_filter_well_rect();
            require(!empty(well) && well.x >= fx_card->Pos.x + 265 * s &&
                        well.z <= fx_card->Pos.x + fx_card->Size.x,
                    "Stage FX: the filter list well did not draw in the right column");
            // Hide all, Reset filters, a row's mute and Solo.
            const auto sent = [&](dolly::EditorAction action) -> const ObservedAction* {
                for (const auto& event : observed_actions)
                    if (event.action == action)
                        return &event;
                return nullptr;
            };
            auto* fx_body = find("##rail-scroll8") ? find("##rail-scroll8") : fx_card;
            observed_actions.clear();
            ctx->NavNextActivateId = fx_body->GetID("Hide all##fx-hide-all");
            frame();
            const auto* hide = sent(dolly::EditorAction::SetFxHideAll);
            require(hide && hide->value == 1, "Stage FX: Hide all did not send 1");
            observed_actions.clear();
            ctx->NavNextActivateId = fx_body->GetID("Reset##fx-reset");
            frame();
            const auto* reset = sent(dolly::EditorAction::ResetFxFilter);
            require(reset && reset->value == 0, "Stage FX: Reset did not send 0");
            const auto click = [&](ImVec2 at) {
                io.AddMousePosEvent(at.x, at.y);
                frame();
                frame();
                io.AddMouseButtonEvent(0, true);
                frame();
                io.AddMouseButtonEvent(0, false);
                frame();
                io.AddMousePosEvent(-100, -100);
                frame();
            };
            observed_actions.clear();
            click(fx_filter_row_control(well, s, 0, true, true));
            const auto* mute = sent(dolly::EditorAction::SetFxHidden);
            require(mute && mute->value == 0 && mute->pose[0] == 1 &&
                        mute->pose[1] == double(0x7c3b43ddu) &&
                        mute->pose[2] == double(0x8db03fa9u),
                    "Stage FX: the eye did not mute row 0 by its resource id");
            observed_actions.clear();
            click(fx_filter_row_control(well, s, 1, false, true));
            const auto* solo = sent(dolly::EditorAction::SetFxSolo);
            require(solo && solo->value == 1 && solo->pose[0] == double(0x619c1c2eu) &&
                        solo->pose[1] == double(0x2b6ecfacu),
                    "Stage FX: Solo did not send row 1's resource id");
            // Hide all on: the button reads Show all and sends 0.
            dolly::editor_set_fx_filter_snapshot_for_test(test_fx_filter(false, true));
            frame();
            observed_actions.clear();
            ctx->NavNextActivateId = fx_body->GetID("Show all##fx-hide-all");
            frame();
            hide = sent(dolly::EditorAction::SetFxHideAll);
            require(hide && hide->value == 0, "Stage FX: Show all did not send 0");
            // Playback keeps the filter inert.
            snapshot.playing = true;
            frame();
            observed_actions.clear();
            ctx->NavNextActivateId = fx_body->GetID("Show all##fx-hide-all");
            frame();
            click(fx_filter_row_control(well, s, 0, true, true));
            require(!sent(dolly::EditorAction::SetFxHideAll) &&
                        !sent(dolly::EditorAction::SetFxHidden),
                    "Stage FX: the filter changed during playback");
            snapshot.playing = false;
            dolly::editor_set_fx_filter_snapshot_for_test(test_fx_filter(false));
            frame();
            // 3. Replay Look (rail_mode 0) hosts Ambient particles (since FX moved to
            //    Stage) and holds Clear stuck effects under Scene appearance.
            panel.close_rail_drawers();
            panel.set_rail_mode(0, false);
            settle();
            activate_tab(3);
            require(!empty(panel.ambient_particles_rect()),
                    "Replay Look: Ambient particles did not draw in Look");
            auto* look_card = find("##rail-tab3");
            require(look_card != nullptr, "Replay FX: Look card did not open");
            observed_actions.clear();
            ctx->NavNextActivateId = look_card->GetID("Enable particles");
            frame();
            bool enabled = false;
            for (const auto& event : observed_actions)
                enabled |= event.action == dolly::EditorAction::SetConfettiEnabled &&
                           event.value == 1;
            require(enabled, "Replay Look: Enable particles did not send SetConfettiEnabled 1");
            observed_actions.clear();
            ctx->NavNextActivateId = look_card->GetID("Clear stuck effects");
            frame();
            bool cleared = false;
            for (const auto& event : observed_actions)
                cleared |= event.action == dolly::EditorAction::DestroyRagdolls;
            require(cleared, "Replay Look: Clear stuck effects did not send DestroyRagdolls");
            // Playback keeps Clear stuck effects inert.
            observed_actions.clear();
            snapshot.playing = true;
            frame();
            ctx->NavNextActivateId = look_card->GetID("Clear stuck effects");
            frame();
            for (const auto& event : observed_actions)
                require(event.action != dolly::EditorAction::DestroyRagdolls,
                        "Replay Look: Clear stuck effects fired during playback");
            snapshot.playing = false;
            // 4. Kara 12-18: open drawers may reach window height - 12 px (over
            //    the faded transport bar) and never overflow off the viewport.
            publish_test_post_fx(test_post_fx_active());
            panel.set_post_fx_open(true, false);
            panel.set_dock_mode(0);
            activate_tab(3);
            {
                auto* card = find("##rail-tab3");
                auto* bar = find("##lite-timeline");
                require(card && bar, "Replay FX: Look or the bottom dock did not draw");
                require(card->Pos.y + card->Size.y <= io.DisplaySize.y - 12 * s + 1,
                        "Replay FX: Look + Post-processing overflowed past the 12 px bottom margin");
                const ImVec4 rect = panel.rail_drawer_rect(3);
                require(rect.w <= io.DisplaySize.y - 12 * s + 1,
                        "Replay FX: Look's rect overflowed past the 12 px bottom margin");
            }
            panel.close_rail_drawers();
            panel.set_dock_mode(3);
            panel.set_rail_mode(1, false);
            settle();
            activate_tab(8);
            {
                auto* fx_open = find("##rail-tab8");
                auto* bar = find("##lite-timeline");
                require(fx_open && bar &&
                            fx_open->Pos.y + fx_open->Size.y <= io.DisplaySize.y - 12 * s + 1,
                        "Stage FX: the FX drawer overflowed past the 12 px bottom margin");
            }
            panel.set_rail_mode(0, false);
            panel.set_dock_mode(0);
            panel.set_post_fx_open(false, false);
            publish_test_post_fx(::post_fx::Settings{});
        }
        ImGui::DestroyContext(ctx);
    }
    ImGui::SetCurrentContext(previous);
    dolly::editor_set_fx_filter_snapshot_for_test(nullptr);
    snapshot = saved_snapshot;
    observed_actions = saved_actions;
    std::printf("Replay FX: the FX pill between Look and Export, its 897 px drawer (Live FX "
                "filter well, Hide all, Reset filters, mute and Solo by resource id, playback "
                "guard; Ambient particles on the right), Look without particles and Look + "
                "Post-processing clear of the transport and the Anim dock passed.\n");
}

// B-12 replay loop region on the real Kara transport at 1920x1080: no pill
// overlaps Pause after capture, Speed, FOV or another pill (Replay and
// Campaths, with and without the Resume chip), every label fits its pill with
// 8 px a side, both bracket hit rects exist and are disjoint, and an
// unavailable block (Stage, no replay) draws nothing.
static void replay_loop_rail_regressions() {
    namespace dw = ::demo_workspace_wire;
    auto* previous = ImGui::GetCurrentContext();
    const auto saved_snapshot = snapshot;
    const auto saved_actions = observed_actions;
    const auto empty = [](ImVec4 r) { return r.z <= r.x || r.w <= r.y; };
    const auto overlap = [](ImVec4 a, ImVec4 b) {
        return a.x < b.z - .5f && b.x < a.z - .5f && a.y < b.w - .5f && b.y < a.w - .5f;
    };
    auto* ctx = ImGui::CreateContext();
    ImGui::SetCurrentContext(ctx);
    auto& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(1920, 1080);
    io.DeltaTime = 1.f / 60;
    io.IniFilename = nullptr;
    {
        dolly::OverlayPanel panel;
        panel.style_panel();
        panel.load_panel_fonts(1.0f);
        io.Fonts->Build();
        snapshot = {};
        snapshot.enabled = snapshot.focused = snapshot.ready = snapshot.paused =
            snapshot.manual_active = true;
        snapshot.owner = dolly::EditorOwner::Panel;
        snapshot.camera_count = 2;
        snapshot.horizontal_fov = 90;
        snapshot.duration = 30;
        snapshot.tick = 4400;
        auto frame = [&] {
            ImGui::NewFrame();
            panel.draw_rail(snapshot);
            ImGui::Render();
        };
        auto settle = [&](int n) {
            for (int i = 0; i < n; ++i)
                frame();
        };
        // Label widths in design px (the kit measures inside a frame).
        auto text_width = [&](const char* label) {
            float w = 0;
            dolly::rail_kit::Context kit;
            ImGui::NewFrame();
            {
                dolly::rail_kit::Scope scope(kit);
                dolly::rail_kit::SetScale(1.0f);
                w = dolly::rail_kit::TextWidth(label);
            }
            ImGui::Render();
            return w;
        };
        using P = dolly::OverlayPanel;
        for (const unsigned mode : {0u, 1u})
            for (const bool resume : {false, true}) {
                dolly::editor_set_demo_workspace_snapshot_for_test(test_demo_workspace(resume));
                panel.set_dock_mode(mode);
                panel.set_timeline_view_for_test(mode ? 0.f : 2400.f, mode ? 30.f : 9600.f);
                observed_actions.clear();
                settle(6);
                const char* where = mode ? "Campaths" : "Replay";
                char what[160];
                require(observed_actions.empty(), "Loop bar: drawing sent an editor action");
                require(panel.replay_loop_items() > 0, "Loop bar: nothing drew");
                const ImVec4 fixed[]{panel.replay_loop_rect(P::kLoopPauseAfterCapture),
                                     panel.replay_loop_rect(P::kLoopSpeed),
                                     panel.replay_loop_rect(P::kLoopFov)};
                for (const ImVec4& r : fixed)
                    require(!empty(r), "Loop bar: Pause after capture, Speed or FOV is missing");
                std::vector<std::pair<unsigned, const char*>> pills{
                    {P::kLoopMarkPill, "Add mark"}, {P::kLoopInPill, "In"},
                    {P::kLoopOutPill, "Out"},       {P::kLoopTogglePill, nullptr},
                    {P::kLoopPrevPill, nullptr},    {P::kLoopNextPill, nullptr},
                    {P::kLoopReadout, nullptr}};
                if (resume) {
                    pills.push_back({P::kLoopResumePill, "Resume 01:56"});
                    pills.push_back({P::kLoopResumeClose, nullptr});
                }
                for (std::size_t i = 0; i < pills.size(); ++i) {
                    const ImVec4 r = panel.replay_loop_rect(pills[i].first);
                    std::snprintf(what, sizeof(what), "Loop bar (%s): pill %u is missing", where,
                                  pills[i].first);
                    require(!empty(r), what);
                    for (const ImVec4& f : fixed) {
                        std::snprintf(what, sizeof(what),
                                      "Loop bar (%s%s): pill %u overlaps Pause after capture, "
                                      "Speed or FOV",
                                      where, resume ? ", Resume" : "", pills[i].first);
                        require(!overlap(r, f), what);
                    }
                    for (std::size_t j = 0; j < i; ++j) {
                        std::snprintf(what, sizeof(what), "Loop bar (%s): pills %u and %u overlap",
                                      where, pills[i].first, pills[j].first);
                        require(!overlap(r, panel.replay_loop_rect(pills[j].first)), what);
                    }
                    if (pills[i].second) {
                        const float w = r.z - r.x;
                        std::snprintf(what, sizeof(what),
                                      "Loop bar (%s): \"%s\" (%.1f px) does not fit its %.0f px pill",
                                      where, pills[i].second, text_width(pills[i].second), w);
                        require(text_width(pills[i].second) + 12 <= w + .5f, what);
                    }
                }
                // The bracket handles: both hit rects on Replay and anchored
                // Campaths (any on-view handles are disjoint and full ruler height).
                const ImVec4 in = panel.replay_loop_rect(P::kLoopInHandle);
                const ImVec4 out = panel.replay_loop_rect(P::kLoopOutHandle);
                if (mode) {
                    require(!empty(in) || !empty(out),
                            "Loop bar (Campaths): anchored bracket handles are missing");
                    if (!empty(in) && !empty(out))
                        require(in.z <= out.x + .01f && std::abs((in.w - in.y) - 20) < .5f,
                                "Loop bar (Campaths): bracket hit rects overlap");
                } else {
                    require(!empty(in) && !empty(out) && in.z <= out.x + .01f &&
                                std::abs((in.w - in.y) - 20) < .5f,
                            "Loop bar (Replay): the bracket hit rects are missing or overlap");
                }
            }
        // Dragging Out commits one SetLoopRange on release; Esc cancels.
        {
            dolly::editor_set_demo_workspace_snapshot_for_test(test_demo_workspace(false));
            panel.set_dock_mode(0);
            panel.set_timeline_view_for_test(2400.f, 9600.f);
            settle(4);
            const ImVec4 out = panel.replay_loop_rect(P::kLoopOutHandle);
            const ImVec2 at((out.x + out.z) * .5f, (out.y + out.w) * .5f);
            observed_actions.clear();
            io.AddMousePosEvent(at.x, at.y);
            frame();
            frame();
            io.AddMouseButtonEvent(0, true);
            frame();
            io.AddMousePosEvent(at.x + 40, at.y);
            frame();
            frame();
            require(observed_actions.empty(), "Loop drag: sent before the release");
            io.AddMouseButtonEvent(0, false);
            frame();
            frame();
            require(observed_actions.size() == 1 &&
                        observed_actions[0].action == dolly::EditorAction::SetLoopRange &&
                        observed_actions[0].pose[0] == 3600 && observed_actions[0].pose[1] > 5200,
                    "Loop drag: Out did not commit one SetLoopRange");
            observed_actions.clear();
            io.AddMousePosEvent(at.x, at.y);
            frame();
            io.AddMouseButtonEvent(0, true);
            frame();
            io.AddMousePosEvent(at.x - 30, at.y);
            frame();
            io.AddKeyEvent(ImGuiKey_Escape, true);
            frame();
            io.AddKeyEvent(ImGuiKey_Escape, false);
            io.AddMouseButtonEvent(0, false);
            frame();
            frame();
            require(observed_actions.empty(), "Loop drag: Escape did not cancel the drag");
            io.AddMousePosEvent(-100, -100);
            settle(2);
            // Dragging In on anchored Campaths converts shot seconds back to replay ticks.
            panel.set_dock_mode(1);
            panel.set_timeline_view_for_test(0.f, 32.f);
            settle(4);
            const ImVec4 cin = panel.replay_loop_rect(P::kLoopInHandle);
            require(!empty(cin), "Loop drag (Campaths): In handle is missing");
            const ImVec2 cat((cin.x + cin.z) * .5f, (cin.y + cin.w) * .5f);
            observed_actions.clear();
            io.AddMousePosEvent(cat.x, cat.y);
            frame();
            frame();
            io.AddMouseButtonEvent(0, true);
            frame();
            io.AddMousePosEvent(cat.x + 30, cat.y);
            frame();
            frame();
            io.AddMouseButtonEvent(0, false);
            frame();
            frame();
            require(observed_actions.size() == 1 &&
                        observed_actions[0].action == dolly::EditorAction::SetLoopRange &&
                        observed_actions[0].pose[0] > 3600 && observed_actions[0].pose[1] == 5200,
                    "Loop drag (Campaths): In did not commit SetLoopRange in replay ticks");
            io.AddMousePosEvent(-100, -100);
            settle(2);
        }
        // Unavailable (flags 0), no block, and a Stage: zero loop items.
        for (int variant = 0; variant < 3; ++variant) {
            dolly::editor_set_demo_workspace_snapshot_for_test(
                variant == 0 ? test_demo_workspace(false, 0u)
                : variant == 1 ? nullptr
                               : test_demo_workspace(false));
            snapshot.stage = variant == 2;
            panel.set_dock_mode(variant == 2 ? 3u : 0u);
            settle(4);
            require(panel.replay_loop_items() == 0 &&
                        empty(panel.replay_loop_rect(P::kLoopInPill)) &&
                        empty(panel.replay_loop_rect(P::kLoopInHandle)),
                    "Loop bar: an unavailable workspace drew loop items");
        }
        snapshot.stage = false;
        panel.set_dock_mode(0);
    }
    ImGui::DestroyContext(ctx);
    ImGui::SetCurrentContext(previous);
    dolly::editor_set_demo_workspace_snapshot_for_test(nullptr);
    snapshot = saved_snapshot;
    observed_actions = saved_actions;
    std::printf("Replay loop: the In / Out / Loop / Clear / + Mark pills and readout clear of "
                "Pause after capture, Speed and FOV on Replay and Campaths (with and without "
                "Resume), labels fit, disjoint bracket handles, one SetLoopRange per drag and "
                "nothing drawn without a workspace passed.\n");
}

// Pure Shift + Scroll Dolly Zoom helpers (run by --rail-check and the Wave1 previews).
static void shift_scroll_dolly_zoom_checks() {
    // Shift + Scroll flight Dolly Zoom: the subject distance projects the
    //     center depth hit, else the selection, onto the forward axis, clamps
    //     to 20..20000 and otherwise falls back to the drawer distance.
    {
        const dolly::CameraPose p{100.0, 200.0, 50.0, 0.0, 0.0, 0.0, 1.0}; // looks down +X
        const double hit[3]{600.0, 260.0, 10.0};
        const double picked[3]{350.0, 150.0, 50.0};
        const double behind[3]{40.0, 200.0, 50.0};
        const double near_point[3]{110.0, 200.0, 50.0};
        const double far_point[3]{90000.0, 200.0, 50.0};
        using dolly::dolly_zoom_focus_distance;
        // Only a sample answering this flight's own center request counts: a
        // fresh-looking sample a placement drag's pointer probe left (serial 41,
        // before the flight's first center request 42) is ignored, as is one
        // with no request yet, a stale one, or an invalid one.
        using dolly::dolly_zoom_probe_fresh;
        require(!dolly_zoom_probe_fresh(true, 41, 42, 43),
                "Shift + Scroll: a stale non-center probe was hijacked");
        require(!dolly_zoom_probe_fresh(true, 41, 0, 41),
                "Shift + Scroll: a probe was used before any center request");
        require(!dolly_zoom_probe_fresh(false, 43, 42, 43),
                "Shift + Scroll: an invalid center sample was used");
        require(!dolly_zoom_probe_fresh(true, 42, 42, 46),
                "Shift + Scroll: a center sample more than 3 requests old was used");
        require(dolly_zoom_probe_fresh(true, 42, 42, 42) &&
                    dolly_zoom_probe_fresh(true, 44, 42, 46),
                "Shift + Scroll: a freshly landed center sample was refused");
        // A center sample landing after a fallback lock re-projects the
        // subject once onto the forward axis; a hit behind or too near does not.
        {
            double tracked = 300.0;
            require(dolly::dolly_zoom_refine(p, hit, tracked) && std::abs(tracked - 500.0) < 1e-9,
                    "Shift + Scroll: a late center sample did not re-project the subject");
            tracked = 300.0;
            require(!dolly::dolly_zoom_refine(p, behind, tracked) &&
                        !dolly::dolly_zoom_refine(p, near_point, tracked) &&
                        !dolly::dolly_zoom_refine(p, nullptr, tracked) && tracked == 300.0,
                    "Shift + Scroll: an unusable late sample moved the subject");
        }
        require(std::abs(dolly_zoom_focus_distance(p, hit, picked, 300.0) - 500.0) < 1e-9,
                "Shift + Scroll: the center depth hit did not set the Dolly Zoom distance");
        require(std::abs(dolly_zoom_focus_distance(p, nullptr, picked, 300.0) - 250.0) < 1e-9,
                "Shift + Scroll: the selection did not set the Dolly Zoom distance");
        require(std::abs(dolly_zoom_focus_distance(p, behind, picked, 300.0) - 250.0) < 1e-9,
                "Shift + Scroll: a hit behind the camera was used");
        require(std::abs(dolly_zoom_focus_distance(p, near_point, nullptr, 300.0) - 300.0) < 1e-9,
                "Shift + Scroll: a subject nearer than 20 u was used");
        require(std::abs(dolly_zoom_focus_distance(p, nullptr, nullptr, 300.0) - 300.0) < 1e-9 &&
                    std::abs(dolly_zoom_focus_distance(p, nullptr, nullptr, 5.0) - 20.0) < 1e-9,
                "Shift + Scroll: the fallback distance was not used / clamped");
        require(std::abs(dolly_zoom_focus_distance(p, far_point, nullptr, 300.0) - 20000.0) < 1e-9,
                "Shift + Scroll: a far subject was not clamped to 20000");
        const dolly::CameraPose down{0.0, 0.0, 500.0, 90.0, 0.0, 0.0, 1.0}; // looks straight down
        const double ground[3]{0.0, 0.0, 100.0};
        require(std::abs(dolly_zoom_focus_distance(down, ground, nullptr, 300.0) - 400.0) < 1e-6,
                "Shift + Scroll: pitch did not follow Source's down-positive convention");
        double z = 0, d = 0;
        require(dolly::dolly_zoom_plan(1.0, .9, 500.0, z, d) && std::abs(z - .9) < 1e-12 &&
                    std::abs(d * z - 500.0) < 1e-9 && !dolly::dolly_zoom_plan(1.0, 1.0, 500.0, z, d),
                "Shift + Scroll: dolly_zoom_plan broke the Vertigo invariant");
    }
    std::printf("Shift + Scroll Dolly Zoom: focus distance (depth, selection, fallback, clamps) and Vertigo plan passed.\n");
}

static void wave1_ui_previews(const char* output) {
    // 1. Unit-verify B-04 Live Dolly Zoom invariant: d * pose[6] == const and round-trip inverse.
    {
        dolly::CameraPose p{100.0, 200.0, 50.0, 0.0, 0.0, 0.0, 1.0};
        double dist = 400.0;
        const double inv0 = dist * p[6];
        dolly::editor_apply_dolly_zoom_step(p, 0.5, dist); // zoom in 2x (narrower FOV -> move back)
        require(std::abs(dist - 800.0) < 1e-6 && std::abs(p[6] - 0.5) < 1e-6 &&
                    std::abs(p[0] - (-300.0)) < 1e-6 && std::abs(dist * p[6] - inv0) < 1e-6,
                "Wave1 B-04: Dolly Zoom zoom-in violated d * pose[6] == const");
        dolly::editor_apply_dolly_zoom_step(p, 2.0, dist); // zoom back out -> exact original pose
        require(std::abs(dist - 400.0) < 1e-6 && std::abs(p[6] - 1.0) < 1e-6 &&
                    std::abs(p[0] - 100.0) < 1e-6,
                "Wave1 B-04: Dolly Zoom did not invert cleanly");
    }
    // 1b. Shift + Scroll flight Dolly Zoom focus and plan.
    shift_scroll_dolly_zoom_checks();
    // 2. Unit-verify B-07 Soft-vs-Hard slider overshoot on ReadoutScrubStep.
    {
        dolly::scrub::FieldScrub sc{};
        auto opts = dolly::rail_fields::Opts().Hard(0.0f, 10000.0f);
        const float out = dolly::rail_fields::ReadoutScrubStep(
            sc, 2500.0f, 400.0f, 1.0f, 1.0f, 2500.0f, "%.0f", opts, dolly::scrub::Mods{});
        require(out > 2500.0f && out <= 10000.0f,
                "Wave1 B-07: Hard() overshoot did not allow readout beyond soft vmax");
    }
    if (!output)
        return;

    auto* previous = ImGui::GetCurrentContext();
    const auto saved_snapshot = snapshot;
    const auto saved_grid = dolly::editor_framing_grid_flags();
    auto* ctx = ImGui::CreateContext();
    ImGui::SetCurrentContext(ctx);
    auto& io = ImGui::GetIO();
    const ImVec2 size(1920, 1080);
    io.DisplaySize = size;
    io.DeltaTime = 1.f / 60;
    io.IniFilename = nullptr;
    dolly::OverlayPanel panel;
    panel.set_rail_mode(1, false);
    panel.style_panel();
    panel.kara_section_expand_all();
    panel.load_panel_fonts(1.0f);
    io.Fonts->Build();

    snapshot = {};
    snapshot.enabled = snapshot.focused = snapshot.ready = snapshot.paused = true;
    snapshot.manual_active = true;
    snapshot.stage = true;
    snapshot.owner = dolly::EditorOwner::Panel;
    snapshot.camera_count = 4;
    snapshot.horizontal_fov = 90;
    snapshot.duration = 8;
    snapshot.speed = 400;
    snapshot.pose = {-180, 0, 110, 10, 0, 0, 1.0};
    snapshot.view_width = 1920;
    snapshot.view_height = 1080;
    snapshot.scene_appearance_flags = 16 | 32 | 64; // No pop-in + Lock AE + Exposure pin
    snapshot.exposure_pin = 1.45;
    snapshot.video_layer_world = true;
    snapshot.video_clean_world_plate = true;
    snapshot.video_layer_sky = true;
    std::snprintf(snapshot.message, sizeof(snapshot.message), "%s", "Stage ready.");

    ID3D11Device* device = nullptr;
    ID3D11DeviceContext* context = nullptr;
    ID3D11Texture2D* target = nullptr;
    ID3D11RenderTargetView* view = nullptr;
    D3D_FEATURE_LEVEL level{};
    require(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                        D3D11_SDK_VERSION, &device, &level, &context)),
            "Wave1 preview WARP device failed");
    require(ImGui_ImplDX11_Init(device, context), "Wave1 preview ImGui DX11 init failed");
    ImGui_ImplDX11_NewFrame();
    ImTextureID background = reinterpret_cast<ImTextureID>(dolly::load_rail_background(device));
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = 1920;
    desc.Height = 1080;
    desc.MipLevels = desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    require(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &target)) &&
                SUCCEEDED(device->CreateRenderTargetView(target, nullptr, &view)),
            "Wave1 preview RT failed");
    std::error_code ec;
    std::filesystem::create_directories(output, ec);

    auto render_and_save = [&](const char* name, bool draw_guides) {
        for (int f = 0; f < 10; ++f) {
            ImGui_ImplDX11_NewFrame();
            ImGui::NewFrame();
            if (draw_guides)
                panel.draw_framing_grid(snapshot);
            panel.draw_rail(snapshot, background);
            ImGui::Render();
        }
        const float clear[] = {.24f, .27f, .31f, 1.f};
        context->ClearRenderTargetView(view, clear);
        context->OMSetRenderTargets(1, &view, nullptr);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        D3D11_TEXTURE2D_DESC staging = desc;
        staging.BindFlags = 0;
        staging.Usage = D3D11_USAGE_STAGING;
        staging.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ID3D11Texture2D* readback = nullptr;
        require(SUCCEEDED(device->CreateTexture2D(&staging, nullptr, &readback)), "Wave1 readback");
        context->CopyResource(readback, target);
        D3D11_MAPPED_SUBRESOURCE pixels{};
        require(SUCCEEDED(context->Map(readback, 0, D3D11_MAP_READ, 0, &pixels)), "Wave1 map");
        const auto path = std::filesystem::path(output) / (std::string(name) + ".ppm");
        std::ofstream file(path, std::ios::binary);
        file << "P6\n1920 1080\n255\n";
        for (unsigned y = 0; y < 1080; ++y)
            for (unsigned x = 0; x < 1920; ++x)
                file.write(static_cast<const char*>(pixels.pData) + y * pixels.RowPitch + x * 4, 3);
        context->Unmap(readback, 0);
        readback->Release();
        std::printf("Wave1 preview: %s\n", path.u8string().c_str());
    };

    // 1. Look (B-02 Exposure Lock & Exposure Pin)
    panel.open_rail_tab(dolly::OverlayPanel::kRailTabLook, false);
    render_and_save("wave1_look_scene_fx", false);

    // 2. Stage Export: one unified card (B-03 Clean World Plate & Sky layer).
    panel.open_rail_tab(dolly::OverlayPanel::kRailTabExport, false);
    render_and_save("wave1_export_layers", false);

    // 2b. Stage Export previews: default vs expanded capture layers.
    {
        const auto saved_layers = snapshot;
        snapshot.video_depth = snapshot.video_depth_exr = false;
        snapshot.video_layer_world = snapshot.video_clean_world_plate = false;
        snapshot.video_layer_players = snapshot.video_layer_effects = false;
        snapshot.video_layer_sky = false;
        render_and_save("stage_export_default", false);
        snapshot.video_depth = true;
        snapshot.video_layer_world = snapshot.video_clean_world_plate = true;
        snapshot.video_layer_sky = true;
        render_and_save("stage_export_expanded", false);
        snapshot = saved_layers;
    }

    // 2c. B-18 Stage Export Motion blur row: active vs inert.
    {
        const auto saved_blur = snapshot;
        snapshot.video_depth = snapshot.video_depth_exr = false;
        snapshot.video_layer_world = snapshot.video_clean_world_plate = false;
        snapshot.video_layer_players = snapshot.video_layer_effects = false;
        snapshot.video_layer_sky = false;
        snapshot.video_fixed_step = true;
        snapshot.video_fps = 60;
        snapshot.video_speed = 1;
        snapshot.video_shutter_samples = 8;
        snapshot.video_shutter_angle = 180;
        panel.open_rail_tab(dolly::OverlayPanel::kRailTabExport, false);
        render_and_save("b18_real_kara_export_motion_blur", false);
        snapshot.video_layer_players = true;
        render_and_save("b18_real_kara_export_motion_blur_disabled", false);
        snapshot = saved_blur;
    }

    // 3. Camera (B-04 Live Dolly Zoom toggle + Subject distance + Vertigo zoom slider)
    dolly::editor_set_dolly_zoom(true, 300.0);
    panel.open_rail_tab(dolly::OverlayPanel::kRailTabCamera, false);
    render_and_save("wave1_camera_fly_vertigo", false);
    dolly::editor_set_dolly_zoom(false, 300.0);

    // 4. Camera Guides with 9:16 TikTok / Reels / Shorts social safe overlays (B-07)
    panel.open_rail_tab(dolly::OverlayPanel::kRailTabCamera, false);
    const std::uint32_t tiktok =
        dolly::cinema::encode_framing_flags(dolly::cinema::FramingGuide{dolly::cinema::kGuideThirds, 5, 75, 1});
    const std::uint32_t reels =
        dolly::cinema::encode_framing_flags(dolly::cinema::FramingGuide{dolly::cinema::kGuideThirds, 5, 75, 2});
    const std::uint32_t shorts =
        dolly::cinema::encode_framing_flags(dolly::cinema::FramingGuide{dolly::cinema::kGuideThirds, 5, 75, 3});
    dolly::framing_grid_flags_stub = tiktok;
    render_and_save("wave1_camera_guides_tiktok", true);
    dolly::framing_grid_flags_stub = reels;
    render_and_save("wave1_camera_guides_reels", true);
    dolly::framing_grid_flags_stub = shorts;
    render_and_save("wave1_camera_guides_shorts", true);
    dolly::framing_grid_flags_stub = saved_grid;

    // 4b. B-14 Look > Post-FX: default vs active.
    {
        const auto saved_look = snapshot;
        snapshot.video_layer_world = snapshot.video_clean_world_plate = false;
        snapshot.video_layer_sky = snapshot.video_depth = false;
        publish_test_post_fx(::post_fx::Settings{});
        panel.set_post_fx_open(true, false);
        panel.open_rail_tab(dolly::OverlayPanel::kRailTabLook, false);
        render_and_save("b14_real_kara_stage_postfx_default", false);
        publish_test_post_fx(test_post_fx_active());
        render_and_save("b14_real_kara_stage_postfx_active", false);
        snapshot = saved_look;
    }

    // 4c. B-11 Stage FX drawer (V) over the live stage: placed cues, one muted.
    {
        dolly::editor_set_fx_filter_snapshot_for_test(test_fx_filter(true));
        panel.open_rail_tab(dolly::OverlayPanel::kRailTabFx, false);
        render_and_save("b11_real_kara_stage_fx_popout", false);
        panel.close_rail_drawers();
    }

    // 5. Real Replay UI (top-left dropdowns):
    //    Export with F9 / POV clip vs Camera path, plus Camera dropdown.
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    panel.set_rail_mode(0, false);
    snapshot.stage = false;
    snapshot.video_pov = true;
    snapshot.pov_duration = 30;
    snapshot.video_layer_world = snapshot.video_clean_world_plate = snapshot.video_layer_sky = false;
    std::snprintf(snapshot.message, sizeof(snapshot.message), "%s", "Replay paused.");
    auto step_replay = [&](int count) {
        for (int f = 0; f < count; ++f) {
            ImGui_ImplDX11_NewFrame();
            ImGui::NewFrame();
            panel.draw_rail(snapshot, background);
            ImGui::Render();
        }
    };
    auto open_replay_tab = [&](unsigned tab) {
        panel.close_rail_drawers();
        step_replay(4);
        char win_name[32];
        std::snprintf(win_name, sizeof(win_name), "##rail-tab%u", tab);
        if (auto* w = ImGui::FindWindowByName(win_name)) {
            ctx->NavNextActivateId = w->GetID("##rail-button");
            step_replay(40);
        }
    };
    open_replay_tab(4);
    render_and_save("replay_export_f9_pov", false);
    snapshot.video_pov = false;
    step_replay(20);
    render_and_save("replay_export_camera_path", false);
    open_replay_tab(0);
    render_and_save("replay_camera_dropdown", false);
    // B-14: Replay Look with its Post-processing section open (one column).
    publish_test_post_fx(test_post_fx_active());
    panel.set_post_fx_open(true, false);
    open_replay_tab(3);
    render_and_save("b14_real_kara_replay_look_postfx", false);
    panel.set_post_fx_open(false, false);
    publish_test_post_fx(::post_fx::Settings{});
    // The FX pill (between Look and Export) open: Ambient particles, Stage FX
    // and Clear stuck effects.
    snapshot.confetti_enabled = true;
    dolly::editor_set_fx_filter_snapshot_for_test(nullptr);
    open_replay_tab(8);
    render_and_save("b14_real_kara_replay_fx_pill", false);
    // B-11: the 897 px FX drawer with the Live FX filter around a teamfight.
    dolly::editor_set_fx_filter_snapshot_for_test(test_fx_filter(false));
    open_replay_tab(8);
    render_and_save("b11_real_kara_replay_fx_drawer", false);
    dolly::editor_set_fx_filter_snapshot_for_test(nullptr);
    snapshot.confetti_enabled = false;

    // B-12: the replay loop region on the real Kara transport. In / Out around
    // two kills, loop on (seamless), four bookmarks in three colours (one in
    // the region, one on the kill at 6000); then the Resume chip; then the
    // Campaths timeline with the shifted pills and the read-only span.
    {
        const auto saved_loop = snapshot;
        panel.close_rail_drawers();
        snapshot.tick = 4400;
        snapshot.duration = 30;
        dolly::editor_set_demo_workspace_snapshot_for_test(test_demo_workspace(false));
        panel.set_dock_mode(0);
        panel.set_timeline_view_for_test(2400.f, 9600.f);
        step_replay(6);
        render_and_save("b12_real_kara_replay_loop_bar", false);
        dolly::editor_set_demo_workspace_snapshot_for_test(test_demo_workspace(true));
        step_replay(4);
        render_and_save("b12_real_kara_replay_loop_resume", false);
        dolly::editor_set_demo_workspace_snapshot_for_test(test_demo_workspace(false));
        panel.set_dock_mode(1);
        panel.set_timeline_view_for_test(0.f, 30.f);
        step_replay(6);
        render_and_save("b12_real_kara_campaths_loop_bar", false);
        panel.set_dock_mode(0);
        dolly::editor_set_demo_workspace_snapshot_for_test(nullptr);
        snapshot = saved_loop;
    }

    ImGui_ImplDX11_Shutdown();
    view->Release();
    target->Release();
    context->Release();
    device->Release();
    ImGui::DestroyContext(ctx);
    ImGui::SetCurrentContext(previous);
    snapshot = saved_snapshot;
}
